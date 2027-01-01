# Diammany — one private monorepo

Everything for the product lives in this one repository (`diammany`):
the engine, the app, the installers, the tests, and the docs. One
repo means one version number, one changelog, and no guessing about
which pieces belong together.

Users never see this repo. They get one install command and the
`diammany` tool. The source stays private until the owner decides
otherwise, and the software is proprietary (see `LICENSE`).

## Structure

| Path | What |
|---|---|
| `src/` + `include/` | C++20 generation core (`engine-core`): GGUF parser, quantized kernels, tokenizer, transformer, KV cache |
| `shell/` | Rust app shell (`diammany`, std-only): CLI commands, doctor/models/pull/chat, API server |
| `installers/` | One-command installers: `install.sh` (Linux), `install.ps1` (Windows) |
| `scripts/` | Packaging (tarball/.deb/.rpm/AppImage/Windows zip, SHA256SUMS), benchmarks, constrained-hardware runs |
| `packaging/` | Fedora `.spec`, Arch `PKGBUILD`, desktop file |
| `completions/` + `man/` | Shell completion files and the man page (also printed by `diammany completions`) |
| `tests/` | C++ unit suite, server tests, CLI tests, tiny synthetic fixture (`tests/fixtures/tiny.gguf`) |
| `examples/` | Python + curl clients for the server link (user-facing) |
| `tools/` | Internal Python tools only (fixtures). Never shipped |
| `docs/` | Repo/product notes: this file, `REPRODUCIBLE_BUILDS.md`, `WEBSITE_COPY.md` |
| `.github/workflows/` | `ci.yml` (build + test on Ubuntu/Windows/macOS), `release.yml` (tag → packages → draft release) |
| `.github/ISSUE_TEMPLATE/`, `.github/PULL_REQUEST_TEMPLATE.md` | Bug, feature, and pull request templates |
| `README.md` | Product overview, one-command install, honest OS matrix |
| `INSTALL.md` | Install options, uninstall, common problems |
| `FEATURE_MATRIX.md` | Feature status: done / planned / won't do, with evidence |
| `CHANGELOG.md` | Release history; "Unreleased" is work in progress |
| `TASKS.md` | Task log with acceptance tests and honest statuses |
| `CONTRIBUTING.md` / `SECURITY.md` / `LICENSE` | Contributor rules, security policy, proprietary licence |
| `demo.gguf` | Tiny synthetic demo model (our own generated file), so the offline demo works with no download |

## Rules

- **User packages contain binaries + examples + simple docs only.**
  No source code, ever.
- **Downloaded models never enter git.** `*.gguf` is ignored, with
  exactly two exceptions: `demo.gguf` and `tests/fixtures/tiny.gguf`,
  tiny synthetic files we generated ourselves.
- **Build outputs and release packages never enter git** (`build/`,
  `shell/target/`, tarballs, `.deb`/`.rpm`/`.zip`, `SHA256SUMS`).
  CI builds them; the release host serves them.
- **No secrets in git.** `.env` files, keys, and credentials are
  ignored and must never be force-added.
- **One core for all OS.** Platform-specific code is isolated
  (machine checks, store paths, Ctrl+C handling, file mapping).
  Commands, catalog, and API are identical everywhere; the OS matrix
  in `README.md` states honestly what is ready, in progress, or
  unsupported.
- **Honest status everywhere.** A feature or OS is "done/ready" only
  with a test or a run on the real system as evidence.
- **No push, publish, or hosting change without owner instruction.**

## Repository state (current, 2027-01-01)

- The private GitHub repository **exists**: `Amin332123/diammany`
  (created with owner authorization, visibility Private). Do **not**
  create another repo or add a second remote; that earlier plan is
  done and this section replaces it.
- Local history exists: first local commit was made during the
  v0.4.0 work (branch `main`). The audited v0.4.1 tree is pushed
  after the audit fixes are integrated and tests pass — push is an
  owner-authorized step, not something to do silently.
- Still owner actions before any public release: confirm branch
  protection on `main` (require PRs + green CI), enable private
  vulnerability reporting + secret scanning, publish a security
  contact in `SECURITY.md`, decide domain/hosting for
  `get.diammany.com`, and test Windows/macOS/Fedora/Arch packages
  on the real systems before calling them supported.
- Releases: tag a version (`git tag vX.Y.Z && git push origin
  vX.Y.Z`) and `release.yml` builds packages plus a **draft**
  release. Review it, test on real systems, then publish.
  Publishing a release does not by itself update
  `get.diammany.com`; hosting installers/packages there is a
  separate owner decision (domain, hosting, spend).
- Before any commit, check `git status` / `git add -A` output: no
  downloaded models, no `build/`, no secrets. The only `.gguf`
  files allowed are `demo.gguf` and `tests/fixtures/tiny.gguf`.
- A red Windows/macOS CI job means porting work remains — that is
  CI doing its job, not a reason to claim support.

## Day-to-day workflow

- Branch per change; pull request into `main` using the template.
- CI must be green before merge; update `CHANGELOG.md` under
  "Unreleased" and any docs your change makes untrue.
- See `CONTRIBUTING.md` for the full rules and build/test commands.
