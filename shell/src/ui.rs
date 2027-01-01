//! Terminal design: brand, colors (TTY only, NO_COLOR respected), tables.
//! Professional tool feel: consistent header, clean alignment, simple words.

use std::io::IsTerminal;
use std::sync::OnceLock;

pub const BRAND: &str = "Diammany";
pub const TAGLINE: &str = "AI for any computer";
pub const VERSION: &str = "0.4.1"; // single source: /VERSION (test-checked)

/// Windows 10+: turn on ANSI colors in the console (virtual terminal).
#[cfg(windows)]
fn enable_windows_ansi() {
    // SAFETY: GetStdHandle returns a borrowed console handle (not owned,
    // never closed here); mode is a valid local u32 out-param; the calls
    // only toggle virtual-terminal processing on our own console.
    unsafe {
        extern "system" {
            fn GetStdHandle(n: i32) -> isize;
            fn GetConsoleMode(h: isize, mode: *mut u32) -> i32;
            fn SetConsoleMode(h: isize, mode: u32) -> i32;
        }
        let h = GetStdHandle(-11); // STD_OUTPUT_HANDLE
        let mut mode = 0u32;
        if h != 0 && GetConsoleMode(h, &mut mode) != 0 {
            SetConsoleMode(h, mode | 0x0004); // ENABLE_VIRTUAL_TERMINAL_PROCESSING
        }
    }
}
#[cfg(not(windows))]
fn enable_windows_ansi() {}

fn color_on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| {
        enable_windows_ansi();
        std::env::var_os("NO_COLOR").is_none()
            && std::env::var("TERM").map(|t| t != "dumb").unwrap_or(true)
            && std::io::stdout().is_terminal()
    })
}

fn paint(code: &str, s: &str) -> String {
    if color_on() {
        format!("\x1b[{code}m{s}\x1b[0m")
    } else {
        s.to_string()
    }
}
pub fn bold(s: &str) -> String {
    paint("1", s)
}
pub fn dim(s: &str) -> String {
    paint("2", s)
}
pub fn cyan(s: &str) -> String {
    paint("36", s)
}
pub fn green(s: &str) -> String {
    paint("32", s)
}
pub fn yellow(s: &str) -> String {
    paint("33", s)
}
pub fn red(s: &str) -> String {
    paint("31", s)
}
pub fn magenta(s: &str) -> String {
    paint("35", s)
}

pub fn header(subtitle: &str) {
    println!();
    println!(
        "  {}  {}",
        magenta("◆"),
        bold(&format!("{BRAND} \u{2014} {TAGLINE}  v{VERSION}"))
    );
    println!("  {}", dim(subtitle));
    println!("  {}", dim(&"─".repeat(58)));
}

pub fn fmt_bytes(bytes: u64) -> String {
    let b = bytes as f64;
    if b >= 1e9 {
        format!("{:.2} GB", b / 1e9)
    } else if b >= 1e6 {
        format!("{:.0} MB", b / 1e6)
    } else if b >= 1e3 {
        format!("{:.0} KB", b / 1e3)
    } else {
        format!("{bytes} B")
    }
}

pub fn fmt_mb(mb: f64) -> String {
    if !mb.is_finite() || mb <= 0.0 {
        "unknown".to_string()
    } else if mb >= 1000.0 {
        format!("{:.2} GB", mb / 1000.0)
    } else {
        format!("{mb:.0} MB")
    }
}

/// Strip terminal control characters (ESC, OSC, C0/C1) from untrusted
/// text — model output, file names, argv, HTTP log lines — so it cannot
/// inject hyperlinks/clipboard/title sequences into the user's terminal.
/// Keeps \n and \t. Our own ANSI colour codes are added after this.
pub fn sanitize(s: &str) -> String {
    s.chars()
        .filter(|&c| {
            c == '\n'
                || c == '\t'
                || (c >= ' ' && c != '\u{7f}' && !('\u{80}'..='\u{9f}').contains(&c))
        })
        .collect()
}

/// Escape text for interpolation into HTML (server landing page).
pub fn html_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            '&' => out.push_str("&amp;"),
            '<' => out.push_str("&lt;"),
            '>' => out.push_str("&gt;"),
            '"' => out.push_str("&quot;"),
            '\'' => out.push_str("&#39;"),
            c => out.push(c),
        }
    }
    out
}

/// Print a clean table. `align_right` marks numeric columns.
pub fn table(headers: &[&str], rows: &[Vec<String>], align_right: &[bool]) {
    let cols = headers.len();
    let rows: Vec<Vec<String>> = rows
        .iter()
        .map(|r| r.iter().map(|c| sanitize(c)).collect())
        .collect();
    let rows = &rows;
    let mut widths: Vec<usize> = headers.iter().map(|h| visible_width(h)).collect();
    for row in rows {
        for (i, cell) in row.iter().enumerate().take(cols) {
            // width of visible text (strip ANSI + count wide emoji as 2)
            widths[i] = widths[i].max(visible_width(cell));
        }
    }
    let line = |left: &str, mid: &str, right: &str| {
        let mut s = String::from("  ");
        s.push_str(left);
        for (i, w) in widths.iter().enumerate() {
            s.push_str(&"─".repeat(w + 2));
            s.push_str(if i + 1 == cols { right } else { mid });
        }
        println!("{}", dim(&s));
    };
    line("┌", "┬", "┐");
    let mut head = String::from("  │");
    for (i, h) in headers.iter().enumerate() {
        head.push_str(&format!(" {:<width$} │", h, width = widths[i]));
    }
    println!("{}", bold(&head));
    line("├", "┼", "┤");
    for row in rows {
        let mut s = String::from("  │");
        for (i, &width) in widths.iter().enumerate() {
            let _ = width;
            let cell = row.get(i).map(|s| s.as_str()).unwrap_or("");
            let pad = widths[i].saturating_sub(visible_width(cell));
            if align_right.get(i).copied().unwrap_or(false) {
                s.push_str(&format!(" {}{} │", " ".repeat(pad), cell));
            } else {
                s.push_str(&format!(" {}{} │", cell, " ".repeat(pad)));
            }
        }
        println!("{s}");
    }
    line("└", "┴", "┘");
}

fn visible_width(s: &str) -> usize {
    let mut w = 0;
    let mut chars = s.chars();
    while let Some(c) = chars.next() {
        if c == '\x1b' {
            // skip CSI sequence
            for n in chars.by_ref() {
                if n.is_ascii_alphabetic() {
                    break;
                }
            }
            continue;
        }
        w += if (c as u32) >= 0x1100 { 2 } else { 1 };
    }
    w
}

pub fn error(msg: &str) {
    eprintln!("  {} {}", red("✗"), sanitize(msg));
}
pub fn hint(msg: &str) {
    eprintln!("  {} {}", dim("→"), dim(&sanitize(msg)));
}

pub fn success(msg: &str) {
    println!("  {} {}", green("\u{2713}"), msg);
}

/// Tiny spinner for loading steps. Silent when not a terminal, so logs
/// and pipes stay clean (accessibility / NO_COLOR friendly).
pub struct Spinner {
    stop: std::sync::Arc<std::sync::atomic::AtomicBool>,
    handle: Option<std::thread::JoinHandle<()>>,
}
impl Spinner {
    pub fn start(label: &str) -> Spinner {
        use std::io::Write;
        let stop = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        if !std::io::stdout().is_terminal() {
            println!("  {label}...");
            return Spinner { stop, handle: None };
        }
        let flag = stop.clone();
        let label = label.to_string();
        let handle = std::thread::spawn(move || {
            let frames = [
                "\u{280b}", "\u{2819}", "\u{2839}", "\u{2838}", "\u{283c}", "\u{2834}", "\u{2826}",
                "\u{2827}", "\u{2807}", "\u{280f}",
            ];
            let mut i = 0;
            while !flag.load(std::sync::atomic::Ordering::SeqCst) {
                print!("\r  {} {}...", cyan(frames[i % frames.len()]), label);
                let _ = std::io::stdout().flush();
                i += 1;
                std::thread::sleep(std::time::Duration::from_millis(90));
            }
            print!("\r{}\r", " ".repeat(label.len() + 8));
            let _ = std::io::stdout().flush();
        });
        Spinner {
            stop,
            handle: Some(handle),
        }
    }
    /// Stop the spinner without printing (before an error message).
    pub fn stop(mut self) {
        self.stop.store(true, std::sync::atomic::Ordering::SeqCst);
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
    }
    pub fn done(mut self, msg: &str) {
        self.stop.store(true, std::sync::atomic::Ordering::SeqCst);
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
        success(msg);
    }
}
impl Drop for Spinner {
    fn drop(&mut self) {
        self.stop.store(true, std::sync::atomic::Ordering::SeqCst);
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn fmt_sizes() {
        assert_eq!(fmt_bytes(92_000_000), "92 MB");
        assert_eq!(fmt_bytes(937_535_744), "938 MB");
        assert_eq!(fmt_bytes(1_500_000_000), "1.50 GB");
        assert_eq!(fmt_mb(160.0), "160 MB");
        assert_eq!(fmt_mb(1250.0), "1.25 GB");
    }
    #[test]
    fn version_matches_version_file() {
        assert_eq!(VERSION, include_str!("../../VERSION").trim());
    }
    #[test]
    fn sanitize_strips_escapes() {
        assert_eq!(sanitize("a\x1b]8;;http://x\x07b\nc"), "a]8;;http://xb\nc");
        assert_eq!(html_escape("<a>&\"'"), "&lt;a&gt;&amp;&quot;&#39;");
        assert_eq!(fmt_mb(0.0), "unknown");
        assert_eq!(fmt_mb(f64::NAN), "unknown");
    }
    #[test]
    fn visible_width_ignores_ansi() {
        assert_eq!(visible_width("\x1b[32m✅ fits\x1b[0m"), 7);
        assert_eq!(visible_width("abc"), 3);
    }
}
