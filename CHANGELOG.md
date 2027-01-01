# Changelog

All notable changes to Diammany are recorded here, in simple English.

The format follows [Keep a Changelog](https://keepachangelog.com/),
and versions follow [Semantic Versioning](https://semver.org/).
"Unreleased" means work in progress: it is not a download yet, and
nothing listed there should be read as shipped until it moves under a
version number with a date.

## [Unreleased]

Nothing yet. Work in progress lands here first; it is not a download
until it moves under a version number with a date.

## [0.4.1] — 2027-01-01

Theme: audit fixes. A full read-through of the code, tests, examples,
and docs; every finding fixed or honestly recorded as deferred.

### Fixed

- Documentation accuracy: one current version (0.4.1) and one honest
  OS matrix everywhere (`README.md` is the source of truth); model
  catalog corrected to 4 models; API described as the OpenAI-style
  subset it is, with unsupported fields listed; no signed-binary
  claim (signing is planned, SHA-256 is today's mechanism);
  `config`/`completions` commands and per-OS model/settings paths
  documented; repository status brought up to date (private repo
  `Amin332123/diammany` on GitHub).
- Examples that work as written: `diammany serve smollm2-135m
  --port 8080` (the model name, not a file path that does not exist),
  timeouts, server errors shown as server errors, and curl examples
  that fail loudly instead of pretending success.
- Tests that can actually fail: GGUF truncation tests now require a
  clean error; server tests have real deadlines (a hung server fails
  instead of hanging CI) and cover query strings, `405`/`411`/`431`,
  chunked bodies, partial headers, stream disconnect, and seeded
  temperature reproducibility; CLI tests always run in an isolated
  temp home (even `--real` copies the model in and deletes only the
  copy), read the expected version from `VERSION`, and cover
  `config`, `completions`, did-you-mean, and `rm` path safety;
  C++ tests add Q4_1/Q5_0/Q5_1/Q8_1 and BF16 dequant references,
  exact RoPE/softmax values, K-quant clean-refusal, corrupt-metadata
  cases, chat-template and seeded-sampling checks.

## [0.4.0] — 2027-01-01

Theme: the same tool on more computers, with professional release
engineering. Ubuntu/Debian remains the ready platform; other systems
are published only after real testing on those systems.

### Added

- Windows 10/11 (x86_64) port: file-mapping twin of mmap
  (CreateFileMapping/MapViewOfFile), Windows computer check
  (memory/disk), Ctrl+C handling, ANSI console, models in
  `%LOCALAPPDATA%\Diammany\models`, static `.exe` (system DLLs
  only). Tested under Wine (version/doctor/models/run/config) and
  built in CI. **Not published yet**: a test on a real Windows
  machine is still required.
- macOS platform code (sysctl computer check, Application Support
  folders) and a CI build job. Not yet tested on a real Mac, not a
  published release; no local cross-build is faked.
- Linux distro packaging beyond Ubuntu: Fedora/RHEL-family `.rpm`
  (spec + `scripts/build-rpm.sh`, built during packaging), Arch
  `PKGBUILD`, and an AppImage build script (needs `appimagetool`).
  None of these is tested on its target distribution yet, so none
  is a supported download yet.
- Interface polish: loading spinner, guided first run, settings
  file with `diammany config` / `config init`, tab completions
  (`diammany completions bash|zsh|fish|powershell` plus packaged
  completion files), man page (`man diammany`), did-you-mean errors
  for mistyped commands, plain output when not a terminal
  (`NO_COLOR` / `TERM=dumb` respected).
- Continuous integration (`.github/workflows/ci.yml`): every change
  is built and tested on Ubuntu, Windows, and macOS — C++ core build
  and unit tests, `cargo test`, Rust shell build, and a
  `diammany doctor` / `diammany version` smoke test.
- Release automation (`.github/workflows/release.yml`): tagging
  `vX.Y.Z` builds the Ubuntu tarball and `.deb`, the Windows `.zip`,
  and the macOS tarball in CI, generates `SHA256SUMS`, and prepares
  a **draft** GitHub release for the owner to review and publish.
- Repository professionalism: rewritten `README.md` with an honest
  OS matrix, `CONTRIBUTING.md`, `SECURITY.md`, proprietary `LICENSE`
  placeholder, `.editorconfig`, improved `.gitignore`, issue and
  pull request templates, `docs/REPO.md`,
  `docs/REPRODUCIBLE_BUILDS.md`, `docs/WEBSITE_COPY.md`, and the
  first local commit. The private GitHub repo
  `Amin332123/diammany` was created (owner-authorized); pushing the
  audited tree follows the audit fixes.
- `VERSION` file as the single version source, `SHA256SUMS` for all
  packages, no telemetry, localhost-by-default server, no-sudo
  default install.

### Changed

- Documentation states the install-host status plainly:
  `get.diammany.com` is being set up, and until it is live the
  release package is the way to install.

### Known limits (honest)

- Only Ubuntu/Debian x86_64 is a ready, supported download.
  Windows/macOS/Fedora/Arch/AppImage are built or packaged but not
  yet tested on the real systems, and are not published as
  supported.
- Binaries are not code-signed or notarized yet.
- K-quant models are still refused cleanly (Phase 1 kernels).

## [0.3.0] — 2027-01-01

Theme: a professional tool, not a repo. Ubuntu release.

### Added

- Professional Rust CLI (`diammany`, with `engine` as an alias):
  `doctor`, `models`, `pull`, `list`, `chat`, `run`, `serve`,
  `bench`, `rm`, and `version`, with designed tables, TTY colours
  (`NO_COLOR` respected), help for every command, and a friendly
  first run.
- `diammany doctor`: checks OS, CPU, cores, instruction set, RAM, and
  disk, and recommends a model tier for this computer.
- Honest speed prediction: `diammany models` shows each catalog
  model's download size, RAM need, fit verdict, and an approx. tok/s
  range for **your** machine, from a quick memory test.
  `diammany bench` compares the prediction with the real measured
  speed. Predictions were validated to promise less than reality.
- Curated, licence-checked model catalog (Apache-2.0 models only,
  each verified to load and generate before listing), with
  `diammany pull` downloads: progress bar, resume after interruption,
  and SHA-256 verification.
- Interactive terminal chat with history, streaming answers, and
  speed/RAM shown after each answer; one-shot `diammany run`.
- One-command installers: `curl -fsSL https://get.diammany.com/install.sh | sh`
  for Linux (tested end-to-end locally) and
  `irm https://get.diammany.com/install.ps1 | iex` for Windows
  (script ready; it honestly refuses until a tested Windows build is
  published).
- The name **Diammany** — "AI for any computer" — with packages named
  `diammany-0.3.0-ubuntu-x86_64.tar.gz` and `diammany_0.3.0_amd64.deb`.
  User packages contain binaries, examples, and simple docs only:
  no source code.
- One private monorepo for the whole product (C++ core, Rust shell,
  installers, scripts, tests, examples, docs).

### Known limits (honest)

- Ubuntu/Debian x86_64 only. Windows, macOS, Fedora `.rpm`, and ARM
  are later work, not hidden downloads.
- K-quant models (for example Q4_K_M) are refused cleanly; those
  kernels are Phase 1 work. Every model in `diammany models` runs.
- The API server queues requests one at a time on weak CPUs.
  Continuous batching and paged KV cache are later phases.

## [0.2.0] — 2027-01-01

Theme: run a server, get a link (the vLLM-style advantage).

### Added

- Rust app/server shell (std-only, zero dependencies) driving the
  C++ core as a worker process with the model loaded once.
- `diammany serve -m model.gguf --port 8080` prints your link,
  `http://127.0.0.1:8080`, and serves an OpenAI-style API (subset):
  `POST /v1/chat/completions` (streaming), `POST /v1/completions`,
  `GET /v1/models`, and `GET /health`.
- Safety defaults for old computers: localhost binding, request
  queueing, body/context/max-token caps, graceful Ctrl+C.
- Python and curl client examples, so apps consume the link with
  simple API requests and no model handling of their own.
- `FEATURE_MATRIX.md`: the advantages taken from other engines, what
  is done, what is planned, and which disadvantages we refuse to copy.
- Ubuntu tarball and `.deb` packages, clean-extract tested.

### Known limits (honest)

- One generation at a time (queueing); no continuous batching or
  paged KV cache yet.
- Ubuntu only.

## [0.1.0] — 2027-01-01

Theme: proof of core. Our own engine, from scratch.

### Added

- C++20 generation core (`engine-core`): own GGUF parser (robust
  against corrupt files), quantized kernels (Q4_0/Q5/Q8_0/F16/BF16)
  with AVX2/FMA fast paths and a scalar fallback for old CPUs,
  tokenizer, llama/qwen2-class transformer, and KV cache.
- Verified against real models (SmolLM2-135M, Qwen2.5-0.5B) and a
  Python reference implementation; deterministic output, identical
  at 1 and 2 threads; tested under a 2-core, capped-memory setup.
- Tiny built-in demo model, so the offline demo works with no
  internet and no download.
- First Ubuntu tarball and `.deb` packages with simple-English
  install docs.

### Known limits (honest)

- No Rust shell yet at this point (no toolchain on the build machine;
  recorded honestly instead of faked — it arrived in 0.2.0).
- No Windows build; no K-quant kernels; one model architecture
  family (llama/qwen2 class) by design.
