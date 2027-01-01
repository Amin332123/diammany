//! User config: simple `key = value` file, no dependencies.
//! Linux: ~/.config/diammany/config.toml (or $XDG_CONFIG_HOME)
//! Windows: %APPDATA%\Diammany\config.toml
//! macOS: ~/Library/Application Support/Diammany/config.toml
//! Everything optional; command-line flags always win. No telemetry,
//! no account, nothing leaves this computer.

use std::path::PathBuf;

#[derive(Clone, Debug)]
pub struct Config {
    pub threads: i64,
    pub ctx: i64,
    pub max_tokens: i64,
    pub temperature: f64,
    pub port: u16,
    pub default_model: String,
}

impl Default for Config {
    fn default() -> Self {
        Config {
            threads: 2,
            ctx: 1024,
            max_tokens: 256,
            temperature: 0.7,
            port: 8080,
            default_model: String::new(),
        }
    }
}

fn abs_env(var: &str) -> Option<PathBuf> {
    // Ignore empty/relative env values (XDG spec; avoids CWD surprises).
    let v = std::env::var(var).ok()?;
    let p = PathBuf::from(&v);
    if v.is_empty() || !p.is_absolute() {
        None
    } else {
        Some(p)
    }
}

pub fn config_path() -> PathBuf {
    if let Some(h) = abs_env("DIAMMANY_HOME") {
        return h.join("config.toml");
    }
    #[cfg(windows)]
    if let Some(base) = abs_env("APPDATA") {
        return base.join("Diammany").join("config.toml");
    }
    #[cfg(target_os = "macos")]
    if let Some(h) = abs_env("HOME") {
        return h.join("Library/Application Support/Diammany/config.toml");
    }
    if let Some(x) = abs_env("XDG_CONFIG_HOME") {
        return x.join("diammany/config.toml");
    }
    if let Some(h) = abs_env("HOME") {
        return h.join(".config/diammany/config.toml");
    }
    // No home known: never read/write config in the current directory
    // (untrusted); use the OS temp dir as a harmless fallback.
    std::env::temp_dir().join("diammany-config.toml")
}

/// Strip a trailing `# comment`, respecting double-quoted values.
fn strip_comment(line: &str) -> &str {
    let mut in_quotes = false;
    for (i, c) in line.char_indices() {
        match c {
            '"' => in_quotes = !in_quotes,
            '#' if !in_quotes => return line[..i].trim_end(),
            _ => {}
        }
    }
    line.trim_end()
}

fn warn_once(msg: String) {
    static WARNED: std::sync::Once = std::sync::Once::new();
    WARNED.call_once(|| eprintln!("  Warning: {msg}"));
}

pub fn load() -> Config {
    let mut cfg = Config::default();
    let path = config_path();
    let text = match std::fs::read(&path) {
        Ok(bytes) => {
            if bytes.len() > 64 * 1024 {
                warn_once(format!(
                    "config {} is too large; using defaults",
                    path.display()
                ));
                return cfg;
            }
            match String::from_utf8(bytes) {
                Ok(t) => t,
                Err(_) => {
                    warn_once(format!(
                        "config {} is not valid UTF-8; using defaults",
                        path.display()
                    ));
                    return cfg;
                }
            }
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return cfg,
        Err(e) => {
            warn_once(format!(
                "cannot read config {}: {e}; using defaults",
                path.display()
            ));
            return cfg;
        }
    };
    for (lineno, raw) in text.lines().enumerate() {
        let line = strip_comment(raw).trim();
        if line.is_empty() {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            warn_once(format!(
                "config line {} ignored (expected key = value): {}",
                lineno + 1,
                raw.trim()
            ));
            continue;
        };
        let k = k.trim();
        let v = v.trim();
        // Strip one matching pair of quotes only.
        let v = v
            .strip_prefix('"')
            .and_then(|s| s.strip_suffix('"'))
            .unwrap_or(v);
        let bad = |cfg: &Config| {
            let _ = cfg;
            warn_once(format!(
                "config line {}: bad value for {k}: {v}",
                lineno + 1
            ));
        };
        match k {
            "threads" => match v.parse() {
                Ok(n) => cfg.threads = n,
                Err(_) => bad(&cfg),
            },
            "ctx" | "context" => match v.parse() {
                Ok(n) => cfg.ctx = n,
                Err(_) => bad(&cfg),
            },
            "max_tokens" => match v.parse() {
                Ok(n) => cfg.max_tokens = n,
                Err(_) => bad(&cfg),
            },
            "temperature" => match v.parse::<f64>() {
                Ok(n) if n.is_finite() => cfg.temperature = n,
                _ => bad(&cfg),
            },
            "port" => match v.parse() {
                Ok(n) => cfg.port = n,
                Err(_) => bad(&cfg),
            },
            "default_model" | "model" => cfg.default_model = v.to_string(),
            other => warn_once(format!(
                "config line {}: unknown setting '{other}' ignored",
                lineno + 1
            )),
        }
    }
    // Keep values inside safe ranges for weak PCs.
    cfg.threads = cfg.threads.clamp(1, 64);
    cfg.ctx = cfg.ctx.clamp(128, 32768);
    cfg.max_tokens = cfg.max_tokens.clamp(1, 4096);
    if !cfg.temperature.is_finite() {
        cfg.temperature = 0.7;
    }
    cfg.temperature = cfg.temperature.clamp(0.0, 2.0);
    cfg
}

pub const TEMPLATE: &str = "\
# Diammany config — simple settings. Delete a line to use the default.
# Command-line flags always win over this file.
threads = 2            # CPU threads (2 is kind to old PCs)
ctx = 1024             # context size in tokens
max_tokens = 256       # longest answer in chat
temperature = 0.7      # 0 = always best word, higher = more creative
port = 8080            # API server port (diammany serve)
# default_model = \"smollm2-135m\"
";

pub fn init() -> Result<PathBuf, String> {
    use std::io::Write as _;
    let path = config_path();
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)
            .map_err(|e| format!("cannot create {}: {e}", dir.display()))?;
    }
    // create_new: never follow a pre-planted symlink, no TOCTOU overwrite.
    match std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&path)
    {
        Ok(mut f) => {
            f.write_all(TEMPLATE.as_bytes())
                .map_err(|e| format!("cannot write {}: {e}", path.display()))?;
            Ok(path)
        }
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => Ok(path),
        Err(e) => Err(format!("cannot write {}: {e}", path.display())),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn defaults_are_safe() {
        let c = Config::default();
        assert_eq!(c.threads, 2);
        assert_eq!(c.port, 8080);
    }
    #[test]
    fn comment_strip_respects_quotes() {
        assert_eq!(strip_comment("threads = 2 # fast"), "threads = 2");
        assert_eq!(
            strip_comment("default_model = \"a#b\""),
            "default_model = \"a#b\""
        );
    }
    #[test]
    fn template_parses() {
        // Every template line is comment or key=value.
        for line in TEMPLATE.lines() {
            let l = line.split('#').next().unwrap_or("").trim();
            assert!(l.is_empty() || l.contains('='), "bad line: {line}");
        }
    }
}
