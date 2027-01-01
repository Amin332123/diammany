# Contributing to Diammany

Diammany is a private, proprietary product. This guide is for people
the owner has invited into the private repository. Access to the repo
does not grant any licence to use, copy, or distribute the code; see
`LICENSE`.

## Our rules, in simple English

1. **Our own engine.** We study ideas from other engines (llama.cpp,
   vLLM, SGLang, Ollama, and others) and implement them ourselves.
   Never copy code, comments, or assets from another project. If an
   idea came from somewhere, say so in `FEATURE_MATRIX.md`.
2. **Old computers first.** The design target is 8 GB RAM and 1–2 CPU
   cores, no GPU. A change that only helps a big machine and hurts a
   weak one needs a very good reason.
3. **Honest claims.** Never claim a speed, feature, or supported OS
   without evidence: a test, a measured number with hardware + model
   + settings, or a run on the real operating system. Planned things
   are labelled planned.
4. **Simple English.** User-facing text (commands, errors, docs) must
   be understandable by a non-technical person. No jargon without a
   plain explanation next to it.
5. **No Python in the runtime.** The shipped product is the Rust shell
   plus the C++ core. Python is allowed only for client examples and
   internal tools that are never shipped.
6. **Zero-dependency bias.** The Rust shell is std-only and the C++
   core uses the standard library. Adding a dependency needs owner
   approval, a licence check, and a note in the pull request.
7. **Private by design.** No telemetry, no accounts, no network calls
   except downloads the user explicitly requested. The API server
   binds to `127.0.0.1` by default; do not weaken safe defaults.
8. **Test like a user.** Test the built `diammany` tool and packages
   the way a user runs them, not only internal functions. Where
   practical, also test under constrained CPU/memory (for example,
   2 cores) and record the numbers.

## Repository layout

See `docs/REPO.md` for the full monorepo map. In short: `src/` and
`include/` are the C++20 core, `shell/` is the Rust app, `installers/`
holds the one-command installers, `tests/` holds the test suites, and
`examples/` holds user-facing API clients.

## Building and testing

You need: a C++20 compiler, CMake 3.16+ (the minimum in
`CMakeLists.txt`), Python 3 for the server/CLI test suites, and a
stable Rust toolchain (`cargo`). Ubuntu is the reference development
system.

```sh
# C++ core + unit tests
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure

# Rust shell
cargo test --manifest-path shell/Cargo.toml
cargo build --release --manifest-path shell/Cargo.toml

# Smoke test the real tool (keep diammany and engine-core together)
cp shell/target/release/diammany build/
./build/diammany doctor
./build/diammany version

# Server + CLI suites (the only server/CLI coverage — always run them)
python3 tests/test_server.py ./build/diammany
python3 tests/test_cli.py ./build/diammany
# Optional, with a real catalog model file (copied into a temp store;
# your real model store is never touched):
# python3 tests/test_cli.py ./build/diammany --real smollm2-135m \
#     --real-file /path/to/SmolLM2-135M-Instruct-Q4_0.gguf
```

On Windows, build the C++ core with the default Visual Studio
generator (`cmake -S . -B build`, then
`cmake --build build --config Release`); binaries land in
`build/Release/`. The same commands run in CI on Ubuntu, Windows,
and macOS (`.github/workflows/ci.yml`).

Before opening a pull request, ALL of these must pass: the C++
tests (`ctest`), `cargo test`, the `doctor`/`version` smoke test,
and both Python suites (`tests/test_server.py` and
`tests/test_cli.py`) against the built binaries. The Python suites
are the only server/CLI coverage, so they are part of the gate for
every change, not only server/CLI changes. If you changed the
fixtures or demo model, also run
`python3 tools/make_fixtures.py --check`.

## Making a change

1. Work on a branch; do not commit directly to `main`.
2. Keep each pull request to one clear change. Split big work into
   small, separately testable steps, and finish and test each step
   before starting the next.
3. Write commit messages in simple English, in the imperative:
   `Fix pull resume after a dropped connection`, not `fixes`.
4. Update the docs that your change makes untrue: `README.md`,
   `INSTALL.md`, `FEATURE_MATRIX.md`, and `CHANGELOG.md` (add an
   entry under "Unreleased"). If a feature is not done, do not write
   that it is.
5. Never commit downloaded models (`*.gguf`, except the two tiny
   synthetic fixtures), build outputs, release packages, secrets, or
   `.env` files. `.gitignore` covers these; do not force-add them.
6. New models may only enter the catalog after a licence check and a
   verified load-and-generate run, with size, RAM, and SHA-256
   recorded.
7. Fill in the pull request template honestly, including what you did
   **not** test.

## Reporting bugs and ideas

Use the issue templates in `.github/ISSUE_TEMPLATE/`. For anything
security-related, do **not** open a normal issue; follow
`SECURITY.md` instead.

## Releases

Releases are cut by tagging `vX.Y.Z`, which builds draft release
packages in CI (`.github/workflows/release.yml`). Only the owner
publishes a release, updates the website/installer host, or changes
the licence. See `docs/REPRODUCIBLE_BUILDS.md` for how release
binaries are built and verified.
