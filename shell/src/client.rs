//! Talk to the C++ generation core (`engine-core worker`) from Rust.
//! Used by `diammany chat`, `diammany run` and `diammany bench`: the model
//! loads once and stays in RAM for the whole session.

use std::io::{BufRead, BufReader, Write};
use std::path::PathBuf;
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};
use std::time::Instant;

use crate::json::{self, Json};

#[cfg(windows)]
pub const CORE_NAME: &str = "engine-core.exe";
#[cfg(not(windows))]
pub const CORE_NAME: &str = "engine-core";

pub fn find_core() -> Option<PathBuf> {
    // Explicit override (must be a real file).
    for var in ["DIAMMANY_CORE", "OUR_ENGINE_CORE"] {
        if let Ok(p) = std::env::var(var) {
            let p = PathBuf::from(p);
            if p.is_file() {
                return Some(p);
            }
        }
    }
    // Only next to our own executable (installed layout + dev build/).
    // Never ./engine-core or bare PATH lookup: running diammany inside an
    // untrusted directory must not execute a planted binary.
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            for cand in [
                dir.join(CORE_NAME),
                dir.join("build").join(CORE_NAME),
                dir.join("../lib/diammany").join(CORE_NAME),
                dir.join("../libexec/diammany").join(CORE_NAME),
            ] {
                if cand.is_file() {
                    return Some(cand);
                }
            }
        }
    }
    None
}

/// Read one line with a hard byte cap (worker protocol safety).
/// Returns Ok(None) on clean EOF.
pub fn read_line_capped<R: BufRead>(reader: &mut R, cap: usize) -> std::io::Result<Option<String>> {
    let mut buf = Vec::new();
    let mut limited = std::io::Read::take(&mut *reader, cap as u64 + 1);
    // Read byte-wise through the buffered reader until newline/cap.
    // BufRead::read_until on the Take adapter is bounded by construction.
    let n = limited.read_until(b'\n', &mut buf)?;
    if n == 0 {
        return Ok(None);
    }
    if buf.len() > cap {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidData,
            format!("line longer than {cap} bytes"),
        ));
    }
    String::from_utf8(buf)
        .map(Some)
        .map_err(|e| std::io::Error::new(std::io::ErrorKind::InvalidData, e))
}

pub struct GenStats {
    pub prompt_tokens: i64,
    pub completion_tokens: i64,
    pub prefill_seconds: f64,
    pub decode_seconds: f64,
    pub first_token_seconds: f64,
    pub finish_reason: String,
}

impl GenStats {
    pub fn decode_tok_s(&self) -> f64 {
        if self.decode_seconds > 0.0 {
            // decode_seconds covers tokens after the first in the core;
            // close enough for a user-facing number, labelled approx.
            self.completion_tokens as f64 / self.decode_seconds
        } else {
            0.0
        }
    }
}

pub struct CoreClient {
    child: Child,
    stdin: ChildStdin,
    stdout: BufReader<ChildStdout>,
    pub model_name: String,
    pub ctx: i64,
    dead: bool,
}

impl CoreClient {
    pub fn start(model: &str, ctx: i64, threads: i64) -> Result<CoreClient, String> {
        let core = find_core().ok_or(
            "cannot find engine-core (the generation brain) next to this program. \
             Keep `diammany` and `engine-core` in the same folder.",
        )?;
        let mut child = Command::new(&core)
            .args([
                "worker",
                "-m",
                model,
                "--ctx",
                &ctx.to_string(),
                "--threads",
                &threads.to_string(),
            ])
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::inherit())
            .spawn()
            .map_err(|e| format!("cannot start generation core {}: {}", core.display(), e))?;
        // Every early return kills+waits: no zombies, no orphaned worker
        // holding model RAM.
        let fail = |child: &mut Child, msg: String| -> String {
            let _ = child.kill();
            let _ = child.wait();
            msg
        };
        let Some(stdin) = child.stdin.take() else {
            return Err(fail(&mut child, "core stdin missing".into()));
        };
        let Some(stdout) = child.stdout.take() else {
            return Err(fail(&mut child, "core stdout missing".into()));
        };
        let mut stdout = BufReader::new(stdout);
        let line = match read_line_capped(&mut stdout, 64 * 1024) {
            Ok(Some(l)) => l,
            Ok(None) => {
                return Err(fail(
                    &mut child,
                    "generation core exited while loading the model (see error above)".into(),
                ))
            }
            Err(e) => {
                return Err(fail(
                    &mut child,
                    format!("cannot read from generation core: {e}"),
                ))
            }
        };
        let ready = match json::parse(line.trim()) {
            Ok(r) => r,
            Err(e) => {
                return Err(fail(
                    &mut child,
                    format!("bad ready message from generation core: {e}"),
                ))
            }
        };
        if ready.get_bool("ready") != Some(true) {
            return Err(fail(
                &mut child,
                format!(
                    "generation core not ready: {}",
                    crate::ui::sanitize(line.trim())
                ),
            ));
        }
        Ok(CoreClient {
            child,
            stdin,
            stdout,
            model_name: ready.get_str("model").unwrap_or("model").to_string(),
            ctx: ready.get_num("ctx").map(|v| v as i64).unwrap_or(ctx),
            dead: false,
        })
    }

    /// One chat turn. `history` = (role, content) pairs incl. new user msg.
    /// Tokens stream to `on_token` as they are written.
    pub fn chat<F: FnMut(&str)>(
        &mut self,
        history: &[(String, String)],
        max_tokens: i64,
        temperature: f64,
        mut on_token: F,
    ) -> Result<GenStats, String> {
        let msgs: Vec<Json> = history
            .iter()
            .map(|(role, content)| {
                let mut m = Json::obj();
                m.set("role", Json::String(role.clone()));
                m.set("content", Json::String(content.clone()));
                m
            })
            .collect();
        let mut req = Json::obj();
        req.set("messages", Json::Array(msgs));
        req.set("max_tokens", Json::Number(max_tokens as f64));
        req.set("temperature", Json::Number(temperature));
        let seed = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| (d.as_nanos() % 1_000_000_000) as f64)
            .unwrap_or(42.0);
        req.set("seed", Json::Number(seed));
        self.send(req, &mut on_token)
    }

    fn send<F: FnMut(&str)>(&mut self, req: Json, on_token: &mut F) -> Result<GenStats, String> {
        if self.dead {
            return Err("generation core stopped; please run the command again".into());
        }
        let started = Instant::now();
        let mut first_token: Option<f64> = None;
        if writeln!(self.stdin, "{}", req.dump())
            .and_then(|_| self.stdin.flush())
            .is_err()
        {
            self.kill();
            return Err("generation core stopped; please run the command again".into());
        }
        let mut lines = 0usize;
        loop {
            lines += 1;
            if lines > 100_000 {
                self.kill();
                return Err("generation core sent too many messages; stopped it".into());
            }
            let line = match read_line_capped(&mut self.stdout, 1 << 20) {
                Ok(Some(l)) => l,
                Ok(None) | Err(_) => {
                    self.kill();
                    return Err("generation core stopped during generation".into());
                }
            };
            // Any protocol error kills the worker: leftover lines must
            // never be read as the next turn's answer (desync).
            let msg = match json::parse(line.trim()) {
                Ok(m) => m,
                Err(e) => {
                    self.kill();
                    return Err(format!("bad message from generation core: {e}"));
                }
            };
            if let Some(token) = msg.get_str("token") {
                if first_token.is_none() {
                    first_token = Some(started.elapsed().as_secs_f64());
                }
                on_token(token);
            } else if let Some(err) = msg.get_str("error") {
                return Err(err.to_string());
            } else if msg.get_bool("done") == Some(true) {
                return Ok(GenStats {
                    prompt_tokens: msg.get_num("prompt_tokens").unwrap_or(0.0) as i64,
                    completion_tokens: msg.get_num("completion_tokens").unwrap_or(0.0) as i64,
                    prefill_seconds: msg.get_num("prefill_seconds").unwrap_or(0.0),
                    decode_seconds: msg.get_num("decode_seconds").unwrap_or(0.0),
                    first_token_seconds: first_token.unwrap_or(0.0),
                    finish_reason: msg.get_str("finish_reason").unwrap_or("stop").to_string(),
                });
            } else {
                self.kill();
                return Err("unknown message from generation core; stopped it".into());
            }
        }
    }

    fn kill(&mut self) {
        self.dead = true;
        let _ = self.child.kill();
        let _ = self.child.wait();
    }

    /// RAM of core + this shell, MB. Linux: /proc. Other OS: 0 (unknown)
    /// until their platform module lands — display only, never logic.
    pub fn ram_mb(&self) -> f64 {
        rss_mb(self.child.id()) + rss_mb(std::process::id())
    }
}

impl Drop for CoreClient {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

fn rss_mb(pid: u32) -> f64 {
    if let Ok(text) = std::fs::read_to_string(format!("/proc/{pid}/status")) {
        for line in text.lines() {
            if let Some(v) = line.strip_prefix("VmRSS:") {
                return v
                    .trim()
                    .trim_end_matches("kB")
                    .trim()
                    .parse::<f64>()
                    .unwrap_or(0.0)
                    / 1024.0;
            }
        }
    }
    0.0
}
