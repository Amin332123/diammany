//! Diammany — professional terminal tool (Rust shell).
//!
//! The user touches only this program (`diammany`). The C++ generation
//! brain (`engine-core`) stays in the background. Commands:
//!   diammany doctor   check this computer
//!   diammany models   see models + approx speed on THIS computer
//!   diammany pull     download a model (progress, resume, verified)
//!   diammany chat     talk to a model in the terminal
//!   diammany serve    API server + link (like vLLM)
//!   diammany bench    real measured speed vs prediction
//! Brand name is provisional ("Diammany"); command is `diammany`.

mod catalog;
mod client;
mod config;
mod json;
mod server;
mod sysinfo;
mod ui;

use std::io::{BufRead, IsTerminal, Read as _, Write};
use std::path::PathBuf;
use std::process::Command;

use catalog::ModelEntry;
use json::Json;

// ------------------------------------------------------------ help text
fn main_help() {
    ui::header("Local AI for old computers — fast, private, offline. No GPU needed.");
    println!("  {}", ui::bold("Start here"));
    println!("    diammany doctor              Check this computer (RAM, CPU, disk)");
    println!("    diammany models              Models you can get + approx speed here");
    println!("    diammany pull smollm2-135m   Download a model (one time)");
    println!("    diammany chat smollm2-135m   Talk to it in the terminal");
    println!("    diammany serve smollm2-135m  API server + link for Python/apps");
    println!();
    println!("  {}", ui::bold("All commands"));
    println!("    doctor [--json]            Computer check + recommended tier");
    println!("    models [--json]            Catalog: size, RAM, approx tok/s here");
    println!("    pull <model>               Download with progress + verification");
    println!("    list                       Models already on this computer");
    println!("    chat <model>               Interactive chat (streaming)");
    println!("    run <model> \"question\"     Ask one question, get one answer");
    println!("    serve <model> [--port N]   OpenAI-style API server + link");
    println!("    bench <model>              Measure real speed vs prediction");
    println!("    rm <model> [--yes]         Delete a downloaded model");
    println!("    config [init]              Show settings file (or create it)");
    println!("    completions <shell>        Tab-completion for bash/zsh/fish/powershell");
    println!("    version                    Show version");
    println!();
    println!(
        "  {}",
        ui::dim(&format!(
            "Models are stored in {}",
            catalog::store_dir().display()
        ))
    );
    println!(
        "  {}",
        ui::dim("Everything runs offline after download. Your data stays here.")
    );
    println!();
}

fn command_help(cmd: &str) {
    match cmd {
        "doctor" => println!("diammany doctor [--json]\n  Check this computer: OS, CPU, RAM, disk, fast-math support,\n  and which model tier fits best. Simple words, honest numbers."),
        "models" => println!("diammany models [--json]\n  Show the model catalog with download size, RAM needed, and\n  APPROXIMATE writing speed (tok/s) predicted for THIS computer\n  from a short memory test. Use `diammany bench <model>` for the\n  real measured number."),
        "pull" => println!("diammany pull <model>\n  Download a model with a progress bar. Safe to stop and re-run:\n  it resumes. The file is verified (size + sha256) before use.\n  Example: diammany pull smollm2-135m"),
        "list" => println!("diammany list\n  Show models already downloaded on this computer."),
        "chat" => println!("diammany chat <model> [--threads N] [--ctx N] [-n N]\n  Talk to a model in the terminal. Answers stream word by word.\n  Inside chat: /help  /stats  /clear  /exit"),
        "run" => println!("diammany run <model> \"your question\" [-n N]\n  Ask one question and print the answer. -n = max word-pieces."),
        "serve" => println!("diammany serve <model> [--port 8080] [--host 127.0.0.1]\n  Start the API server. You get a link like http://127.0.0.1:8080\n  Python/curl/any app sends OpenAI-style questions to the link;\n  the model stays loaded in the background. Ctrl+C stops it.\n  Old form still works: diammany serve -m MODEL.gguf --port 8080"),
        "bench" => println!("diammany bench <model> [--threads N]\n  Measure the REAL writing speed on this computer and compare\n  with our prediction. This keeps our numbers honest."),
        "rm" => println!("diammany rm <model> [--yes]\n  Delete a downloaded model file (asks first, unless --yes)."),
        "config" => println!("diammany config [init]\n  Show your settings file and current values.\n  `diammany config init` creates it with simple defaults."),
        "completions" => println!("diammany completions <bash|zsh|fish|powershell>\n  Print tab-completion script for your shell."),
        _ => main_help(),
    }
}

// ---------------------------------------------------------------- doctor
fn doctor(args: &[String]) -> i32 {
    if let Some(bad) = args.iter().find(|a| *a != "--json") {
        ui::error(&format!("unknown doctor option: {bad}"));
        return 2;
    }
    let json_out = args.iter().any(|a| a == "--json");
    let s = sysinfo::collect();
    let (tier, tier_why) = s.tier();
    if json_out {
        let mut o = Json::obj();
        o.set("os", Json::String(s.os.clone()));
        o.set("kernel", Json::String(s.kernel.clone()));
        o.set("arch", Json::String(s.arch.clone()));
        o.set("cpu", Json::String(s.cpu_model.clone()));
        o.set("logical_cores", Json::Number(s.logical_cores as f64));
        o.set("physical_cores", Json::Number(s.physical_cores as f64));
        o.set("avx2_fma", Json::Bool(s.avx2_fma));
        o.set("avx512", Json::Bool(s.avx512));
        o.set("vnni", Json::Bool(s.vnni));
        o.set("neon", Json::Bool(s.neon));
        o.set("ram_total_mb", Json::Number(s.ram_total_mb));
        o.set("ram_available_mb", Json::Number(s.ram_avail_mb));
        o.set("disk_free_mb", Json::Number(s.disk_free_mb));
        o.set("disk_kind", Json::String(s.disk_kind.clone()));
        o.set(
            "recommended_threads",
            Json::Number(s.recommended_threads() as f64),
        );
        o.set("recommended_tier", Json::String(tier.to_string()));
        println!("{}", o.dump());
        return 0;
    }
    ui::header("Computer check — what can this machine run?");
    let rows = vec![
        vec!["System".into(), format!("{} (kernel {})", s.os, s.kernel)],
        vec!["CPU".into(), s.cpu_model.clone()],
        vec![
            "Cores".into(),
            format!(
                "{} physical / {} logical",
                s.physical_cores, s.logical_cores
            ),
        ],
        vec!["Fast math".into(), s.isa_summary()],
        vec![
            "RAM".into(),
            if s.ram_avail_mb > 0.0 {
                format!(
                    "{} total, {} free now",
                    ui::fmt_mb(s.ram_total_mb),
                    ui::fmt_mb(s.ram_avail_mb)
                )
            } else {
                format!("{} total, free amount unknown", ui::fmt_mb(s.ram_total_mb))
            },
        ],
        vec![
            "Disk".into(),
            format!("{} free, {}", ui::fmt_mb(s.disk_free_mb), s.disk_kind),
        ],
        vec![
            "Threads we use".into(),
            format!("{}", s.recommended_threads()),
        ],
    ];
    ui::table(&["", "This computer"], &rows, &[false, false]);
    println!();
    println!(
        "  {} Recommended tier: {} — {}.",
        ui::green("✓"),
        ui::bold(tier),
        tier_why
    );
    if !s.avx2_fma && !s.neon {
        println!(
            "  {} No AVX2 fast math: answers will be slower, small models only.",
            ui::yellow("⚠")
        );
    }
    if s.ram_avail_mb > 0.0 && s.ram_avail_mb < 800.0 {
        println!(
            "  {} Little RAM free right now — close some apps before chatting.",
            ui::yellow("⚠")
        );
    }
    println!(
        "  Next:  {}  then  {}",
        ui::cyan("diammany models"),
        ui::cyan("diammany pull smollm2-135m")
    );
    println!();
    0
}

// ---------------------------------------------------------------- models
struct Prediction {
    lo: f64,
    hi: f64,
    fit: &'static str,
}

fn predict_all(s: &sysinfo::SysInfo) -> (f64, Vec<Prediction>) {
    let bw = sysinfo::measure_bandwidth_gbs(s.recommended_threads());
    let fast = s.avx2_fma || s.neon;
    let preds = catalog::CATALOG
        .iter()
        .map(|m| {
            let (lo, hi) = sysinfo::predict_tok_s(bw, m.size_bytes, m.quant, fast);
            // Fit: RAM needed vs RAM total (leave room for OS + your apps).
            let fit = if m.ram_mb < s.ram_total_mb * 0.45 {
                "✅ fits"
            } else if m.ram_mb < s.ram_total_mb * 0.75 {
                "⚠ tight"
            } else {
                "❌ too big"
            };
            Prediction { lo, hi, fit }
        })
        .collect();
    (bw, preds)
}

fn models_cmd(args: &[String]) -> i32 {
    if let Some(bad) = args.iter().find(|a| *a != "--json") {
        ui::error(&format!("unknown models option: {bad}"));
        return 2;
    }
    let json_out = args.iter().any(|a| a == "--json");
    let s = sysinfo::collect();
    let (bw, preds) = predict_all(&s);
    if json_out {
        let mut arr = Vec::new();
        for (m, p) in catalog::CATALOG.iter().zip(&preds) {
            let mut o = Json::obj();
            o.set("id", Json::String(m.id.into()));
            o.set("name", Json::String(m.name.into()));
            o.set("params", Json::String(m.params.into()));
            o.set("quant", Json::String(m.quant.into()));
            o.set("download_bytes", Json::Number(m.size_bytes as f64));
            o.set("ram_mb", Json::Number(m.ram_mb));
            o.set("context", Json::Number(m.context as f64));
            o.set("licence", Json::String(m.licence.into()));
            o.set("tier", Json::String(m.tier.into()));
            o.set(
                "approx_tok_s_min",
                Json::Number((p.lo * 10.0).round() / 10.0),
            );
            o.set(
                "approx_tok_s_max",
                Json::Number((p.hi * 10.0).round() / 10.0),
            );
            o.set("fit", Json::String(p.fit.into()));
            o.set(
                "installed",
                Json::Bool(catalog::installed_path(m).is_some()),
            );
            o.set("about", Json::String(m.about.into()));
            arr.push(o);
        }
        let mut root = Json::obj();
        root.set(
            "memory_bandwidth_gb_s",
            Json::Number((bw * 10.0).round() / 10.0),
        );
        root.set("threads", Json::Number(s.recommended_threads() as f64));
        root.set("models", Json::Array(arr));
        println!("{}", root.dump());
        return 0;
    }
    ui::header(&format!(
        "Models for this computer — approx speed from a quick memory test ({:.1} GB/s, {} threads)",
        bw,
        s.recommended_threads()
    ));
    let rows: Vec<Vec<String>> = catalog::CATALOG
        .iter()
        .zip(&preds)
        .map(|(m, p)| {
            vec![
                m.id.to_string(),
                m.params.to_string(),
                ui::fmt_bytes(m.size_bytes),
                format!("~{}", ui::fmt_mb(m.ram_mb)),
                format!("~{:.0}–{:.0}", p.lo, p.hi),
                p.fit.to_string(),
                if catalog::installed_path(m).is_some() {
                    "yes ✓".into()
                } else {
                    "—".into()
                },
            ]
        })
        .collect();
    ui::table(
        &[
            "Model (type this)",
            "Size",
            "Download",
            "RAM",
            "Approx tok/s here",
            "Fit",
            "Got it",
        ],
        &rows,
        &[false, false, true, true, true, false, false],
    );
    println!();
    for m in catalog::CATALOG {
        println!(
            "  {} {} {}",
            ui::cyan(m.id),
            ui::dim(&format!("[{} · {}]", m.tier, m.licence)),
            m.about
        );
    }
    println!();
    println!(
        "  {}",
        ui::dim("tok/s = word-pieces written per second (approx, this PC, short chat).")
    );
    println!(
        "  {}",
        ui::dim("Real number: diammany bench <model> after downloading.")
    );
    println!(
        "  Download one:  {}",
        ui::cyan("diammany pull smollm2-135m")
    );
    println!();
    0
}

// ------------------------------------------------------------------ pull
fn pull_cmd(args: &[String]) -> i32 {
    if args.len() > 1 {
        ui::error("pull takes one model name. Example: diammany pull smollm2-135m");
        return 2;
    }
    let Some(name) = args.first() else {
        ui::error("Which model? Example: diammany pull smollm2-135m");
        ui::hint("See choices: diammany models");
        return 2;
    };
    let Some(entry) = catalog::find(name) else {
        ui::error(&format!("I don't know a model called '{name}'."));
        ui::hint("See choices: diammany models");
        return 2;
    };
    ui::header(&format!("Download — {}", entry.name));
    match catalog::pull(entry) {
        Ok(_) => 0,
        Err(e) => {
            ui::error(&e);
            1
        }
    }
}

fn list_cmd() -> i32 {
    ui::header("Models on this computer");
    let installed = catalog::list_installed();
    if installed.is_empty() {
        println!("  No models yet. Get your first one:");
        println!("    {}", ui::cyan("diammany pull smollm2-135m"));
        println!();
        return 0;
    }
    let rows: Vec<Vec<String>> = installed
        .iter()
        .map(|m| {
            vec![
                match m.catalog_id {
                    Some(id) => id.to_string(),
                    None => m.label.clone(),
                },
                ui::fmt_bytes(m.size_bytes),
                m.path.display().to_string(),
            ]
        })
        .collect();
    ui::table(&["Model", "Size", "Where"], &rows, &[false, true, false]);
    println!("  Talk to one:  {}", ui::cyan("diammany chat smollm2-135m"));
    println!();
    0
}

fn rm_cmd(args: &[String]) -> i32 {
    if let Some(bad) = args
        .iter()
        .find(|a| a.starts_with('-') && *a != "--yes" && *a != "-y")
    {
        ui::error(&format!("unknown rm option: {bad}"));
        return 2;
    }
    let yes = args.iter().any(|a| a == "--yes" || a == "-y");
    let Some(name) = args.iter().find(|a| !a.starts_with('-')) else {
        ui::error("Which model? Example: diammany rm smollm2-135m");
        return 2;
    };
    // Only delete .gguf files inside our model folders (safety).
    let path = match catalog::resolve(name) {
        Ok(p) => p,
        Err(e) => {
            ui::error(&e);
            return 1;
        }
    };
    if !catalog::is_gguf_name(&path.file_name().unwrap_or_default().to_string_lossy()) {
        ui::error("Refusing to delete: not a .gguf model file.");
        return 1;
    }
    // Fail closed: if canonicalization fails, do not delete.
    let Ok(canon_path) = std::fs::canonicalize(&path) else {
        ui::error("Refusing to delete: cannot verify the file location.");
        return 1;
    };
    let in_store = catalog::search_dirs().iter().any(|d| {
        std::fs::canonicalize(d)
            .map(|d| canon_path.starts_with(&d))
            .unwrap_or(false)
    });
    if !in_store {
        ui::error(&format!(
            "Refusing to delete {} — it is not in our model folders.",
            path.display()
        ));
        return 1;
    }
    let size = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
    if !yes && std::io::stdin().is_terminal() {
        if !catalog::confirm(&format!(
            "Delete {} ({})?",
            path.display(),
            ui::fmt_bytes(size)
        )) {
            println!("  Kept it. Nothing deleted.");
            return 0;
        }
    } else if !yes {
        ui::error("Not deleting without confirmation. Add --yes if you are sure.");
        return 2;
    }
    match std::fs::remove_file(&path) {
        Ok(_) => {
            println!(
                "  {} Deleted {} (freed {}).",
                ui::green("✓"),
                name,
                ui::fmt_bytes(size)
            );
            0
        }
        Err(e) => {
            ui::error(&format!("cannot delete: {e}"));
            1
        }
    }
}

// ------------------------------------------------------------- chat / run
struct ChatOpts {
    threads: i64,
    ctx: i64,
    max_tokens: i64,
    temperature: f64,
}

fn parse_chat_opts(args: &[String]) -> Result<(Vec<String>, ChatOpts), String> {
    let mut pos = Vec::new();
    let cfg = config::load();
    let mut o = ChatOpts {
        threads: cfg.threads,
        ctx: cfg.ctx,
        max_tokens: cfg.max_tokens,
        temperature: cfg.temperature,
    };
    let mut i = 0;
    while i < args.len() {
        let a = args[i].as_str();
        let mut val = |o: &ChatOpts| -> Result<String, String> {
            let _ = o;
            i += 1;
            args.get(i)
                .cloned()
                .ok_or_else(|| format!("missing value after {a}"))
        };
        // Support --threads=2 style as well as --threads 2.
        let (flag, inline_val) = match a.split_once('=') {
            Some((f, v)) if f.starts_with("--") => (f, Some(v.to_string())),
            _ => (a, None),
        };
        let mut get_val = |o: &ChatOpts| -> Result<String, String> {
            match &inline_val {
                Some(v) => Ok(v.clone()),
                None => val(o),
            }
        };
        match flag {
            "--threads" => {
                o.threads = get_val(&o)?
                    .parse()
                    .map_err(|_| "--threads needs a number")?
            }
            "--ctx" => o.ctx = get_val(&o)?.parse().map_err(|_| "--ctx needs a number")?,
            "-n" | "--max-tokens" => {
                o.max_tokens = get_val(&o)?.parse().map_err(|_| "-n needs a number")?
            }
            "--temp" | "--temperature" => {
                o.temperature = get_val(&o)?.parse().map_err(|_| "--temp needs a number")?
            }
            _ if a.starts_with('-') => return Err(format!("unknown option {a}")),
            _ => pos.push(args[i].clone()),
        }
        i += 1;
    }
    if !(1..=64).contains(&o.threads) {
        return Err("--threads must be 1..64".into());
    }
    if !(128..=32768).contains(&o.ctx) {
        return Err("--ctx must be 128..32768".into());
    }
    if !(1..=4096).contains(&o.max_tokens) {
        return Err("-n must be 1..4096".into());
    }
    if !o.temperature.is_finite() || !(0.0..=2.0).contains(&o.temperature) {
        return Err("--temp must be a number between 0 and 2".into());
    }
    Ok((pos, o))
}

/// Resolve model, offering to download it first when interactive.
fn resolve_or_offer(name: &str) -> Result<PathBuf, String> {
    match catalog::resolve(name) {
        Ok(p) => Ok(p),
        Err(e) => {
            if let Some(entry) = catalog::find(name) {
                if std::io::stdin().is_terminal()
                    && catalog::confirm(&format!(
                        "Model '{}' is not downloaded yet ({}). Download now?",
                        entry.id,
                        ui::fmt_bytes(entry.size_bytes)
                    ))
                {
                    return catalog::pull(entry);
                }
            }
            Err(e)
        }
    }
}

fn stats_line(stats: &client::GenStats, ram_mb: f64) -> String {
    let ram = if ram_mb > 0.0 {
        format!("RAM ~{}", ui::fmt_mb(ram_mb))
    } else {
        "RAM unknown".into()
    };
    format!(
        "[{} written + {} read tokens · ~{:.1} tok/s · first word {:.2}s · {} · {}]",
        stats.completion_tokens,
        stats.prompt_tokens,
        stats.decode_tok_s(),
        stats.first_token_seconds,
        ram,
        ui::sanitize(&stats.finish_reason)
    )
}

fn chat_cmd(args: &[String], one_shot: bool) -> i32 {
    let (pos, opts) = match parse_chat_opts(args) {
        Ok(v) => v,
        Err(e) => {
            ui::error(&e);
            return 2;
        }
    };
    let default_model = config::load().default_model;
    let name_owned: String = match pos.first() {
        Some(n) => n.clone(),
        None if !default_model.is_empty() => default_model.clone(),
        None => {
            ui::error(if one_shot {
                "Use: diammany run <model> \"your question\""
            } else {
                "Use: diammany chat <model>   (see: diammany models)"
            });
            return 2;
        }
    };
    let name = &name_owned;
    let path = match resolve_or_offer(name) {
        Ok(p) => p,
        Err(e) => {
            ui::error(&e);
            return 1;
        }
    };
    ui::header(&format!("Chat — {name}"));
    let spinner = ui::Spinner::start("Loading model into RAM (one time)");
    let mut core = match client::CoreClient::start(&path.to_string_lossy(), opts.ctx, opts.threads)
    {
        Ok(c) => c,
        Err(e) => {
            spinner.stop();
            ui::error(&e);
            return 1;
        }
    };
    spinner.done(&format!(
        "Ready: {} (context {} tokens, {} threads)",
        ui::sanitize(&core.model_name),
        core.ctx,
        opts.threads
    ));

    if one_shot {
        let question = if pos.first().map(|p| p.as_str()) == Some(name.as_str()) && pos.len() > 1 {
            pos[1..].join(" ")
        } else if pos.first().map(|p| p.as_str()) == Some(name.as_str()) {
            String::new()
        } else {
            pos.join(" ")
        };
        if question.trim().is_empty() {
            ui::error("Ask something: diammany run <model> \"your question\"");
            return 2;
        }
        let history = vec![("user".to_string(), question)];
        print!("\n  ");
        let _ = std::io::stdout().flush();
        match core.chat(&history, opts.max_tokens, opts.temperature, |t| {
            print!("{}", ui::sanitize(t));
            let _ = std::io::stdout().flush();
        }) {
            Ok(stats) => {
                println!("\n\n  {}", ui::dim(&stats_line(&stats, core.ram_mb())));
                0
            }
            Err(e) => {
                ui::error(&e);
                1
            }
        }
    } else {
        println!(
            "  {}",
            ui::dim("Type your message. /help for commands, /exit to stop.")
        );
        let stdin = std::io::stdin();
        let mut history: Vec<(String, String)> = Vec::new();
        let mut last_stats: Option<client::GenStats> = None;
        loop {
            print!("\n{} ", ui::cyan("you ›"));
            let _ = std::io::stdout().flush();
            let mut line = String::new();
            // Bounded line (32 KB): a giant paste must not blow up history.
            match stdin.lock().take(32 * 1024).read_line(&mut line) {
                Ok(0) => break, // Ctrl+D
                Ok(_) => {}
                Err(e) => {
                    ui::error(&format!("could not read your message: {e}"));
                    break;
                }
            }
            let text = line.trim().to_string();
            if text.is_empty() {
                continue;
            }
            match text.as_str() {
                "/exit" | "/quit" => break,
                "/help" => {
                    println!("  /help   this help\n  /stats  speed + RAM of last answer\n  /clear  forget this conversation\n  /exit   stop");
                    continue;
                }
                "/clear" => {
                    history.clear();
                    println!("  {}", ui::dim("Conversation forgotten."));
                    continue;
                }
                "/stats" => {
                    match &last_stats {
                        Some(s) => println!("  {}", ui::dim(&stats_line(s, core.ram_mb()))),
                        None => println!("  {}", ui::dim("No answer yet.")),
                    }
                    continue;
                }
                _ => {}
            }
            history.push(("user".to_string(), text));
            print!("{} ", ui::magenta("ai  ›"));
            let _ = std::io::stdout().flush();
            let mut answer = String::new();
            match core.chat(&history, opts.max_tokens, opts.temperature, |t| {
                answer.push_str(t);
                print!("{}", ui::sanitize(t));
                let _ = std::io::stdout().flush();
            }) {
                Ok(stats) => {
                    println!("\n  {}", ui::dim(&stats_line(&stats, core.ram_mb())));
                    history.push(("assistant".to_string(), answer));
                    last_stats = Some(stats);
                    // Keep history bounded (pairs + bytes) for weak PCs.
                    while history.len() > 12
                        || history.iter().map(|(_, c)| c.len()).sum::<usize>() > 16 * 1024
                    {
                        if history.len() <= 2 {
                            break;
                        }
                        history.drain(0..2.min(history.len()));
                    }
                }
                Err(e) => {
                    ui::error(&e);
                    history.pop();
                }
            }
        }
        println!(
            "  {}",
            ui::dim("Bye. Your conversation never left this computer.")
        );
        0
    }
}

// ----------------------------------------------------------------- bench
fn bench_cmd(args: &[String]) -> i32 {
    let (pos, opts) = match parse_chat_opts(args) {
        Ok(v) => v,
        Err(e) => {
            ui::error(&e);
            return 2;
        }
    };
    let Some(name) = pos.first() else {
        ui::error("Use: diammany bench <model>");
        return 2;
    };
    let path = match resolve_or_offer(name) {
        Ok(p) => p,
        Err(e) => {
            ui::error(&e);
            return 1;
        }
    };
    ui::header(&format!("Benchmark — {name} (real speed on this computer)"));
    let s = sysinfo::collect();
    // Prediction for this model (catalog entry if known, else file size).
    let file_size = std::fs::metadata(&path).map(|m| m.len()).unwrap_or(0);
    let entry: Option<&ModelEntry> = catalog::find(name);
    let quant = entry.map(|e| e.quant).unwrap_or("Q4_0");
    let bw = sysinfo::measure_bandwidth_gbs(opts.threads as usize);
    let (lo, hi) = sysinfo::predict_tok_s(
        bw,
        entry.map(|e| e.size_bytes).unwrap_or(file_size),
        quant,
        s.avx2_fma || s.neon,
    );
    println!(
        "  Memory test: {:.1} GB/s ({} threads) → predicted ~{:.0}–{:.0} tok/s",
        bw, opts.threads, lo, hi
    );
    println!("  {}", ui::dim("Loading model and writing 64 tokens..."));
    let mut core = match client::CoreClient::start(&path.to_string_lossy(), opts.ctx, opts.threads)
    {
        Ok(c) => c,
        Err(e) => {
            ui::error(&e);
            return 1;
        }
    };
    let history = vec![(
        "user".to_string(),
        "Write a short paragraph about why local AI on old computers matters.".to_string(),
    )];
    let mut answer = String::new();
    match core.chat(&history, 64, 0.0, |t| answer.push_str(t)) {
        Ok(stats) => {
            let real = stats.decode_tok_s();
            let mid = (lo + hi) / 2.0;
            let err = if mid > 0.0 {
                (real - mid) / mid * 100.0
            } else {
                0.0
            };
            let rows = vec![
                vec!["Predicted".into(), format!("~{lo:.0}–{hi:.0} tok/s")],
                vec!["Real (measured)".into(), format!("{real:.1} tok/s")],
                vec![
                    "Difference".into(),
                    format!("{err:+.0}% vs prediction middle"),
                ],
                vec![
                    "First word".into(),
                    format!(
                        "{:.2} s (reading question {:.2} s)",
                        stats.first_token_seconds, stats.prefill_seconds
                    ),
                ],
                vec![
                    "RAM while running".into(),
                    format!("~{}", ui::fmt_mb(core.ram_mb())),
                ],
                vec!["Threads".into(), format!("{}", opts.threads)],
            ];
            ui::table(&["", "Result"], &rows, &[false, false]);
            println!(
                "  {}",
                ui::dim(&format!(
                    "Answer began: \"{}...\"",
                    ui::sanitize(&answer.chars().take(70).collect::<String>()).replace('\n', " ")
                ))
            );
            println!();
            0
        }
        Err(e) => {
            ui::error(&e);
            1
        }
    }
}

// ----------------------------------------------------------------- serve
fn serve_cmd(args: &[String]) -> i32 {
    // Accept: serve <model-id|file.gguf> [--port N] and legacy serve -m FILE.
    let mut model = String::new();
    let mut demo = false;
    let mut host = "127.0.0.1".to_string();
    let cfg = config::load();
    let mut port: u16 = cfg.port;
    let mut ctx: i64 = cfg.ctx;
    let mut threads: i64 = cfg.threads;
    let mut i = 0;
    while i < args.len() {
        // Support --port=8080 style too.
        let (arg_owned, inline_val) = match args[i].split_once('=') {
            Some((f, v)) if f.starts_with("--") => (f.to_string(), Some(v.to_string())),
            _ => (args[i].clone(), None),
        };
        let arg = arg_owned.as_str();
        let mut next = |name: &str| -> Option<String> {
            if let Some(v) = &inline_val {
                return Some(v.clone());
            }
            i += 1;
            match args.get(i) {
                Some(v) => Some(v.clone()),
                None => {
                    ui::error(&format!("missing value after {name}"));
                    None
                }
            }
        };
        match arg {
            "-m" | "--model" => match next(arg) {
                Some(v) => model = v,
                None => return 2,
            },
            "--demo" => demo = true,
            "--host" => match next(arg) {
                Some(v) => host = v,
                None => return 2,
            },
            "--port" => match next(arg).and_then(|v| v.parse().ok()) {
                Some(v) => port = v,
                None => {
                    ui::error("--port needs a number like 8080");
                    return 2;
                }
            },
            "--ctx" => match next(arg).and_then(|v| v.parse().ok()) {
                Some(v) => ctx = v,
                None => {
                    ui::error("--ctx needs a number like 1024");
                    return 2;
                }
            },
            "--threads" => match next(arg).and_then(|v| v.parse().ok()) {
                Some(v) => threads = v,
                None => {
                    ui::error("--threads needs a number like 2");
                    return 2;
                }
            },
            "-h" | "--help" => {
                command_help("serve");
                return 0;
            }
            other if !other.starts_with('-') && model.is_empty() => model = other.to_string(),
            other => {
                ui::error(&format!("unknown serve option: {other}"));
                command_help("serve");
                return 2;
            }
        }
        i += 1;
    }
    if demo && model.is_empty() {
        let mut candidates = vec![PathBuf::from("./demo.gguf")];
        if let Ok(exe) = std::env::current_exe() {
            if let Some(dir) = exe.parent() {
                candidates.insert(0, dir.join("demo.gguf"));
                candidates.push(dir.join("..").join("demo.gguf"));
                candidates.push(dir.join("../share/diammany/demo.gguf"));
            }
        }
        match candidates.into_iter().find(|c| c.exists()) {
            Some(p) => model = p.to_string_lossy().to_string(),
            None => {
                ui::error("demo.gguf not found next to the program.");
                return 1;
            }
        }
        println!(
            "  {}",
            ui::dim(
                "Demo mode: tiny random-weight model (nonsense answers; proves the server works)."
            )
        );
    }
    if model.is_empty() && !cfg.default_model.is_empty() {
        model = cfg.default_model.clone();
    }
    if model.is_empty() {
        ui::error("Which model? Example: diammany serve smollm2-135m --port 8080");
        ui::hint("Or try: diammany serve --demo --port 8080");
        return 2;
    }
    // Validate flags BEFORE any download side effect.
    if !(128..=32768).contains(&ctx) {
        ui::error("--ctx must be between 128 and 32768");
        return 2;
    }
    if !(1..=64).contains(&threads) {
        ui::error("--threads must be between 1 and 64");
        return 2;
    }
    if host.is_empty() || host.chars().any(|c| c.is_whitespace() || c.is_control()) {
        ui::error("--host must be an IP address or hostname like 127.0.0.1");
        return 2;
    }
    // Catalog id / bare name -> real path (offer download if interactive).
    if !std::path::Path::new(&model).exists() {
        match resolve_or_offer(&model) {
            Ok(p) => model = p.to_string_lossy().to_string(),
            Err(e) => {
                ui::error(&e);
                return 1;
            }
        }
    }
    server::serve(server::ServeArgs {
        model,
        host,
        port,
        ctx,
        threads,
    })
}

// ------------------------------------------------------- config / shells
fn config_cmd(args: &[String]) -> i32 {
    if args.len() > 1 || (args.len() == 1 && args[0] != "init") {
        ui::error("Use: diammany config [init]");
        return 2;
    }
    if args.first().map(|s| s.as_str()) == Some("init") {
        return match config::init() {
            Ok(path) => {
                ui::success(&format!("Settings file: {}", path.display()));
                println!(
                    "  {}",
                    ui::dim("Edit it with any text editor. Flags always win.")
                );
                0
            }
            Err(e) => {
                ui::error(&e);
                1
            }
        };
    }
    let cfg = config::load();
    let path = config::config_path();
    ui::header("Your settings");
    let rows = vec![
        vec![
            "File".into(),
            format!(
                "{}{}",
                path.display(),
                if path.exists() {
                    ""
                } else {
                    "  (not created yet)"
                }
            ),
        ],
        vec!["threads".into(), cfg.threads.to_string()],
        vec!["ctx".into(), cfg.ctx.to_string()],
        vec!["max_tokens".into(), cfg.max_tokens.to_string()],
        vec!["temperature".into(), cfg.temperature.to_string()],
        vec!["port".into(), cfg.port.to_string()],
        vec![
            "default_model".into(),
            if cfg.default_model.is_empty() {
                "(none)".into()
            } else {
                cfg.default_model.clone()
            },
        ],
    ];
    ui::table(&["Setting", "Value"], &rows, &[false, false]);
    if !path.exists() {
        println!("  Create it:  {}", ui::cyan("diammany config init"));
    }
    println!(
        "  {}",
        ui::dim("No account. No telemetry. Nothing leaves this computer.")
    );
    println!();
    0
}

fn completions_cmd(args: &[String]) -> i32 {
    let cmds = "doctor models pull list chat run serve bench rm config completions version help";
    let models: Vec<&str> = catalog::CATALOG.iter().map(|m| m.id).collect();
    let models = models.join(" ");
    match args.first().map(|s| s.as_str()) {
        Some("bash") => println!(
            "_diammany() {{ local cur; cur=\"${{COMP_WORDS[COMP_CWORD]}}\"; \
             if [ $COMP_CWORD -eq 1 ]; then COMPREPLY=( $(compgen -W \"{cmds}\" -- \"$cur\") ); \
             else COMPREPLY=( $(compgen -W \"{models}\" -- \"$cur\") ); fi; }}; \
             complete -F _diammany diammany"),
        Some("zsh") => println!(
            "#compdef diammany\n_arguments '1:command:({cmds})' '2:model:({models})'"),
        Some("fish") => {
            for c in cmds.split_whitespace() {
                println!("complete -c diammany -n '__fish_use_subcommand' -a {c}");
            }
            for m in models.split_whitespace() {
                println!("complete -c diammany -n '__fish_seen_subcommand_from pull chat run serve bench rm' -a {m}");
            }
        }
        Some("powershell") => println!(
            "Register-ArgumentCompleter -CommandName diammany -ScriptBlock {{ \
             param($w,$c,$p) '{cmds} {models}' -split ' ' | \
             Where-Object {{ $_ -like \"$p*\" }} | \
             ForEach-Object {{ [System.Management.Automation.CompletionResult]::new($_,$_, 'ParameterValue',$_) }} }}"),
        _ => {
            ui::error("Which shell? diammany completions <bash|zsh|fish|powershell>");
            return 2;
        }
    }
    0
}

// --------------------------------------------------------------- legacy
fn forward_to_core(args: &[String]) -> i32 {
    let core = match client::find_core() {
        Some(c) => c,
        None => {
            ui::error("cannot find engine-core (the generation brain) next to this program.");
            return 1;
        }
    };
    match Command::new(&core).args(args).status() {
        Ok(status) => status.code().unwrap_or(1),
        Err(e) => {
            ui::error(&format!("cannot run {}: {}", core.display(), e));
            1
        }
    }
}

fn first_run() -> i32 {
    main_help();
    let installed = catalog::list_installed();
    if installed.is_empty() {
        let s = sysinfo::collect();
        let (tier, _) = s.tier();
        println!(
            "  {} This computer: {} RAM, {} cores, tier {}.",
            ui::green("✓"),
            ui::fmt_mb(s.ram_total_mb),
            s.logical_cores,
            tier
        );
        println!("  {} First time here? Three steps:", ui::bold("👋"));
        println!(
            "    1. {}   (check this computer)",
            ui::cyan("diammany doctor")
        );
        println!(
            "    2. {}   (download a small model, ~92 MB)",
            ui::cyan("diammany pull smollm2-135m")
        );
        println!(
            "    3. {}   (talk to it)",
            ui::cyan("diammany chat smollm2-135m")
        );
    } else {
        println!(
            "  {} You have {} model(s) ready. Talk to one:",
            ui::green("✓"),
            installed.len()
        );
        println!(
            "    {}",
            ui::cyan(&format!("diammany chat {}", installed[0].label))
        );
    }
    println!();
    0
}

fn edit_distance(a: &str, b: &str) -> usize {
    let (a, b): (Vec<char>, Vec<char>) = (a.chars().collect(), b.chars().collect());
    let mut prev: Vec<usize> = (0..=b.len()).collect();
    for i in 1..=a.len() {
        let mut cur = vec![i];
        for j in 1..=b.len() {
            cur.push(
                (prev[j] + 1)
                    .min(cur[j - 1] + 1)
                    .min(prev[j - 1] + usize::from(a[i - 1] != b[j - 1])),
            );
        }
        prev = cur;
    }
    prev[b.len()]
}

fn main() {
    // Unix: die quietly on broken pipe (e.g. `diammany doctor | head`)
    // instead of Rust's default panic message.
    #[cfg(unix)]
    // SAFETY: resetting SIGPIPE to default; no handler code runs.
    unsafe {
        extern "C" {
            fn signal(signum: i32, handler: Option<extern "C" fn(i32)>) -> usize;
        }
        let _ = signal(13, None); // SIGPIPE -> SIG_DFL
    }
    // args_os + lossy: non-UTF8 argv (e.g. odd file names) must not panic.
    let args: Vec<String> = std::env::args_os()
        .skip(1)
        .map(|a| a.to_string_lossy().to_string())
        .collect();
    let code = match args.first().map(|s| s.as_str()) {
        None => first_run(),
        Some("-h") | Some("--help") | Some("help") => match args.get(1).map(|s| s.as_str()) {
            Some(
                cmd @ ("doctor" | "models" | "pull" | "list" | "chat" | "run" | "serve" | "bench"
                | "rm" | "config" | "completions"),
            ) => {
                command_help(cmd);
                0
            }
            Some(other) => {
                ui::error(&format!("I don't know the command '{other}'."));
                main_help();
                2
            }
            None => {
                main_help();
                0
            }
        },
        Some("--version") | Some("version") | Some("-V") => {
            println!("{} \u{2014} {} {}", ui::BRAND, ui::TAGLINE, ui::VERSION);
            0
        }
        Some("doctor") | Some("--fingerprint") | Some("fingerprint") => doctor(&args[1..]),
        Some("models") => models_cmd(&args[1..]),
        Some("pull") => pull_cmd(&args[1..]),
        Some("list") | Some("ls") => {
            if args.len() > 1 {
                ui::error("list takes no options. Use: diammany list");
                2
            } else {
                list_cmd()
            }
        }
        Some("rm") | Some("remove") => rm_cmd(&args[1..]),
        Some("chat") => chat_cmd(&args[1..], false),
        Some("run") => chat_cmd(&args[1..], true),
        Some("bench") => bench_cmd(&args[1..]),
        Some("serve") | Some("--serve") => serve_cmd(&args[1..]),
        Some("config") => config_cmd(&args[1..]),
        Some("completions") => completions_cmd(&args[1..]),
        // Legacy generation-core commands still work:
        //   diammany --demo | engine -m MODEL --chat -p "..." | engine --info MODEL
        Some("--demo") | Some("-m") | Some("--model") | Some("--info") => forward_to_core(&args),
        Some(other) => {
            ui::error(&format!("I don't know the command '{other}'."));
            let known = [
                "doctor",
                "models",
                "pull",
                "list",
                "chat",
                "run",
                "serve",
                "bench",
                "rm",
                "config",
                "completions",
                "version",
                "help",
            ];
            let capped: String = other.chars().take(32).collect();
            if let Some((best, _)) = known
                .iter()
                .map(|k| (*k, edit_distance(&capped, k)))
                .min_by_key(|(_, d)| *d)
                .filter(|(_, d)| *d <= 2)
            {
                ui::hint(&format!("Did you mean: diammany {best} ?"));
            }
            ui::hint("See all commands: diammany --help");
            2
        }
    };
    std::process::exit(code);
}
