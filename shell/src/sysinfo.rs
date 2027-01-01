//! Computer check (`diammany doctor`) + honest speed prediction.
//!
//! Cross-platform structure: commands, catalog, prediction formula and
//! API are IDENTICAL on every OS. Only the small "read this machine"
//! functions below are platform-specific:
//!   Linux   — /proc/cpuinfo, /proc/meminfo, /etc/os-release, df, /sys
//!   Windows — GlobalMemoryStatusEx + GetDiskFreeSpaceExW (Win32 FFI,
//!             no crates), CPU from PROCESSOR_IDENTIFIER, ISA via std
//!   macOS   — sysctl (cpu brand, hw.memsize, hw.physicalcpu), df
//! ISA flags come from std::arch feature detection on x86_64/aarch64
//! (works on every OS), with /proc flags as a Linux extra.
//!
//! Prediction idea (simple physics): writing one token reads almost all
//! model weights once, so tok/s ≈ effective memory bandwidth ÷ active
//! weight bytes. We measure raw bandwidth with a short micro-benchmark,
//! then apply a calibration factor for our quantized kernels (measured
//! on real runs, see TASKS.md). Result is a range, labelled "approx" —
//! `diammany bench` measures the real number and closes the honesty loop.

use std::time::Instant;

#[derive(Clone, Debug)]
pub struct SysInfo {
    pub os: String,
    pub kernel: String,
    pub arch: String,
    pub cpu_model: String,
    pub logical_cores: usize,
    pub physical_cores: usize,
    pub avx2_fma: bool,
    pub avx512: bool,
    pub vnni: bool,
    pub neon: bool,
    pub ram_total_mb: f64,
    pub ram_avail_mb: f64,
    pub disk_free_mb: f64,
    pub disk_kind: String,
}

pub fn collect() -> SysInfo {
    let os = read_os_release();
    let kernel = std::fs::read_to_string("/proc/sys/kernel/osrelease")
        .map(|s| s.trim().to_string())
        .unwrap_or_else(|_| "unknown".into());
    let cpuinfo = std::fs::read_to_string("/proc/cpuinfo").unwrap_or_default();
    let mut cpu_model = String::new();
    let mut flags = String::new();
    let mut cores_per_socket = 0usize;
    let mut sockets = std::collections::HashSet::new();
    for line in cpuinfo.lines() {
        if cpu_model.is_empty() {
            if let Some(v) = line.strip_prefix("model name") {
                cpu_model = v
                    .trim_start_matches(|c: char| c.is_whitespace() || c == ':')
                    .trim()
                    .to_string();
            }
        }
        if flags.is_empty() {
            if let Some(v) = line.strip_prefix("flags") {
                flags = v.to_string();
            }
            if let Some(v) = line.strip_prefix("Features") {
                flags = v.to_string();
            }
        }
        if let Some(v) = line.strip_prefix("cpu cores") {
            cores_per_socket = v
                .trim_start_matches(|c: char| c.is_whitespace() || c == ':')
                .trim()
                .parse()
                .unwrap_or(0);
        }
        if let Some(v) = line.strip_prefix("physical id") {
            sockets.insert(
                v.trim_start_matches(|c: char| c.is_whitespace() || c == ':')
                    .trim()
                    .to_string(),
            );
        }
    }
    if cpu_model.is_empty() {
        cpu_model = std::env::var("PROCESSOR_IDENTIFIER").unwrap_or_else(|_| "unknown CPU".into());
    }
    let has = |f: &str| flags.split_whitespace().any(|x| x == f);
    let logical = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(1);
    let physical = if cores_per_socket > 0 {
        (cores_per_socket * sockets.len().max(1)).min(logical)
    } else {
        logical
    };
    let (ram_total_mb, ram_avail_mb) = read_meminfo();
    let (disk_free_mb, disk_kind) = disk_info();
    let mut info = SysInfo {
        os,
        kernel,
        arch: std::env::consts::ARCH.to_string(),
        cpu_model,
        logical_cores: logical,
        physical_cores: physical.max(1),
        avx2_fma: has("avx2") && has("fma"),
        avx512: has("avx512f"),
        vnni: has("avx512_vnni") || has("avx_vnni"),
        neon: has("neon") || has("asimd"),
        ram_total_mb,
        ram_avail_mb,
        disk_free_mb,
        disk_kind,
    };
    // ISA from the CPU itself (all OSes), not only Linux /proc flags.
    #[cfg(target_arch = "x86_64")]
    {
        info.avx2_fma =
            std::is_x86_feature_detected!("avx2") && std::is_x86_feature_detected!("fma");
        info.avx512 = std::is_x86_feature_detected!("avx512f");
        info.vnni =
            std::is_x86_feature_detected!("avx512vnni") || std::is_x86_feature_detected!("avxvnni");
    }
    #[cfg(target_arch = "aarch64")]
    {
        info.neon = std::arch::is_aarch64_feature_detected!("neon");
    }
    #[cfg(windows)]
    platform_windows(&mut info);
    #[cfg(target_os = "macos")]
    platform_macos(&mut info);
    info
}

#[cfg(windows)]
fn platform_windows(info: &mut SysInfo) {
    info.os = "Windows 10/11".into();
    info.kernel = std::env::var("OS").unwrap_or_else(|_| "Windows_NT".into());
    if info.cpu_model == "unknown CPU" || info.cpu_model.is_empty() {
        info.cpu_model =
            std::env::var("PROCESSOR_IDENTIFIER").unwrap_or_else(|_| "unknown CPU".into());
    }
    // RAM via GlobalMemoryStatusEx (kernel32, no crates).
    #[repr(C)]
    struct MemoryStatusEx {
        length: u32,
        memory_load: u32,
        total_phys: u64,
        avail_phys: u64,
        total_page: u64,
        avail_page: u64,
        total_virt: u64,
        avail_virt: u64,
        avail_ext_virt: u64,
    }
    extern "system" {
        fn GlobalMemoryStatusEx(s: *mut MemoryStatusEx) -> i32;
        fn GetDiskFreeSpaceExW(
            dir: *const u16,
            free_caller: *mut u64,
            total: *mut u64,
            free_total: *mut u64,
        ) -> i32;
    }
    let mut ms = MemoryStatusEx {
        length: std::mem::size_of::<MemoryStatusEx>() as u32,
        memory_load: 0,
        total_phys: 0,
        avail_phys: 0,
        total_page: 0,
        avail_page: 0,
        total_virt: 0,
        avail_virt: 0,
        avail_ext_virt: 0,
    };
    // SAFETY: ms is a correctly laid-out repr(C) MemoryStatusEx with
    // length set; wide is NUL-terminated UTF-16 kept alive for the call;
    // null out-params are documented as allowed. No handles are returned.
    unsafe {
        if GlobalMemoryStatusEx(&mut ms) != 0 {
            info.ram_total_mb = ms.total_phys as f64 / 1048576.0;
            info.ram_avail_mb = ms.avail_phys as f64 / 1048576.0;
        }
        let home = std::env::var("LOCALAPPDATA")
            .or_else(|_| std::env::var("USERPROFILE"))
            .unwrap_or_else(|_| "C:\\".into());
        let wide: Vec<u16> = home.encode_utf16().chain([0]).collect();
        let mut free = 0u64;
        if GetDiskFreeSpaceExW(
            wide.as_ptr(),
            &mut free,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
        ) != 0
        {
            info.disk_free_mb = free as f64 / 1048576.0;
        }
    }
    if info.disk_kind == "unknown" {
        info.disk_kind = "Windows drive".into();
    }
}

#[cfg(target_os = "macos")]
fn platform_macos(info: &mut SysInfo) {
    fn sysctl(key: &str) -> String {
        std::process::Command::new("sysctl")
            .args(["-n", key])
            .output()
            .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
            .unwrap_or_default()
    }
    info.os = format!("macOS {}", sysctl("kern.osproductversion"));
    info.kernel = sysctl("kern.osrelease");
    let cpu = sysctl("machdep.cpu.brand_string");
    if !cpu.is_empty() {
        info.cpu_model = cpu;
    }
    if let Ok(bytes) = sysctl("hw.memsize").parse::<f64>() {
        info.ram_total_mb = bytes / 1048576.0;
        info.ram_avail_mb = 0.0; // unknown on macOS (shown as "unknown", never fabricated)
    }
    if let Ok(n) = sysctl("hw.physicalcpu").parse::<usize>() {
        if n > 0 {
            info.physical_cores = n.min(info.logical_cores);
        }
    }
    // disk free via df on HOME (same helper shape as Linux)
    let home = std::env::var("HOME").unwrap_or_else(|_| "/".into());
    if let Ok(out) = std::process::Command::new("df")
        .args(["-kP", "--", &home])
        .output()
    {
        let text = String::from_utf8_lossy(&out.stdout);
        if let Some(line) = text.lines().nth(1) {
            let cols: Vec<&str> = line.split_whitespace().collect();
            if cols.len() >= 4 {
                info.disk_free_mb = cols[3].parse::<f64>().unwrap_or(0.0) / 1024.0;
            }
        }
    }
    info.disk_kind = "SSD / flash (fast)".into();
}

fn read_os_release() -> String {
    if let Ok(text) = std::fs::read_to_string("/etc/os-release") {
        for line in text.lines() {
            if let Some(v) = line.strip_prefix("PRETTY_NAME=") {
                return v.trim().trim_matches('"').to_string();
            }
        }
    }
    format!("{} {}", std::env::consts::OS, std::env::consts::ARCH)
}

fn read_meminfo() -> (f64, f64) {
    let text = std::fs::read_to_string("/proc/meminfo").unwrap_or_default();
    let (mut total, mut avail) = (0f64, 0f64);
    for line in text.lines() {
        if let Some(v) = line.strip_prefix("MemTotal:") {
            total = v
                .trim()
                .trim_end_matches("kB")
                .trim()
                .parse()
                .unwrap_or(0.0)
                / 1024.0;
        }
        if let Some(v) = line.strip_prefix("MemAvailable:") {
            avail = v
                .trim()
                .trim_end_matches("kB")
                .trim()
                .parse()
                .unwrap_or(0.0)
                / 1024.0;
        }
        if avail == 0.0 {
            if let Some(v) = line.strip_prefix("MemFree:") {
                avail = v
                    .trim()
                    .trim_end_matches("kB")
                    .trim()
                    .parse()
                    .unwrap_or(0.0)
                    / 1024.0;
            }
        }
    }
    (total, avail)
}

fn disk_info() -> (f64, String) {
    // Free space via df (std has no statvfs); kind via /sys rotational flag.
    let home = std::env::var("HOME").unwrap_or_else(|_| "/".into());
    let mut free_mb = 0f64;
    if let Ok(out) = std::process::Command::new("df")
        .args(["-kP", "--", &home])
        .output()
    {
        let text = String::from_utf8_lossy(&out.stdout);
        if let Some(line) = text.lines().nth(1) {
            let cols: Vec<&str> = line.split_whitespace().collect();
            if cols.len() >= 4 {
                free_mb = cols[3].parse::<f64>().unwrap_or(0.0) / 1024.0;
            }
        }
    }
    let mut kind = "unknown".to_string();
    if let Ok(mounts) = std::fs::read_to_string("/proc/mounts") {
        for line in mounts.lines() {
            let cols: Vec<&str> = line.split_whitespace().collect();
            if cols.len() >= 2 && cols[1] == "/" {
                let dev = cols[0].trim_start_matches("/dev/");
                // nvme0n1p2 -> nvme0n1 ; sda1 -> sda ; mmcblk0p2 -> mmcblk0
                let base: String = if dev.starts_with("nvme") || dev.starts_with("mmcblk") {
                    dev.split('p').next().unwrap_or(dev).to_string()
                } else {
                    dev.trim_end_matches(|c: char| c.is_ascii_digit())
                        .to_string()
                };
                if dev.starts_with("nvme") {
                    kind = "NVMe SSD (very fast)".into();
                } else if let Ok(rot) =
                    std::fs::read_to_string(format!("/sys/block/{base}/queue/rotational"))
                {
                    kind = if rot.trim() == "1" {
                        "hard disk HDD (slow)".into()
                    } else {
                        "SSD / flash (fast)".into()
                    };
                }
                break;
            }
        }
    }
    (free_mb, kind)
}

impl SysInfo {
    pub fn recommended_threads(&self) -> usize {
        if self.logical_cores >= 2 {
            2
        } else {
            1
        }
    }
    pub fn tier(&self) -> (&'static str, &'static str) {
        if self.ram_total_mb >= 7000.0 && (self.avx2_fma || self.neon) {
            (
                "Quality",
                "your PC can run every model in the catalog comfortably",
            )
        } else if self.ram_total_mb >= 3500.0 {
            ("Balanced", "360M–0.5B models are your sweet spot")
        } else if self.ram_total_mb >= 1500.0 {
            ("Fast", "small models (135M–360M) will feel best")
        } else {
            ("Fast (tiny)", "only the smallest model, short answers")
        }
    }
    pub fn isa_summary(&self) -> String {
        let mut parts = Vec::new();
        if self.avx512 {
            parts.push("AVX-512");
        }
        if self.avx2_fma {
            parts.push("AVX2+FMA");
        }
        if self.vnni {
            parts.push("VNNI");
        }
        if self.neon {
            parts.push("NEON");
        }
        if parts.is_empty() {
            "none (scalar fallback, slower)".into()
        } else {
            parts.join(" + ")
        }
    }
}

/// Measure raw memory-read bandwidth (GB/s) with `threads` threads.
/// Short: reads ~768 MB total, well under 2 s even on old PCs.
pub fn measure_bandwidth_gbs(threads: usize) -> f64 {
    // One 64 MB buffer, best of 2 runs over it: kind to 1-2 GB RAM
    // machines (the old 3x128 MB version touched ~2.3 GB).
    let threads = threads.clamp(1, 8);
    let size = 64 * 1024 * 1024usize; // bigger than CPU cache
    let data = std::sync::Arc::new(vec![1u8; size]);
    (0..2)
        .map(|_| measure_bandwidth_once(&data, threads))
        .fold(0.0, f64::max)
}

fn measure_bandwidth_once(data: &std::sync::Arc<Vec<u8>>, threads: usize) -> f64 {
    let size = data.len();
    let passes = 4usize;
    let started = Instant::now();
    let mut handles = Vec::new();
    for t in 0..threads {
        let data = std::sync::Arc::clone(data);
        handles.push(std::thread::spawn(move || {
            let chunk = size / threads;
            let start = t * chunk;
            let end = if t + 1 == threads {
                size
            } else {
                start + chunk
            };
            let mut sum: u64 = 0;
            for _ in 0..passes {
                // Sum 8 bytes at a time; compiler turns this into wide loads.
                let mut i = start;
                while i + 8 <= end {
                    sum = sum.wrapping_add(u64::from_ne_bytes(data[i..i + 8].try_into().unwrap()));
                    i += 8;
                }
            }
            std::hint::black_box(sum);
        }));
    }
    for h in handles {
        let _ = h.join();
    }
    let secs = started.elapsed().as_secs_f64();
    if secs <= 0.0 {
        return 0.0;
    }
    (size as f64 * passes as f64) / secs / 1e9
}

/// Predicted decode tok/s range for a model on this machine.
/// `active_bytes` ≈ model file size (weights read once per token),
/// `quant` = "Q4_0" | "Q8_0". Calibration factors measured on real runs
/// (v0.2.0 numbers, AMD EPYC VM, 2 threads): Q4 kernel effective
/// bandwidth ≈ 0.20× raw, Q8 ≈ 0.38× raw; scalar fallback ≈ half.
/// (Recalibrated 2027-01-01: predicted vs measured on SmolLM2-135M/360M.)
pub fn predict_tok_s(
    raw_bw_gbs: f64,
    active_bytes: u64,
    quant: &str,
    fast_isa: bool,
) -> (f64, f64) {
    if raw_bw_gbs <= 0.0 || active_bytes == 0 {
        return (0.0, 0.0);
    }
    let factor = match (quant, fast_isa) {
        ("Q8_0", true) => 0.38,
        ("Q8_0", false) => 0.19,
        (_, true) => 0.20,
        (_, false) => 0.10,
    };
    let eff_bw = raw_bw_gbs * factor * 1e9; // bytes/s
    let overhead_s = 0.0015; // per-token fixed cost (sampling, norms, KV)
    let mid = 1.0 / (active_bytes as f64 / eff_bw + overhead_s);
    (mid * 0.72, mid * 1.28) // honest ±~28% range
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn prediction_scales_with_size_and_bandwidth() {
        let (lo1, hi1) = predict_tok_s(16.0, 92_000_000, "Q4_0", true);
        let (lo2, _) = predict_tok_s(16.0, 938_000_000, "Q4_0", true);
        assert!(lo1 > 20.0 && hi1 > lo1, "135M Q4 range {lo1}-{hi1}");
        assert!(lo2 < lo1 / 5.0, "1.5B must be much slower: {lo2} vs {lo1}");
        let (lo3, _) = predict_tok_s(8.0, 92_000_000, "Q4_0", true);
        assert!(lo3 < lo1, "half bandwidth = slower");
        let (lo4, _) = predict_tok_s(16.0, 92_000_000, "Q4_0", false);
        assert!(lo4 < lo1, "no AVX2 = slower");
        assert_eq!(predict_tok_s(0.0, 92_000_000, "Q4_0", true), (0.0, 0.0));
    }
    #[test]
    fn collect_does_not_crash() {
        let s = collect();
        assert!(s.logical_cores >= 1);
        assert!(s.recommended_threads() >= 1);
    }
    #[test]
    fn bandwidth_positive() {
        let bw = measure_bandwidth_gbs(1);
        assert!(bw > 0.1 && bw < 500.0, "bw {bw}");
    }
}
