# Diammany — AI for any computer

**Private, offline AI for old and low-cost computers. No GPU needed.**

Diammany is our own LLM inference engine, built from scratch for the
computers other tools call "below minimum spec": think 8 GB of RAM and
1–2 CPU cores. It is a professional terminal tool, not a code repo.
You install it with one command, and you never need to see source code.

- **Current release:** 0.4.1. Ready now on Ubuntu/Debian (x86_64);
  other systems are in progress — see the honest OS matrix below.
- **Design target:** 8 GB RAM, 1–2 CPU cores, no GPU.
- **Private by design:** no account, no telemetry, no cloud. After a
  model is downloaded, everything runs offline on your computer.

## Install — one command

Linux:

```sh
curl -fsSL https://get.diammany.com/install.sh | sh
```

That is all. The installer checks your computer, downloads the best
package for it, verifies the download (SHA-256), installs without
sudo where possible, and runs `diammany doctor` at the end.

Windows 10/11: the port is done and tested under Wine, and CI builds
the Windows package — but it is **not published yet**, because it has
not been tested on a real Windows machine. When it is, the command
will be `irm https://get.diammany.com/install.ps1 | iex`. Until then
there is no honest Windows download, and we say so plainly.

> Status note: the `get.diammany.com` host is being set up. Until it is
> live, use the release package for your system (see `INSTALL.md`).
> We would rather say that plainly than pretend a link works.

## First steps

```sh
diammany doctor                # check this computer (RAM, CPU, disk)
diammany models                # models + approx. speed ON THIS computer
diammany pull smollm2-135m     # download a small model (one time)
diammany chat smollm2-135m     # talk to it in the terminal
```

Or run the API server and get a link, like vLLM. Python or any app
sends questions to the link; the model stays loaded in the background:

```sh
diammany serve smollm2-135m --port 8080
#   Your link: http://127.0.0.1:8080
```

The link is private to your computer (`127.0.0.1`) by default.

## Commands

| Command | What it does |
|---|---|
| `diammany doctor` | Check this computer and show the recommended model tier |
| `diammany models` | Model catalog: download size, RAM needed, approx. tok/s on your PC, and whether it fits |
| `diammany pull <model>` | Download a model with a progress bar; resumable and SHA-256 verified |
| `diammany list` (alias `ls`) | Models already downloaded on this computer |
| `diammany chat <model>` | Interactive terminal chat with streaming answers (`/help`, `/stats`, `/clear`, `/exit` inside) |
| `diammany run <model> "question"` | Ask one question and print the answer |
| `diammany serve <model> --port 8080` | OpenAI-style API server (subset, see API below); prints your link |
| `diammany bench <model>` | Measure the real speed and compare it with our prediction |
| `diammany rm <model>` (alias `remove`) | Delete a downloaded model (asks first; `--yes` skips) |
| `diammany config` / `diammany config init` | Show your settings file, or create it with simple defaults |
| `diammany completions <bash\|zsh\|fish\|powershell>` | Print tab-completion script for your shell |
| `diammany version` (also `--version`, `-V`) | Show the Diammany version |
| `diammany --help` | Help for everything (`diammany help chat`, etc.) |

`engine` is kept as an alias for `diammany` where the package installs
it. Settings live in a simple config file (see `INSTALL.md`);
command-line flags always win over the file.

**Honest numbers.** `diammany models` predicts speed from a quick memory
test on your own machine and shows a range, labelled *approx.*
`diammany bench` measures the real number. We never claim a speed we
did not measure, and we never market a model size without its speed,
RAM use, and context size.

## Which systems? (honest OS matrix)

The commands, model catalog, chat, and API are the same on every
system. Only the installer and the small "check this computer" code
differ per OS. This table is the one source of truth; `INSTALL.md`
and the website copy repeat it.

| System | Package | Status |
|---|---|---|
| Ubuntu / Debian, x86_64 | `.tar.gz` or `.deb` | **Ready now** (0.4.1) |
| Fedora / RHEL-family, x86_64 | `.rpm` | Package exists (spec + build script); not yet tested on Fedora/RHEL, so not a supported download yet |
| Arch / Manjaro, x86_64 | `PKGBUILD` | Package recipe exists; not yet tested on Arch |
| Other Linux, x86_64 | `.tar.gz` (AppImage script exists) | Tarball should work; not yet tested on each distribution. AppImage needs `appimagetool` and is untested |
| Windows 10 / 11, x86_64 | `.zip` + one-command installer | Port done, tested under Wine, CI builds it; **not published** until tested on a real Windows machine |
| macOS (Apple Silicon / Intel) | `.tar.gz` | Platform code + CI builds exist; not yet tested on a real Mac, not a published release |
| Windows 7/8, 32-bit PCs, ARM | — | Not supported yet. We say so honestly instead of shipping something broken |

Until a system is marked "ready", there is no honest download for it,
and the installers will tell you that instead of installing a broken
build. Binaries are not code-signed or notarized yet; downloads are
verified with SHA-256 checksums (`SHA256SUMS`) instead.

## Privacy

- No account. No telemetry. No analytics. No cloud calls.
- Your conversations never leave your computer.
- The only network use is downloading Diammany itself and the models
  you explicitly ask for with `diammany pull`.
- The API server binds to `127.0.0.1` (this computer only) by default.
  Only expose it to a network if you understand what that means; see
  `SECURITY.md`.

## API

OpenAI-**style** API — a subset, not the full OpenAI API. Simple
chat/completion clients work; advanced OpenAI features do not (yet).

Supported:

- `POST /v1/chat/completions` — `messages`, `max_tokens`
  (also `max_completion_tokens`), `temperature` (0–2), `seed`,
  `stream` (SSE, ends with `data: [DONE]`)
- `POST /v1/completions` — `prompt`, plus the same fields above
- `GET /v1/models`, `GET /health`, `GET /` (small status page)
- Query strings are ignored (`/health?probe=1` works). Wrong method
  on a known route returns `405`; unknown routes return `404`.

Not supported — do not rely on these; they are currently **ignored**,
which can surprise OpenAI clients, so check your client does not need
them:

- `model` in the request (the loaded model is always used)
- `stop`, `tools` / function calling, `response_format` / JSON mode
- `n` (multiple choices), `logprobs`, `presence_penalty`,
  `frequency_penalty`, `logit_bias`
- `POST /v1/embeddings` (returns `404`)

Safety caps: request body at most 256 KB (`413` above that), headers
at most 16 KB (`431`), chunked request bodies are refused (`411`),
and `max_tokens` is capped at 1024 per request. On weak CPUs,
requests queue one at a time. That is deliberate: queueing keeps an
old computer responsive. Continuous batching is a later phase, and
we say so rather than overselling it.

## How it works (for the curious)

Two programs work together; you only touch the first one:

| Program | Language | Job |
|---|---|---|
| `diammany` | Rust (std-only, zero dependencies) | The tool you touch: commands, computer check, model catalog and downloads, API server |
| `engine-core` | C++20 | The generation brain: GGUF parser, quantized SIMD kernels, tokenizer, transformer, KV cache |

The core is our own engine, written from scratch. We study the best
ideas from engines such as llama.cpp, vLLM, SGLang, and Ollama, keep
what helps users, and refuse their disadvantages for old computers
(GPU-first design, Python runtime overhead, unsafe defaults).
`FEATURE_MATRIX.md` records, honestly, what is done, what is planned,
and what we will not copy. `CHANGELOG.md` records each release.

Models are standard GGUF files from a small, licence-checked catalog
(4 models today, all Apache-2.0). Every catalog model is verified to
load and generate before it is listed. K-quant models (for example
Q4_K_M) are refused with a clean error until those kernels land in
Phase 1; every model in `diammany models` runs today. Downloaded
models live in:

| System | Model folder | Settings file |
|---|---|---|
| Linux | `~/.local/share/diammany/models` | `~/.config/diammany/config.toml` |
| Windows | `%LOCALAPPDATA%\Diammany\models` | `%APPDATA%\Diammany\config.toml` |
| macOS | `~/Library/Application Support/Diammany/models` | `~/Library/Application Support/Diammany/config.toml` |

(`$DIAMMANY_HOME` / `$XDG_DATA_HOME` / `$XDG_CONFIG_HOME` can move
these on Linux; `diammany config` prints the exact path it uses.)

## Help and project documents

- `INSTALL.md` — install options, uninstall, and common problems
- `FEATURE_MATRIX.md` — feature status, with no planned thing claimed as done
- `CHANGELOG.md` — what changed in each version
- `SECURITY.md` — how to report a security problem
- `CONTRIBUTING.md` — for invited contributors to the private repo

## Licence

Diammany is proprietary software. Copyright © Diammany. All rights
reserved. See `LICENSE`. Downloaded models keep their own licences,
which are shown in the model catalog.
