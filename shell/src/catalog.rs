//! Curated model catalog + local model store.
//!
//! Only models our engine actually runs today (llama/qwen2 GGUF, Q4_0/Q8_0
//! kernels; no K-quants yet) and only licence-checked sources
//! (Apache-2.0, bartowski GGUF conversions on Hugging Face).
//! Every entry was downloaded and verified to load + generate with our
//! engine before being listed (see TASKS.md T0.17).

use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

#[derive(Clone, Debug)]
pub struct ModelEntry {
    pub id: &'static str,     // short name users type: diammany pull smollm2-135m
    pub name: &'static str,   // display name
    pub params: &'static str, // "135M"
    pub quant: &'static str,  // "Q4_0"
    pub file: &'static str,   // file name on disk
    pub url: &'static str,
    pub size_bytes: u64, // exact download size
    pub sha256: Option<&'static str>,
    pub ram_mb: f64,  // approx RAM while running (ctx 1024)
    pub context: u32, // native context
    pub licence: &'static str,
    pub tier: &'static str,  // Fast / Balanced / Quality
    pub about: &'static str, // one simple line
}

pub const CATALOG: &[ModelEntry] = &[
    ModelEntry {
        id: "smollm2-135m",
        name: "SmolLM2 135M Instruct",
        params: "135M", quant: "Q4_0",
        file: "SmolLM2-135M-Instruct-Q4_0.gguf",
        url: "https://huggingface.co/bartowski/SmolLM2-135M-Instruct-GGUF/resolve/main/SmolLM2-135M-Instruct-Q4_0.gguf",
        size_bytes: 91_893_088,
        sha256: Some("bcc3af2849ad6095af57e9b5cd43775256efdc66e306acb529172f92d0c04b03"),
        ram_mb: 220.0, context: 8192, licence: "Apache-2.0", tier: "Fast",
        about: "Tiny and quick. Good for very old PCs and simple questions.",
    },
    ModelEntry {
        id: "smollm2-135m-q8",
        name: "SmolLM2 135M Instruct (Q8, best quality)",
        params: "135M", quant: "Q8_0",
        file: "SmolLM2-135M-Instruct-Q8_0.gguf",
        url: "https://huggingface.co/bartowski/SmolLM2-135M-Instruct-GGUF/resolve/main/SmolLM2-135M-Instruct-Q8_0.gguf",
        size_bytes: 144_811_360,
        sha256: Some("5a1395716f7913741cc51d98581b9b1228d80987a9f7d3664106742eb06bba83"),
        ram_mb: 280.0, context: 8192, licence: "Apache-2.0", tier: "Fast",
        about: "Same tiny model, less squeezed = slightly better answers.",
    },
    ModelEntry {
        id: "smollm2-360m",
        name: "SmolLM2 360M Instruct",
        params: "360M", quant: "Q4_0",
        file: "SmolLM2-360M-Instruct-Q4_0.gguf",
        url: "https://huggingface.co/bartowski/SmolLM2-360M-Instruct-GGUF/resolve/main/SmolLM2-360M-Instruct-Q4_0.gguf",
        size_bytes: 229_733_280,
        sha256: Some("c3608933eb6e5763b87f769bda40c204dc158333668c7af214644fe39da58627"),
        ram_mb: 400.0, context: 8192, licence: "Apache-2.0", tier: "Balanced",
        about: "Smarter than 135M, still light. Nice middle choice.",
    },
    ModelEntry {
        id: "qwen2.5-0.5b",
        name: "Qwen2.5 0.5B Instruct",
        params: "0.5B", quant: "Q4_0",
        file: "Qwen2.5-0.5B-Instruct-Q4_0.gguf",
        url: "https://huggingface.co/bartowski/Qwen2.5-0.5B-Instruct-GGUF/resolve/main/Qwen2.5-0.5B-Instruct-Q4_0.gguf",
        size_bytes: 352_972_352,
        sha256: Some("c8cd5f37dd1235fb010c45316d4ff8af875e1a4e0ff368b4bf6cacb9053d4919"),
        ram_mb: 520.0, context: 32768, licence: "Apache-2.0", tier: "Balanced",
        about: "Strong small model, many languages, long memory.",
    },
    // NOTE: Qwen2.5-1.5B Q4_0 was tested 2027-01-01 and REJECTED for the
    // catalog: its token embedding tensor is Q6_K, which our kernels do
    // not support yet (Phase 1). We only list models that truly run.
];

pub fn find(id: &str) -> Option<&'static ModelEntry> {
    let key = id.to_lowercase();
    CATALOG.iter().find(|m| {
        m.id == key
            || m.file.to_lowercase() == key
            || m.file.to_lowercase().trim_end_matches(".gguf") == key
    })
}

/// Where downloaded models live. Professional tools keep data in the
/// user's data folder, not next to the program:
///   $DIAMMANY_HOME/models, else $XDG_DATA_HOME/diammany/models,
///   else ~/.local/share/diammany/models
fn abs_env(var: &str) -> Option<PathBuf> {
    let v = std::env::var(var).ok()?;
    let p = PathBuf::from(&v);
    if v.is_empty() || !p.is_absolute() {
        None
    } else {
        Some(p)
    }
}

/// Case-insensitive .gguf check (Windows/macOS filesystems are too).
pub fn is_gguf_name(name: &str) -> bool {
    name.len() > 5 && name.to_lowercase().ends_with(".gguf")
}

pub fn store_dir() -> PathBuf {
    // Platform data folder (same catalog/commands on every OS):
    //   Windows: %APPDATA%\Diammany\models
    //   macOS:   ~/Library/Application Support/Diammany/models
    //   Linux:   $XDG_DATA_HOME/diammany/models or ~/.local/share/diammany/models
    for var in ["DIAMMANY_HOME", "OUR_ENGINE_HOME"] {
        if let Some(h) = abs_env(var) {
            return h.join("models");
        }
    }
    #[cfg(windows)]
    {
        // Models next to the app data: %LOCALAPPDATA%\Diammany\models
        // (falls back to %APPDATA% on very old profiles).
        for var in ["LOCALAPPDATA", "APPDATA"] {
            if let Some(base) = abs_env(var) {
                return base.join("Diammany").join("models");
            }
        }
        if let Some(home) = abs_env("USERPROFILE") {
            return home.join("Diammany").join("models");
        }
    }
    #[cfg(target_os = "macos")]
    if let Some(h) = abs_env("HOME") {
        return h.join("Library/Application Support/Diammany/models");
    }
    if let Some(x) = abs_env("XDG_DATA_HOME") {
        return x.join("diammany").join("models");
    }
    if let Some(h) = abs_env("HOME") {
        return h.join(".local/share/diammany/models");
    }
    std::env::temp_dir().join("diammany-models")
}

/// Folders we search for an installed model file (store first, then the
/// old ./models folder next to where you run the command, for compat).
pub fn search_dirs() -> Vec<PathBuf> {
    let mut dirs = vec![store_dir(), PathBuf::from("./models")];
    // Legacy pre-rebrand store (v0.2.0) so old downloads still work.
    if let Some(h) = abs_env("HOME") {
        dirs.push(h.join(".local/share/our-engine/models"));
    }
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            dirs.push(dir.join("models"));
        }
    }
    let mut seen = std::collections::HashSet::new();
    dirs.retain(|d| seen.insert(d.clone()));
    dirs
}

pub fn installed_path(entry: &ModelEntry) -> Option<PathBuf> {
    search_dirs()
        .iter()
        .map(|d| d.join(entry.file))
        .find(|p| p.is_file())
}

/// Resolve what the user typed: catalog id, file name, or a real path.
pub fn resolve(name: &str) -> Result<PathBuf, String> {
    let p = Path::new(name);
    if p.is_file() && is_gguf_name(name) {
        return Ok(p.to_path_buf());
    }
    if let Some(entry) = find(name) {
        if let Some(path) = installed_path(entry) {
            return Ok(path);
        }
        return Err(format!(
            "model '{}' is not downloaded yet.\n  Get it with:  diammany pull {}  ({} download, {} licence)",
            entry.id, entry.id, crate::ui::fmt_bytes(entry.size_bytes), entry.licence
        ));
    }
    // Maybe a bare file name inside the store / ./models
    // Bare names only ever resolve to .gguf files inside the store —
    // never arbitrary files (rm safety depends on this too).
    if !name.contains('/') && !name.contains('\\') {
        for dir in search_dirs() {
            let cand = dir.join(name);
            if is_gguf_name(name) && cand.is_file() {
                return Ok(cand);
            }
            let cand = dir.join(format!("{name}.gguf"));
            if cand.is_file() {
                return Ok(cand);
            }
        }
    }
    let ids: Vec<&str> = CATALOG.iter().map(|m| m.id).collect();
    Err(format!(
        "I don't know a model called '{}'.\n  See choices with:  diammany models\n  Choices: {}",
        name,
        ids.join(", ")
    ))
}

pub struct Installed {
    pub label: String,
    pub path: PathBuf,
    pub size_bytes: u64,
    pub catalog_id: Option<&'static str>,
}

pub fn list_installed() -> Vec<Installed> {
    let mut out = Vec::new();
    let mut seen = std::collections::HashSet::new();
    for dir in search_dirs() {
        if let Ok(entries) = std::fs::read_dir(&dir) {
            for e in entries.flatten() {
                let path = e.path();
                let name = e.file_name().to_string_lossy().to_string();
                if !is_gguf_name(&name) || !path.is_file() || !seen.insert(name.to_lowercase()) {
                    continue;
                }
                let size = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
                let cat = CATALOG.iter().find(|m| m.file == name);
                out.push(Installed {
                    label: cat
                        .map(|m| m.id.to_string())
                        .unwrap_or_else(|| name.clone()),
                    path,
                    size_bytes: size,
                    catalog_id: cat.map(|m| m.id),
                });
            }
        }
    }
    out.sort_by(|a, b| a.label.cmp(&b.label));
    out
}

/// Download a catalog model with progress bar + resume + checksum.
/// Uses curl (or wget) because Rust std has no HTTPS; both are standard
/// on Ubuntu. Partial file is kept as .part so re-running resumes.
pub fn pull(entry: &ModelEntry) -> Result<PathBuf, String> {
    if entry.sha256.is_none() {
        return Err(format!(
            "catalog entry {} has no pinned sha256; refusing to download",
            entry.id
        ));
    }
    let dir = store_dir();
    std::fs::create_dir_all(&dir).map_err(|e| format!("cannot create {}: {}", dir.display(), e))?;
    let dest = dir.join(entry.file);
    let part = dir.join(format!("{}.part", entry.file));
    // Never follow pre-planted symlinks for dest/.part (overwrite attack).
    for p in [&dest, &part] {
        if let Ok(md) = std::fs::symlink_metadata(p) {
            if md.file_type().is_symlink() {
                return Err(format!(
                    "refusing to use {}: it is a symbolic link. Delete it and retry.",
                    p.display()
                ));
            }
        }
    }
    // One pull per model at a time (lock file, removed on drop).
    let lock_path = dir.join(format!("{}.lock", entry.file));
    let _lock = match std::fs::OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(&lock_path)
    {
        Ok(f) => PullLock {
            path: lock_path.clone(),
            _file: f,
        },
        Err(e) if e.kind() == std::io::ErrorKind::AlreadyExists => {
            return Err(format!(
                "another download of {} seems to be running (lock {}). \
                 If not, delete the lock file and retry.",
                entry.id,
                lock_path.display()
            ));
        }
        Err(e) => return Err(format!("cannot create lock {}: {e}", lock_path.display())),
    };
    if dest.exists() {
        if verify(entry, &dest)? {
            println!(
                "  {} {} is already downloaded and verified.",
                crate::ui::green("✓"),
                entry.id
            );
            println!("  {}", crate::ui::dim(&dest.display().to_string()));
            return Ok(dest);
        }
        println!("  Existing file did not verify; downloading again.");
        let _ = std::fs::remove_file(&dest);
    }
    // .part pre-check: never wedge forever on a complete/oversized/corrupt
    // partial file (curl resume would 416 or checksum-fail identically).
    if let Ok(md) = std::fs::metadata(&part) {
        if md.len() == entry.size_bytes {
            if verify(entry, &part)? {
                return finish_pull(entry, &part, &dest);
            }
            println!("  Partial file is complete-size but corrupt; starting fresh.");
            let _ = std::fs::remove_file(&part);
        } else if md.len() > entry.size_bytes {
            println!("  Partial file is larger than the model; starting fresh.");
            let _ = std::fs::remove_file(&part);
        } else if md.len() > 0 {
            println!(
                "  Resuming download at {} of {}.",
                crate::ui::fmt_bytes(md.len()),
                crate::ui::fmt_bytes(entry.size_bytes)
            );
        }
    }
    // Disk-space check before a big download (approx, via doctor data).
    let free_mb = crate::sysinfo::collect().disk_free_mb;
    let need_mb = entry.size_bytes as f64 / 1e6 + 50.0;
    if free_mb > 0.0 && free_mb < need_mb {
        return Err(format!(
            "not enough free disk space: need about {} MB, only {} free. \
             Free some space or delete a model with: diammany rm <model>",
            need_mb as u64,
            crate::ui::fmt_mb(free_mb)
        ));
    }
    println!(
        "  Downloading {} ({}, {} licence)",
        crate::ui::bold(entry.name),
        crate::ui::fmt_bytes(entry.size_bytes),
        entry.licence
    );
    println!("  From: {}", crate::ui::dim(entry.url));
    println!("  To:   {}", crate::ui::dim(&dest.display().to_string()));
    // Up to two attempts: a range/resume failure restarts from zero once.
    for attempt in 0..2 {
        let status = download(entry, &part);
        match status {
            Ok(s) if s.success() => break,
            Ok(s) => {
                // curl exit 33 = range error (server cannot resume).
                if s.code() == Some(33) && attempt == 0 {
                    println!("  Server cannot resume; restarting download from the beginning.");
                    let _ = std::fs::remove_file(&part);
                    continue;
                }
                return Err(format!(
                    "download stopped ({s}). Run the same command again to resume where it stopped."));
            }
            Err(e) => return Err(e),
        }
    }
    let size = std::fs::metadata(&part).map(|m| m.len()).unwrap_or(0);
    if size != entry.size_bytes {
        return Err(format!(
            "downloaded size {} does not match expected {} - file kept as .part, run pull again",
            crate::ui::fmt_bytes(size),
            crate::ui::fmt_bytes(entry.size_bytes)
        ));
    }
    if !verify(entry, &part)? {
        // Corrupt full-size file: delete it so the next run can succeed
        // instead of failing identically forever.
        let _ = std::fs::remove_file(&part);
        return Err(
            "checksum (sha256) does not match - refused and deleted the bad file. \
                    Run pull again to retry."
                .into(),
        );
    }
    finish_pull(entry, &part, &dest)
}

struct PullLock {
    path: PathBuf,
    _file: std::fs::File,
}
impl Drop for PullLock {
    fn drop(&mut self) {
        let _ = std::fs::remove_file(&self.path);
    }
}

fn finish_pull(entry: &ModelEntry, part: &Path, dest: &Path) -> Result<PathBuf, String> {
    // fsync before rename so a crash cannot leave a corrupt "installed"
    // model; fsync the directory after (Unix) so the rename is durable.
    if let Ok(f) = std::fs::File::open(part) {
        let _ = f.sync_all();
    }
    std::fs::rename(part, dest).map_err(|e| format!("cannot move model into place: {e}"))?;
    #[cfg(unix)]
    if let Some(dir) = dest.parent() {
        if let Ok(d) = std::fs::File::open(dir) {
            let _ = d.sync_all();
        }
    }
    println!("  {} Done and verified. Try it:", crate::ui::green("✓"));
    println!("      diammany chat {}", entry.id);
    println!("      diammany serve {} --port 8080", entry.id);
    Ok(dest.to_path_buf())
}

fn download(entry: &ModelEntry, part: &Path) -> Result<std::process::ExitStatus, String> {
    if which("curl") {
        let mut cmd = Command::new("curl");
        // HTTPS only, no downgrade redirects, bounded redirects/timeouts.
        cmd.args([
            "-L",
            "--fail",
            "-C",
            "-",
            "--proto",
            "=https",
            "--proto-redir",
            "=https",
            "--max-redirs",
            "10",
            "--connect-timeout",
            "30",
            "--speed-limit",
            "1024",
            "--speed-time",
            "120",
        ]);
        if std::io::IsTerminal::is_terminal(&std::io::stderr()) {
            cmd.arg("--progress-bar");
        } else {
            cmd.arg("-sS");
        }
        cmd.arg("-o")
            .arg(part)
            .arg(entry.url)
            .stdin(Stdio::null())
            .status()
            .map_err(|e| format!("cannot start curl: {e}"))
    } else if which("wget") {
        Command::new("wget")
            .args([
                "-c",
                "--https-only",
                "--max-redirect=10",
                "--timeout=60",
                "--tries=3",
                "-O",
            ])
            .arg(part)
            .arg(entry.url)
            .stdin(Stdio::null())
            .status()
            .map_err(|e| format!("cannot start wget: {e}"))
    } else {
        Err(
            "need curl to download (Linux: sudo apt install curl; Windows 10/11 includes curl.exe)"
                .into(),
        )
    }
}

fn verify(entry: &ModelEntry, path: &Path) -> Result<bool, String> {
    let size = std::fs::metadata(path).map(|m| m.len()).unwrap_or(0);
    if size != entry.size_bytes {
        return Ok(false);
    }
    match entry.sha256 {
        Some(expected) => Ok(sha256_file(path)? == expected),
        // No pinned checksum = refuse. Integrity must never silently
        // downgrade to size-only for a future catalog entry.
        None => Err(format!(
            "catalog entry {} has no pinned sha256; refusing",
            entry.id
        )),
    }
}

fn is_executable(p: &Path) -> bool {
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::metadata(p)
            .map(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
            .unwrap_or(false)
    }
    #[cfg(not(unix))]
    {
        p.is_file()
    }
}

fn which(prog: &str) -> bool {
    // Windows: curl.exe ships with Windows 10/11 in System32.
    let names: Vec<String> = if cfg!(windows) {
        vec![prog.to_string(), format!("{prog}.exe")]
    } else {
        vec![prog.to_string()]
    };
    std::env::var_os("PATH")
        .map(|paths| {
            std::env::split_paths(&paths)
                // Skip empty/relative PATH entries: they mean "current
                // directory", where a planted curl could wait.
                .filter(|d| d.is_absolute())
                .any(|d| names.iter().any(|n| is_executable(&d.join(n))))
        })
        .unwrap_or(false)
}

// ------------------------------------------------------------- SHA-256
// Own implementation (std has none), FIPS 180-4. Tested vs known vectors.
const K: [u32; 64] = [
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
];

pub struct Sha256 {
    h: [u32; 8],
    buf: [u8; 64],
    buf_len: usize,
    total: u64,
}

impl Sha256 {
    pub fn new() -> Self {
        Sha256 {
            h: [
                0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
                0x5be0cd19,
            ],
            buf: [0; 64],
            buf_len: 0,
            total: 0,
        }
    }
    fn compress(&mut self, block: &[u8]) {
        let mut w = [0u32; 64];
        for i in 0..16 {
            w[i] = u32::from_be_bytes(block[i * 4..i * 4 + 4].try_into().unwrap());
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16]
                .wrapping_add(s0)
                .wrapping_add(w[i - 7])
                .wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut h] = self.h;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let t1 = h
                .wrapping_add(s1)
                .wrapping_add(ch)
                .wrapping_add(K[i])
                .wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            h = g;
            g = f;
            f = e;
            e = d.wrapping_add(t1);
            d = c;
            c = b;
            b = a;
            a = t1.wrapping_add(t2);
        }
        self.h = [
            self.h[0].wrapping_add(a),
            self.h[1].wrapping_add(b),
            self.h[2].wrapping_add(c),
            self.h[3].wrapping_add(d),
            self.h[4].wrapping_add(e),
            self.h[5].wrapping_add(f),
            self.h[6].wrapping_add(g),
            self.h[7].wrapping_add(h),
        ];
    }
    pub fn update(&mut self, mut data: &[u8]) {
        self.total = self.total.wrapping_add(data.len() as u64);
        if self.buf_len > 0 {
            let take = (64 - self.buf_len).min(data.len());
            self.buf[self.buf_len..self.buf_len + take].copy_from_slice(&data[..take]);
            self.buf_len += take;
            data = &data[take..];
            if self.buf_len == 64 {
                let block = self.buf;
                self.compress(&block);
                self.buf_len = 0;
            }
        }
        while data.len() >= 64 {
            self.compress(&data[..64]);
            data = &data[64..];
        }
        if !data.is_empty() {
            self.buf[..data.len()].copy_from_slice(data);
            self.buf_len = data.len();
        }
    }
    pub fn finish_hex(mut self) -> String {
        let bit_len = self.total.wrapping_mul(8);
        self.update(&[0x80]);
        while self.buf_len != 56 {
            self.update(&[0]);
        }
        // Append length without counting it in total.
        let len_bytes = bit_len.to_be_bytes();
        self.buf[56..64].copy_from_slice(&len_bytes);
        let block = self.buf;
        self.compress(&block);
        self.h.iter().map(|x| format!("{x:08x}")).collect()
    }
}

pub fn sha256_file(path: &Path) -> Result<String, String> {
    let mut file =
        std::fs::File::open(path).map_err(|e| format!("cannot open {}: {}", path.display(), e))?;
    let mut hasher = Sha256::new();
    let mut buf = vec![0u8; 1 << 20];
    loop {
        let n = file
            .read(&mut buf)
            .map_err(|e| format!("read error: {e}"))?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(hasher.finish_hex())
}

pub fn confirm(question: &str) -> bool {
    print!("  {question} [y/N] ");
    let _ = std::io::stdout().flush();
    let mut line = String::new();
    // Bounded read: a pasted megabyte must not be buffered whole.
    let mut limited = std::io::stdin().lock().take(64);
    if std::io::BufRead::read_line(&mut limited, &mut line).is_err() {
        return false;
    }
    matches!(line.trim().to_lowercase().as_str(), "y" | "yes")
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn sha256_known_vectors() {
        let mut h = Sha256::new();
        h.update(b"");
        assert_eq!(
            h.finish_hex(),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
        let mut h = Sha256::new();
        h.update(b"abc");
        assert_eq!(
            h.finish_hex(),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
        // chunked updates across block boundary
        let mut h = Sha256::new();
        for _ in 0..1000 {
            h.update(b"a");
        }
        let mut h2 = Sha256::new();
        h2.update(&vec![b'a'; 1000]);
        assert_eq!(h.finish_hex(), h2.finish_hex());
    }
    #[test]
    fn catalog_integrity() {
        let mut ids = std::collections::HashSet::new();
        for m in CATALOG {
            assert!(ids.insert(m.id), "duplicate id {}", m.id);
            assert!(
                m.url.starts_with("https://huggingface.co/bartowski/"),
                "{}",
                m.id
            );
            assert!(m.url.ends_with(m.file), "{}", m.id);
            assert!(m.size_bytes > 10_000_000, "{}", m.id);
            assert!(
                m.ram_mb * 1e6 > m.size_bytes as f64,
                "RAM must exceed file: {}",
                m.id
            );
            assert_eq!(m.licence, "Apache-2.0");
            assert!(
                matches!(m.quant, "Q4_0" | "Q8_0"),
                "only kernels we have: {}",
                m.id
            );
            let sha = m.sha256.expect("every catalog entry must pin sha256");
            assert_eq!(sha.len(), 64);
            assert!(sha.chars().all(|c| c.is_ascii_hexdigit()));
        }
        assert!(find("smollm2-135m").is_some());
        assert!(find("Qwen2.5-0.5B").is_some());
        assert!(find("nope").is_none());
    }
    #[test]
    fn store_dir_env_override() {
        std::env::set_var("DIAMMANY_HOME", "/tmp/diammany-test-home");
        assert_eq!(store_dir(), PathBuf::from("/tmp/diammany-test-home/models"));
        std::env::remove_var("DIAMMANY_HOME");
    }
}
