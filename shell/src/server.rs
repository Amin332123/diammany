//! vLLM-style API server, in Rust (std-only).
//!
//! How it works, in simple words:
//!   1. You run:  ./diammany serve -m model.gguf --port 8080
//!   2. The C++ generation core (`engine-core worker`) starts once and keeps
//!      the model loaded in RAM. It handles generation in the background.
//!   3. This Rust shell gives you a link: http://127.0.0.1:8080
//!   4. Python / curl / any app sends OpenAI-style requests to that link.
//!      Answers stream back token by token, like vLLM / Ollama.
//!
//! Honest design for weak CPUs: one generation at a time, extra requests
//! wait in a queue (continuous batching is a later phase). /health always
//! answers immediately, even while the model is writing.

use std::io::{BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::Path;
use std::process::{Child, ChildStdin, ChildStdout, Command, Stdio};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use crate::json::{self, Json};

pub struct ServeArgs {
    pub model: String,
    pub host: String,
    pub port: u16,
    pub ctx: i64,
    pub threads: i64,
}

const MAX_BODY: usize = 256 * 1024; // 256 KB request cap (old-PC safety)
const MAX_TOKENS_CAP: i64 = 1024;
const MAX_CONNECTIONS: usize = 32; // thread-per-connection cap
const MAX_QUEUE: usize = 16; // waiting generations cap (then 503)
const MAX_HEADER_BYTES: usize = 16 * 1024;
static SHUTDOWN: AtomicBool = AtomicBool::new(false);

#[cfg(unix)]
extern "C" fn on_sigint(_sig: i32) {
    // Second Ctrl+C force-exits (async-signal-safe _exit), so a hung
    // generation can never trap the user.
    if SHUTDOWN.swap(true, Ordering::SeqCst) {
        unsafe {
            extern "C" {
                fn _exit(code: i32) -> !;
            }
            _exit(130);
        }
    }
}

// ---------------------------------------------------------------- worker
struct Worker {
    child: Child,
    stdin: ChildStdin,
    stdout: BufReader<ChildStdout>,
    model_name: String,
    ctx: i64,
}

struct GenOutcome {
    prompt_tokens: i64,
    completion_tokens: i64,
    finish_reason: String,
}

struct Server {
    args: ServeArgs,
    core_path: std::path::PathBuf,
    model_id: String,
    worker: Mutex<Option<Worker>>,
    busy: AtomicBool,
    waiting: AtomicUsize,
    requests: AtomicU64,
    connections: AtomicUsize,
    bound_port: AtomicUsize,
}

impl Server {
    fn spawn_worker(&self) -> Result<Worker, String> {
        let mut child = Command::new(&self.core_path)
            .args([
                "worker",
                "-m",
                &self.args.model,
                "--ctx",
                &self.args.ctx.to_string(),
                "--threads",
                &self.args.threads.to_string(),
            ])
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::inherit())
            .spawn()
            .map_err(|e| {
                format!(
                    "cannot start generation core {}: {}",
                    self.core_path.display(),
                    e
                )
            })?;
        let fail = |child: &mut Child, msg: String| -> String {
            let _ = child.kill();
            let _ = child.wait();
            msg
        };
        let Some(stdin) = child.stdin.take() else {
            return Err(fail(&mut child, "worker stdin missing".into()));
        };
        let Some(stdout) = child.stdout.take() else {
            return Err(fail(&mut child, "worker stdout missing".into()));
        };
        let mut stdout = BufReader::new(stdout);
        let line = match crate::client::read_line_capped(&mut stdout, 64 * 1024) {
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
        Ok(Worker {
            child,
            stdin,
            stdout,
            model_name: ready.get_str("model").unwrap_or("model").to_string(),
            ctx: ready
                .get_num("ctx")
                .map(|v| v as i64)
                .unwrap_or(self.args.ctx),
        })
    }

    /// Run one generation. Requests queue on the worker mutex: one at a
    /// time on a weak CPU, nobody crashes, order is arrival order-ish.
    fn generate<F: FnMut(&str) -> bool>(
        &self,
        request: &Json,
        mut on_token: F,
    ) -> Result<GenOutcome, (u16, String)> {
        if self.waiting.load(Ordering::SeqCst) >= MAX_QUEUE {
            return Err((
                503,
                "server is busy (too many waiting requests); retry shortly".into(),
            ));
        }
        self.waiting.fetch_add(1, Ordering::SeqCst);
        let mut guard = self.worker.lock().unwrap_or_else(|e| e.into_inner());
        self.waiting.fetch_sub(1, Ordering::SeqCst);
        self.busy.store(true, Ordering::SeqCst);
        let result = self.generate_locked(&mut guard, request, &mut on_token);
        self.busy.store(false, Ordering::SeqCst);
        result
    }

    fn generate_locked<F: FnMut(&str) -> bool>(
        &self,
        guard: &mut Option<Worker>,
        request: &Json,
        on_token: &mut F,
    ) -> Result<GenOutcome, (u16, String)> {
        if guard.is_none() {
            *guard = Some(self.spawn_worker().map_err(|e| (500u16, e))?);
        }
        let worker = guard.as_mut().expect("worker just ensured");
        let line = request.dump();
        if writeln!(worker.stdin, "{}", line).is_err() || worker.stdin.flush().is_err() {
            kill_worker(guard);
            return Err((
                500,
                "generation core stopped; please retry (it restarts automatically)".into(),
            ));
        }
        let mut lines = 0usize;
        loop {
            lines += 1;
            if lines > 100_000 {
                kill_worker(guard);
                return Err((
                    500,
                    "generation core sent too many messages; stopped it".into(),
                ));
            }
            let worker = guard.as_mut().expect("worker present in loop");
            let out = match crate::client::read_line_capped(&mut worker.stdout, 1 << 20) {
                Ok(Some(l)) => l,
                Ok(None) | Err(_) => {
                    kill_worker(guard);
                    return Err((
                        500,
                        "generation core stopped during generation; please retry".into(),
                    ));
                }
            };
            // Protocol error => kill worker. Leftover lines must never be
            // read as the next request's response (cross-request desync).
            let msg = match json::parse(out.trim()) {
                Ok(m) => m,
                Err(e) => {
                    kill_worker(guard);
                    return Err((500, format!("bad message from generation core: {e}")));
                }
            };
            if let Some(token) = msg.get_str("token") {
                if !on_token(token) {
                    // Client disconnected: stop wasting the single worker.
                    kill_worker(guard);
                    return Err((500, "client disconnected; generation cancelled".into()));
                }
            } else if let Some(err) = msg.get_str("error") {
                return Err((400, err.to_string()));
            } else if msg.get_bool("done") == Some(true) {
                return Ok(GenOutcome {
                    prompt_tokens: msg.get_num("prompt_tokens").unwrap_or(0.0) as i64,
                    completion_tokens: msg.get_num("completion_tokens").unwrap_or(0.0) as i64,
                    finish_reason: msg.get_str("finish_reason").unwrap_or("stop").to_string(),
                });
            } else {
                kill_worker(guard);
                return Err((
                    500,
                    "unknown message from generation core; stopped it".into(),
                ));
            }
        }
    }
}

fn kill_worker(guard: &mut Option<Worker>) {
    if let Some(mut w) = guard.take() {
        let _ = w.child.kill();
        let _ = w.child.wait();
    }
}

// ---------------------------------------------------------------- http
struct Request {
    method: String,
    path: String,
    body: Vec<u8>,
    host: Option<String>,
    origin: Option<String>,
    content_type: Option<String>,
}

/// CORS: only localhost origins are reflected (never `*`). A random
/// website the user visits must not read answers from the local API.
fn cors_origin(origin: Option<&str>) -> Option<String> {
    let o = origin?;
    let rest = o
        .strip_prefix("http://")
        .or_else(|| o.strip_prefix("https://"))?;
    let hostport = rest.split('/').next().unwrap_or("");
    let host = hostport.rsplit('@').next().unwrap_or("");
    let hostname = host
        .strip_prefix('[')
        .and_then(|h| h.split(']').next())
        .unwrap_or_else(|| host.split(':').next().unwrap_or(""));
    if matches!(hostname, "localhost" | "127.0.0.1" | "::1") {
        Some(o.to_string())
    } else {
        None
    }
}

fn is_loopback_host(host: &str) -> bool {
    matches!(host, "127.0.0.1" | "localhost" | "::1" | "[::1]")
}

/// Host-header check (DNS-rebinding defence) when bound to loopback.
fn host_allowed(bind_host: &str, host_header: Option<&str>) -> bool {
    if !is_loopback_host(bind_host) {
        return true; // user explicitly exposed it (warned at startup)
    }
    match host_header {
        None => false,
        Some(h) => {
            let hostname = h
                .strip_prefix('[')
                .and_then(|x| x.split(']').next())
                .unwrap_or_else(|| h.split(':').next().unwrap_or(""));
            matches!(hostname, "localhost" | "127.0.0.1" | "::1")
        }
    }
}

fn read_request(stream: &TcpStream) -> Result<Option<Request>, (u16, String)> {
    // Total deadline for headers+body: per-read timeouts alone allow
    // slowloris drip (1 byte just before each timeout, forever).
    let deadline = Instant::now() + Duration::from_secs(30);
    let mut reader = BufReader::new(stream.try_clone().map_err(|e| (500u16, e.to_string()))?);
    let set_timeout = |reader: &BufReader<TcpStream>| -> Result<(), (u16, String)> {
        let left = deadline.saturating_duration_since(Instant::now());
        if left.is_zero() {
            return Err((408, "request timed out".into()));
        }
        let _ = reader.get_ref().set_read_timeout(Some(left));
        Ok(())
    };
    set_timeout(&reader)?;
    // Bounded line reads: cap enforced during allocation, not after.
    let request_line = match crate::client::read_line_capped(&mut reader, MAX_HEADER_BYTES) {
        Ok(Some(l)) => l,
        Ok(None) => return Ok(None),
        Err(_) => return Err((431, "request line too large".into())),
    };
    let mut parts = request_line.split_whitespace();
    let method = parts.next().unwrap_or("").to_string();
    let raw_path = parts.next().unwrap_or("/").to_string();
    let version = parts.next().unwrap_or("");
    if method.is_empty() || !matches!(version, "HTTP/1.0" | "HTTP/1.1") {
        return Err((400, "bad request line".into()));
    }
    let path = raw_path.split('?').next().unwrap_or("/").to_string();

    let mut content_length: Option<usize> = None;
    let mut host = None;
    let mut origin = None;
    let mut content_type = None;
    let mut expect_continue = false;
    let mut header_bytes = request_line.len();
    loop {
        set_timeout(&reader)?;
        let line = match crate::client::read_line_capped(&mut reader, MAX_HEADER_BYTES) {
            Ok(Some(l)) => l,
            Ok(None) => break,
            Err(_) => return Err((431, "header line too large".into())),
        };
        header_bytes += line.len();
        if header_bytes > MAX_HEADER_BYTES {
            return Err((431, "headers too large".into()));
        }
        let line = line.trim_end();
        if line.is_empty() {
            break;
        }
        let Some((name, value)) = line.split_once(':') else {
            return Err((400, "malformed header line".into()));
        };
        let (name, value) = (name.trim(), value.trim());
        if name.eq_ignore_ascii_case("content-length") {
            if content_length.is_some() {
                return Err((400, "duplicate Content-Length".into()));
            }
            if value.is_empty() || !value.bytes().all(|b| b.is_ascii_digit()) {
                return Err((400, "bad Content-Length".into()));
            }
            content_length = Some(
                value
                    .parse()
                    .map_err(|_| (400u16, "bad Content-Length".to_string()))?,
            );
        } else if name.eq_ignore_ascii_case("transfer-encoding") {
            return Err((
                411,
                "chunked/encoded request bodies are not supported; send Content-Length".into(),
            ));
        } else if name.eq_ignore_ascii_case("host") {
            host = Some(value.to_string());
        } else if name.eq_ignore_ascii_case("origin") {
            origin = Some(value.to_string());
        } else if name.eq_ignore_ascii_case("content-type") {
            content_type = Some(value.to_string());
        } else if name.eq_ignore_ascii_case("expect") && value.eq_ignore_ascii_case("100-continue")
        {
            expect_continue = true;
        }
    }
    let content_length = content_length.unwrap_or(0);
    if content_length > MAX_BODY {
        return Err((
            413,
            format!(
                "request body too large ({} bytes, limit {})",
                content_length, MAX_BODY
            ),
        ));
    }
    if expect_continue {
        let mut w = stream.try_clone().map_err(|e| (500u16, e.to_string()))?;
        let _ = w.write_all(b"HTTP/1.1 100 Continue\r\n\r\n");
        let _ = w.flush();
    }
    set_timeout(&reader)?;
    let mut body = vec![0u8; content_length];
    if content_length > 0 {
        reader
            .read_exact(&mut body)
            .map_err(|_| (400u16, "could not read request body".to_string()))?;
    }
    Ok(Some(Request {
        method,
        path,
        body,
        host,
        origin,
        content_type,
    }))
}

fn send(stream: &mut TcpStream, status: u16, content_type: &str, body: &[u8]) {
    send_cors(stream, status, content_type, body, None, None)
}

fn send_cors(
    stream: &mut TcpStream,
    status: u16,
    content_type: &str,
    body: &[u8],
    origin: Option<&str>,
    allow: Option<&str>,
) {
    let reason = match status {
        200 => "OK",
        400 => "Bad Request",
        404 => "Not Found",
        405 => "Method Not Allowed",
        408 => "Request Timeout",
        411 => "Length Required",
        413 => "Payload Too Large",
        415 => "Unsupported Media Type",
        431 => "Request Header Fields Too Large",
        500 => "Internal Server Error",
        503 => "Service Unavailable",
        _ => "Error",
    };
    let mut head = format!(
        "HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\nConnection: close\r\n",
        status,
        reason,
        content_type,
        body.len()
    );
    if let Some(o) = cors_origin(origin) {
        head.push_str(&format!(
            "Access-Control-Allow-Origin: {o}\r\nVary: Origin\r\n\
             Access-Control-Allow-Headers: Content-Type, Authorization\r\n\
             Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        ));
    }
    if let Some(a) = allow {
        head.push_str(&format!("Allow: {a}\r\n"));
    }
    head.push_str("\r\n");
    let _ = stream.write_all(head.as_bytes());
    let _ = stream.write_all(body);
    let _ = stream.flush();
}

fn send_json(stream: &mut TcpStream, status: u16, value: &Json) {
    send(stream, status, "application/json", value.dump().as_bytes());
}

fn send_error(stream: &mut TcpStream, status: u16, message: &str) {
    send_error_origin(stream, status, message, None)
}

fn send_error_origin(stream: &mut TcpStream, status: u16, message: &str, origin: Option<&str>) {
    let mut err = Json::obj();
    err.set("message", Json::String(message.to_string()));
    err.set(
        "type",
        Json::String(
            if status >= 500 {
                "server_error"
            } else {
                "invalid_request_error"
            }
            .into(),
        ),
    );
    err.set("code", Json::Number(status as f64));
    let mut body = Json::obj();
    body.set("error", err);
    send_cors(
        stream,
        status,
        "application/json",
        body.dump().as_bytes(),
        origin,
        None,
    );
}

fn now_unix() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
}

fn new_id(prefix: &str, counter: u64) -> String {
    let nanos = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_nanos() as u64)
        .unwrap_or(0);
    format!(
        "{}-{:x}{:x}{:x}",
        prefix,
        now_unix(),
        counter,
        nanos & 0xffff_ffff
    )
}

// ------------------------------------------------------------ validation
struct ChatInput {
    worker_request: Json,
    stream: bool,
}

fn parse_generation_fields(body: &Json) -> Result<(i64, f64, bool), String> {
    // Unsupported OpenAI fields fail loudly instead of being silently
    // ignored (honest subset, documented).
    for field in [
        "stop",
        "tools",
        "tool_choice",
        "top_p",
        "frequency_penalty",
        "presence_penalty",
        "response_format",
        "logit_bias",
    ] {
        if body.get(field).is_some() {
            return Err(format!("'{field}' is not supported by Diammany yet"));
        }
    }
    if let Some(n) = body.get_num("n") {
        if n != 1.0 {
            return Err("'n' other than 1 is not supported".into());
        }
    }
    let max_tokens = body
        .get_num("max_tokens")
        .or_else(|| body.get_num("max_completion_tokens"))
        .unwrap_or(256.0);
    if max_tokens.fract() != 0.0 || !(1.0..=100000.0).contains(&max_tokens) {
        return Err("max_tokens must be a positive whole number".into());
    }
    let max_tokens = (max_tokens as i64).min(MAX_TOKENS_CAP);
    let temperature = body.get_num("temperature").unwrap_or(0.7);
    if !(0.0..=2.0).contains(&temperature) {
        return Err("temperature must be between 0 and 2".into());
    }
    let stream = body.get_bool("stream").unwrap_or(false);
    Ok((max_tokens, temperature, stream))
}

fn valid_seed(seed: Option<f64>) -> Result<Option<f64>, String> {
    match seed {
        None => Ok(None),
        Some(v) if v.fract() == 0.0 && (0.0..=2_147_483_647.0).contains(&v) => Ok(Some(v)),
        Some(_) => Err("seed must be a whole number between 0 and 2147483647".into()),
    }
}

fn worker_request(max_tokens: i64, temperature: f64, seed: Option<f64>) -> Json {
    let mut req = Json::obj();
    req.set("max_tokens", Json::Number(max_tokens as f64));
    req.set("temperature", Json::Number(temperature));
    // A fresh seed per request unless the client fixes one (reproducible).
    let seed = seed.unwrap_or_else(|| {
        (SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .map(|d| d.as_nanos() as u64)
            .unwrap_or(42)
            % 1_000_000_000) as f64
    });
    req.set("seed", Json::Number(seed));
    req
}

fn parse_chat(body: &Json) -> Result<ChatInput, String> {
    let messages = body.get("messages").ok_or("missing 'messages' array")?;
    let items = match messages {
        Json::Array(items) if !items.is_empty() && items.len() <= 128 => items,
        Json::Array(_) => return Err("'messages' must contain 1 to 128 messages".into()),
        _ => return Err("'messages' must be a non-empty array".into()),
    };
    let mut clean = Vec::new();
    for m in items {
        let role = m
            .get_str("role")
            .ok_or("each message needs a 'role' string")?;
        if !matches!(role, "system" | "user" | "assistant") {
            return Err(format!(
                "unknown role '{}' (use system, user or assistant)",
                role
            ));
        }
        // content: plain string, or OpenAI content-parts array of text.
        let content = match m.get("content") {
            Some(Json::String(s)) => s.clone(),
            Some(Json::Array(parts)) => {
                let mut text = String::new();
                for part in parts {
                    match part.get_str("type") {
                        Some("text") | None => {
                            if let Some(t) = part.get_str("text") {
                                text.push_str(t);
                            }
                        }
                        Some(other) => {
                            return Err(format!(
                                "content part type '{other}' is not supported (text only)"
                            ))
                        }
                    }
                }
                if text.is_empty() {
                    return Err("message content parts contain no text".into());
                }
                text
            }
            _ => return Err("each message needs 'content' text".into()),
        };
        let mut msg = Json::obj();
        msg.set("role", Json::String(role.to_string()));
        msg.set("content", Json::String(content));
        clean.push(msg);
    }
    let (max_tokens, temperature, stream) = parse_generation_fields(body)?;
    let mut req = worker_request(max_tokens, temperature, valid_seed(body.get_num("seed"))?);
    req.set("messages", Json::Array(clean));
    Ok(ChatInput {
        worker_request: req,
        stream,
    })
}

fn parse_completion(body: &Json) -> Result<ChatInput, String> {
    let prompt = body.get_str("prompt").ok_or("missing 'prompt' string")?;
    if prompt.is_empty() {
        return Err("'prompt' must not be empty".into());
    }
    let (max_tokens, temperature, stream) = parse_generation_fields(body)?;
    let mut req = worker_request(max_tokens, temperature, valid_seed(body.get_num("seed"))?);
    req.set("prompt", Json::String(prompt.to_string()));
    Ok(ChatInput {
        worker_request: req,
        stream,
    })
}

// --------------------------------------------------------------- routes
fn usage_json(outcome: &GenOutcome) -> Json {
    let mut usage = Json::obj();
    usage.set("prompt_tokens", Json::Number(outcome.prompt_tokens as f64));
    usage.set(
        "completion_tokens",
        Json::Number(outcome.completion_tokens as f64),
    );
    usage.set(
        "total_tokens",
        Json::Number(
            outcome
                .prompt_tokens
                .saturating_add(outcome.completion_tokens) as f64,
        ),
    );
    usage
}

fn handle_generation(server: &Arc<Server>, stream: &mut TcpStream, req: &Request, chat: bool) {
    // Require JSON content type: blocks simple-request CSRF from websites.
    let ct_ok = req
        .content_type
        .as_deref()
        .map(|ct| {
            ct.split(';')
                .next()
                .unwrap_or("")
                .trim()
                .eq_ignore_ascii_case("application/json")
        })
        .unwrap_or(false);
    if !ct_ok {
        return send_error_origin(
            stream,
            415,
            "Content-Type must be application/json",
            req.origin.as_deref(),
        );
    }
    let body_text = match std::str::from_utf8(&req.body) {
        Ok(t) => t,
        Err(_) => {
            return send_error_origin(
                stream,
                400,
                "request body is not valid UTF-8 JSON",
                req.origin.as_deref(),
            )
        }
    };
    let body = match json::parse(body_text) {
        Ok(b) if matches!(b, Json::Object(_)) => b,
        Ok(_) => {
            return send_error_origin(
                stream,
                400,
                "request body must be a JSON object",
                req.origin.as_deref(),
            )
        }
        Err(e) => {
            return send_error_origin(
                stream,
                400,
                &format!("bad JSON: {}", e),
                req.origin.as_deref(),
            )
        }
    };
    let input = match if chat {
        parse_chat(&body)
    } else {
        parse_completion(&body)
    } {
        Ok(i) => i,
        Err(e) => return send_error_origin(stream, 400, &e, req.origin.as_deref()),
    };
    let id = new_id(
        if chat { "chatcmpl" } else { "cmpl" },
        server.requests.fetch_add(1, Ordering::SeqCst),
    );
    let started = Instant::now();

    if input.stream {
        // Server-Sent Events, token by token (like vLLM/OpenAI).
        let cors = cors_origin(req.origin.as_deref())
            .map(|o| format!("Access-Control-Allow-Origin: {o}\r\nVary: Origin\r\n"))
            .unwrap_or_default();
        let head = format!("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n{cors}Connection: close\r\n\r\n");
        if stream.write_all(head.as_bytes()).is_err() {
            return;
        }
        let _ = stream.flush();
        let send_chunk = |stream: &mut TcpStream,
                          delta: Json,
                          finish: Option<&str>,
                          usage: Option<Json>|
         -> bool {
            let mut choice = Json::obj();
            choice.set("index", Json::Number(0.0));
            if chat {
                choice.set("delta", delta);
            } else if let Json::String(text) = delta {
                choice.set("text", Json::String(text));
            }
            choice.set(
                "finish_reason",
                match finish {
                    Some(f) => Json::String(f.to_string()),
                    None => Json::Null,
                },
            );
            let mut chunk = Json::obj();
            chunk.set("id", Json::String(id.clone()));
            chunk.set(
                "object",
                Json::String(
                    if chat {
                        "chat.completion.chunk"
                    } else {
                        "text_completion"
                    }
                    .into(),
                ),
            );
            chunk.set("created", Json::Number(now_unix() as f64));
            chunk.set("model", Json::String(server.model_id.clone()));
            chunk.set("choices", Json::Array(vec![choice]));
            if let Some(u) = usage {
                chunk.set("usage", u);
            }
            stream
                .write_all(format!("data: {}\n\n", chunk.dump()).as_bytes())
                .is_ok()
                && stream.flush().is_ok()
        };
        if chat {
            let mut delta = Json::obj();
            delta.set("role", Json::String("assistant".into()));
            delta.set("content", Json::String(String::new()));
            let _ = send_chunk(stream, delta, None, None);
        }
        let stream_ref = &mut *stream;
        let result = server.generate(&input.worker_request, |token| {
            if chat {
                let mut delta = Json::obj();
                delta.set("content", Json::String(token.to_string()));
                send_chunk(stream_ref, delta, None, None)
            } else {
                send_chunk(stream_ref, Json::String(token.to_string()), None, None)
            }
        });
        match result {
            Ok(outcome) => {
                let empty = if chat {
                    Json::obj()
                } else {
                    Json::String(String::new())
                };
                let _ = send_chunk(
                    stream,
                    empty,
                    Some(&outcome.finish_reason),
                    Some(usage_json(&outcome)),
                );
                let _ = stream.write_all(b"data: [DONE]\n\n");
                let _ = stream.flush();
                log(server, req, 200, started, Some(&outcome));
            }
            Err((status, message)) => {
                // Headers already sent: report the error as an SSE event.
                let mut err = Json::obj();
                err.set("message", Json::String(message));
                err.set("code", Json::Number(status as f64));
                let mut body = Json::obj();
                body.set("error", err);
                let _ = stream.write_all(format!("data: {}\n\n", body.dump()).as_bytes());
                let _ = stream.flush();
                log(server, req, status, started, None);
            }
        }
        return;
    }

    let mut text = String::new();
    match server.generate(&input.worker_request, |token| {
        text.push_str(token);
        true
    }) {
        Ok(outcome) => {
            let mut choice = Json::obj();
            choice.set("index", Json::Number(0.0));
            if chat {
                let mut message = Json::obj();
                message.set("role", Json::String("assistant".into()));
                message.set("content", Json::String(text));
                choice.set("message", message);
            } else {
                choice.set("text", Json::String(text));
            }
            choice.set("finish_reason", Json::String(outcome.finish_reason.clone()));
            let mut body = Json::obj();
            body.set("id", Json::String(id));
            body.set(
                "object",
                Json::String(
                    if chat {
                        "chat.completion"
                    } else {
                        "text_completion"
                    }
                    .into(),
                ),
            );
            body.set("created", Json::Number(now_unix() as f64));
            body.set("model", Json::String(server.model_id.clone()));
            body.set("choices", Json::Array(vec![choice]));
            body.set("usage", usage_json(&outcome));
            send_json(stream, 200, &body);
            log(server, req, 200, started, Some(&outcome));
        }
        Err((status, message)) => {
            send_error(stream, status, &message);
            log(server, req, status, started, None);
        }
    }
}

fn log(
    server: &Server,
    req: &Request,
    status: u16,
    started: Instant,
    outcome: Option<&GenOutcome>,
) {
    let _ = server;
    match outcome {
        Some(o) => {
            let secs = started.elapsed().as_secs_f64();
            let tok_s = if secs > 0.0 {
                o.completion_tokens as f64 / secs
            } else {
                0.0
            };
            println!(
                "[{} {}] {} - {} prompt + {} generated tokens, {:.1} tok/s total",
                crate::ui::sanitize(&req.method),
                crate::ui::sanitize(&req.path),
                status,
                o.prompt_tokens,
                o.completion_tokens,
                tok_s
            );
        }
        None => println!(
            "[{} {}] {} - {:.0} ms",
            crate::ui::sanitize(&req.method),
            crate::ui::sanitize(&req.path),
            status,
            started.elapsed().as_millis()
        ),
    }
    let _ = std::io::stdout().flush();
}

fn handle(server: Arc<Server>, mut stream: TcpStream) {
    let _ = stream.set_nodelay(true); // tokens must not wait for Nagle
    let _ = stream.set_read_timeout(Some(Duration::from_secs(60)));
    let _ = stream.set_write_timeout(Some(Duration::from_secs(120)));
    let req = match read_request(&stream) {
        Ok(Some(r)) => r,
        Ok(None) => return,
        Err((status, message)) => return send_error(&mut stream, status, &message),
    };
    if !host_allowed(&server.args.host, req.host.as_deref()) {
        return send_error(&mut stream, 400, "bad Host header");
    }
    let started = Instant::now();
    match (req.method.as_str(), req.path.as_str()) {
        ("OPTIONS", "/v1/chat/completions")
        | ("OPTIONS", "/v1/completions")
        | ("OPTIONS", "/v1/models")
        | ("OPTIONS", "/health") => send_cors(
            &mut stream,
            200,
            "text/plain",
            b"",
            req.origin.as_deref(),
            None,
        ),
        ("GET", "/") => {
            let html = format!(
                "<!doctype html><html><head><meta charset=utf-8><title>Diammany</title></head>\
                 <body style=\"font-family:sans-serif;max-width:640px;margin:40px auto;line-height:1.5\">\
                 <h1>Diammany is running</h1>\
                 <p>Model: <b>{}</b> (loaded in RAM, private, offline)</p>\
                 <p>Send questions to this link from Python or any app:</p>\
                 <pre>POST /v1/chat/completions\nGET  /v1/models\nGET  /health</pre>\
                 <p>Example:</p><pre>curl http://{}:{}/v1/chat/completions \\\n  -H 'Content-Type: application/json' \\\n  -d '{{\"messages\":[{{\"role\":\"user\",\"content\":\"What is the capital of France?\"}}]}}'</pre>\
                 </body></html>",
                crate::ui::html_escape(&server.model_id),
                crate::ui::html_escape(&server.args.host),
                server.bound_port.load(Ordering::SeqCst));
            send(
                &mut stream,
                200,
                "text/html; charset=utf-8",
                html.as_bytes(),
            );
        }
        ("GET", "/health") => {
            let mut body = Json::obj();
            body.set("status", Json::String("ok".into()));
            body.set("model", Json::String(server.model_id.clone()));
            body.set("busy", Json::Bool(server.busy.load(Ordering::SeqCst)));
            body.set(
                "waiting",
                Json::Number(server.waiting.load(Ordering::SeqCst) as f64),
            );
            send_json(&mut stream, 200, &body);
        }
        ("GET", "/v1/models") => {
            let mut model = Json::obj();
            model.set("id", Json::String(server.model_id.clone()));
            model.set("object", Json::String("model".into()));
            model.set("created", Json::Number(now_unix() as f64));
            model.set("owned_by", Json::String("diammany".into()));
            let mut body = Json::obj();
            body.set("object", Json::String("list".into()));
            body.set("data", Json::Array(vec![model]));
            send_json(&mut stream, 200, &body);
        }
        ("POST", "/v1/chat/completions") => handle_generation(&server, &mut stream, &req, true),
        ("POST", "/v1/completions") => handle_generation(&server, &mut stream, &req, false),
        (_, "/health")
        | (_, "/v1/models")
        | (_, "/v1/chat/completions")
        | (_, "/v1/completions")
        | (_, "/") => {
            let allow = if req.path.starts_with("/v1/chat") || req.path == "/v1/completions" {
                "POST, OPTIONS"
            } else {
                "GET, OPTIONS"
            };
            let mut err = Json::obj();
            err.set(
                "message",
                Json::String("wrong method for this endpoint".into()),
            );
            err.set("type", Json::String("invalid_request_error".into()));
            err.set("code", Json::Number(405.0));
            let mut body = Json::obj();
            body.set("error", err);
            send_cors(
                &mut stream,
                405,
                "application/json",
                body.dump().as_bytes(),
                req.origin.as_deref(),
                Some(allow),
            );
            log(&server, &req, 405, started, None);
        }
        _ => {
            send_error(
                &mut stream,
                404,
                "unknown endpoint (try /health, /v1/models, /v1/chat/completions)",
            );
            log(&server, &req, 404, started, None);
        }
    }
}

pub fn serve(args: ServeArgs) -> i32 {
    let core_path = match crate::client::find_core() {
        Some(p) => p,
        None => {
            eprintln!("Error: cannot find the generation core (engine-core) next to this program.");
            return 1;
        }
    };
    let model_id = Path::new(&args.model)
        .file_stem()
        .map(|s| s.to_string_lossy().to_string())
        .unwrap_or_else(|| "model".to_string());
    let server = Arc::new(Server {
        args,
        core_path,
        model_id,
        worker: Mutex::new(None),
        busy: AtomicBool::new(false),
        waiting: AtomicUsize::new(0),
        requests: AtomicU64::new(0),
        connections: AtomicUsize::new(0),
        bound_port: AtomicUsize::new(0),
    });
    if !is_loopback_host(&server.args.host) {
        eprintln!(
            "  WARNING: --host {} exposes this API beyond this computer.",
            server.args.host
        );
        eprintln!("  There is NO password/authentication. Anyone who can reach");
        eprintln!(
            "  {}:{} can use your model. Only do this on a network you trust.",
            server.args.host, server.args.port
        );
    }

    // Load the model once, before accepting requests (like vLLM startup).
    println!("  Loading model into RAM (one time): {}", server.args.model);
    let _ = std::io::stdout().flush();
    match server.spawn_worker() {
        Ok(worker) => {
            println!(
                "Model loaded: {} (context {} tokens, {} threads)",
                worker.model_name, worker.ctx, server.args.threads
            );
            *server.worker.lock().unwrap() = Some(worker);
        }
        Err(e) => {
            eprintln!("Error: {}", e);
            return 1;
        }
    }

    let listener = match TcpListener::bind((server.args.host.as_str(), server.args.port)) {
        Ok(l) => l,
        Err(e) => {
            eprintln!(
                "Error: cannot listen on {}:{} - {} (is another server using this port?)",
                server.args.host, server.args.port, e
            );
            return 1;
        }
    };
    let actual_port = listener
        .local_addr()
        .map(|a| a.port())
        .unwrap_or(server.args.port);
    server
        .bound_port
        .store(actual_port as usize, Ordering::SeqCst);
    // Ctrl+C handling: Unix signals / Windows console handler, both
    // set the same SHUTDOWN atomic so shutdown is clean everywhere.
    #[cfg(unix)]
    // SAFETY: on_sigint only touches an AtomicBool and _exit on second
    // signal — both async-signal-safe. signal() return is checked.
    unsafe {
        extern "C" {
            fn signal(signum: i32, handler: Option<extern "C" fn(i32)>) -> usize;
        }
        if signal(2, Some(on_sigint)) == usize::MAX || signal(15, Some(on_sigint)) == usize::MAX {
            eprintln!("Warning: could not install Ctrl+C handler; use kill to stop.");
        }
    }
    #[cfg(windows)]
    unsafe {
        extern "system" fn on_console_ctrl(kind: u32) -> i32 {
            // Only Ctrl+C (0) and Ctrl+Break (1); let close/logoff/
            // shutdown events take their default path.
            if kind <= 1 {
                if SHUTDOWN.swap(true, Ordering::SeqCst) {
                    std::process::exit(130);
                }
                1 // handled
            } else {
                0
            }
        }
        extern "system" {
            fn SetConsoleCtrlHandler(h: Option<extern "system" fn(u32) -> i32>, add: i32) -> i32;
        }
        // SAFETY: handler only touches an AtomicBool / exits on repeat.
        if SetConsoleCtrlHandler(Some(on_console_ctrl), 1) == 0 {
            eprintln!("Warning: could not install Ctrl+C handler.");
        }
    }
    if let Err(e) = listener.set_nonblocking(true) {
        eprintln!("Error: cannot set listener non-blocking: {e}");
        return 1;
    }
    println!();
    println!("============================================================");
    println!(
        "  \u{25c6} Diammany v{} \u{2014} server is READY",
        crate::ui::VERSION
    );
    println!("  Your link:  http://{}:{}", server.args.host, actual_port);
    println!(
        "  Model:      {} (in RAM, private, offline)",
        server.model_id
    );
    println!("  Endpoints:  POST /v1/chat/completions");
    println!("              POST /v1/completions");
    println!("              GET  /v1/models   GET /health");
    println!("  Try it:     python3 examples/python_client.py");
    println!("  Stop:       Ctrl+C");
    println!("============================================================");
    let _ = std::io::stdout().flush();

    let mut accept_errors = 0u32;
    while !SHUTDOWN.load(Ordering::SeqCst) {
        match listener.accept() {
            Ok((stream, _addr)) => {
                accept_errors = 0;
                if server.connections.load(Ordering::SeqCst) >= MAX_CONNECTIONS {
                    let mut stream = stream;
                    send_error(&mut stream, 503, "too many connections; retry shortly");
                    continue;
                }
                server.connections.fetch_add(1, Ordering::SeqCst);
                let server = Arc::clone(&server);
                std::thread::spawn(move || {
                    handle(Arc::clone(&server), stream);
                    server.connections.fetch_sub(1, Ordering::SeqCst);
                });
            }
            Err(ref e) if e.kind() == std::io::ErrorKind::WouldBlock => {
                std::thread::sleep(Duration::from_millis(20));
            }
            Err(e) => {
                accept_errors += 1;
                if accept_errors > 100 {
                    eprintln!("Too many accept errors (last: {e}); shutting down.");
                    break;
                }
                eprintln!("accept error: {}", e);
                std::thread::sleep(Duration::from_millis(50 * u64::from(accept_errors.min(20))));
            }
        }
    }
    println!("\nShutting down...");
    // try_lock: if a generation holds the worker, the process exits
    // anyway below (second Ctrl+C force-exits immediately).
    if let Ok(mut guard) = server.worker.try_lock() {
        kill_worker(&mut guard);
    }
    println!("Server stopped. Bye.");
    0
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn cors_only_localhost() {
        assert!(cors_origin(Some("http://localhost:3000")).is_some());
        assert!(cors_origin(Some("http://127.0.0.1:8080")).is_some());
        assert!(cors_origin(Some("http://[::1]:8080")).is_some());
        assert!(cors_origin(Some("https://evil.example")).is_none());
        assert!(cors_origin(Some("http://localhost.evil.example")).is_none());
        assert!(cors_origin(Some("http://user@localhost@evil.example")).is_none());
        assert!(cors_origin(None).is_none());
    }
    #[test]
    fn host_check_blocks_rebinding() {
        assert!(host_allowed("127.0.0.1", Some("127.0.0.1:8080")));
        assert!(host_allowed("127.0.0.1", Some("localhost")));
        assert!(!host_allowed("127.0.0.1", Some("evil.example")));
        assert!(!host_allowed("127.0.0.1", None));
        assert!(host_allowed("0.0.0.0", Some("anything")));
    }
    #[test]
    fn generation_field_validation() {
        let body = json::parse(r#"{"max_tokens":1.9}"#).unwrap();
        assert!(parse_generation_fields(&body).is_err());
        let body = json::parse(r#"{"tools":[]}"#).unwrap();
        assert!(parse_generation_fields(&body).is_err());
        assert!(valid_seed(Some(-1.0)).is_err());
        assert!(valid_seed(Some(42.0)).is_ok());
    }
}
