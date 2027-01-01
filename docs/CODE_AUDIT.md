# Code audit — v0.4.0 → v0.4.1 (2027-01-01)

Owner asked: check every code line against best practice; best of the
best even for the first version. Four reviewers read every line by area,
then fixes were integrated and the full suite re-run before pushing.

## Scope reviewed (every line)

| Area | Lines | Findings |
|---|---|---|
| C++ core (`src/`, `include/`, CMake) | 2,705 hand-written (+ generated demo data structure-checked) | 1 critical, 9 high, 19 medium, 11 low |
| Rust shell (`shell/src/`, Cargo.toml) | 3,048 | 7 high, 24 medium, 10 low |
| Installers/scripts/packaging/CI/completions/man | 2,442 | 5 high, 20 medium, 18 low |
| Tests/examples/docs | 2,533 | 7 high, 21 medium, 9 low |
| **Total** | **~10,700 hand-written lines, 75 files** | **161 findings** |

Tools: g++ `-Wall -Wextra -Wpedantic`, ASan+UBSan, MinGW cross-build,
`cargo clippy --all-targets -- -D warnings` (Linux + Windows target),
`cargo fmt --check`, shellcheck, `sh -n`/`bash -n`, YAML parse,
`rpmspec`, groff, desktop-file-validate, binary inspection
(`file`/`ldd`/`objdump`).

## Critical/high findings and fixes

| Where | Issue | Fix |
|---|---|---|
| `src/model.cpp` | Crafted GGUF: norm/bias tensors dequantized without size check → heap OOB read | Exact size checks for all norms/biases at load; regression tests with crafted files |
| `src/model.cpp` | Attacker-controlled dims: signed-overflow UB, KV-cache size wrap → undersized cache + memcpy overflow, OOM on low-end PCs | Dimension caps, checked multiplication, 16 GiB KV budget, `bad_alloc` → clean error |
| `src/gguf.cpp` | `as_i64` double→int UB on NaN/inf/huge metadata; memory-amplification DoS (reserve from header, metadata arrays) | Finiteness/range checks; counts bounded by file size; metadata budgets |
| `src/main.cpp` (worker) | Unbounded `getline`; `max_tokens`/`seed` cast before clamp (UB) | Bounded raw-read line reader with resync; validate as double first |
| `src/tokenizer.cpp`, `src/json.cpp` | Quadratic BPE + O(n²) JSON dedupe → hang on max-size request | PQ+linked-list BPE (identical merges), O(n) JSON dedupe |
| `src/kernels.cpp` | NaN/Inf activations → `lround(NaN)` UB in default AVX2 path | Non-finite → 0, clamp before `lround` |
| `src/gguf.cpp` | `__uint128_t` GNU extension broke MSVC build | Portable checked arithmetic; `CMAKE_CXX_EXTENSIONS OFF` |
| `shell/src/server.rs` | Unbounded header/worker lines (OOM), unbounded threads/queue, slowloris | Bounded readers, 32-connection cap, 16-queue cap (503), 30 s total deadline |
| `shell/src/server.rs` | CORS `*` + no Host/Content-Type check: any website could use + read the localhost API; DNS rebinding | Localhost-only CORS reflection, Host validation, JSON content-type required, loud non-loopback warning |
| `shell/src/server.rs`, `client.rs` | Worker protocol desync (parse error kept worker; next request read previous answer); hung worker trapped shutdown | Kill+respawn on any protocol error; disconnect cancels generation; second Ctrl+C force-exits |
| `shell/src/catalog.rs` | `.part` resume wedged forever (complete/oversized/corrupt) | Pre-checks: verify+rename complete, delete oversized/corrupt, curl-33 restart; lockfile; symlink refusal; fsync; https-only |
| `shell/src/main.rs` | Terminal escape injection via model output/filenames/logs; non-UTF8 argv panic | `ui::sanitize` everywhere untrusted; `args_os` lossy |
| `installers/install.ps1` | Windows uninstall deleted downloaded models, printed wrong path | Removes only program files; correct `%LOCALAPPDATA%` path |
| `.github/workflows/release.yml` | CI artifacts didn't match installer download names; no .rpm | One artifact scheme: installer = package.sh = release CI; draft asserts exact asset set |
| CI/`package.sh` | Binaries needed GLIBC_2.39 (won't start on Ubuntu 22.04); .deb had no `Depends:` | CI builds on ubuntu-22.04 + asserts glibc ≤2.35; deb Depends from actual floor; installer refuses old glibc/musl |
| Windows CI | MSVC `/MD` + dynamic Rust CRT → needs VC++ redistributable | Static CRT (`/MT` + `crt-static`) |
| `scripts/run_constrained.sh` | Pipe to `tail` masked test failure (exit 0) | Capture + status check |
| Docs | False claims: "5 models" (4), version/OS contradictions, broken example paths, "signed binaries" | Corrected; one canonical OS matrix; honest OpenAI-subset wording |
| Tests | Truncation test could not fail; server test could hang; `--real` could delete user's model | Must-throw truncation, deadlines everywhere, isolated temp home + copy-in |

All medium findings were fixed too (thread-pool serialization,
misaligned loads, duplicate/overlap GGUF validation, `CreateFileW`,
secure `--demo` temp, request-smuggling hygiene, XSS on `GET /`,
temperature/seed validation, config robustness + `default_model`
honoured, bandwidth-test memory, chat history bounds, find_core
CWD-planting, checksum-required catalog, package.sh stale-artifact
certification, installer https/PATH/uninstall correctness, CI
least-privilege + SHA-pinned actions, completions/man drift, …).
Low findings fixed except the deferred list below. Clippy is clean
with `-D warnings`; rustfmt applied; C++ zero warnings.

## Deferred honestly (not hidden)

- Batched prefill / SIMD attention / f16 KV (numeric-drift risk; Phase 1).
- Exact Qwen regex pre-tokenizer; MSVC SIMD/NEON kernels; worker
  cancellation protocol (disconnect kills worker today).
- Generation watchdog timeout (could kill legit slow generations).
- SHA256SUMS signing (needs owner-held key), code-signing certs,
  security-contact address, licence entity/EULA, domain/hosting.
- Real Windows/Fedora/macOS machine tests (Wine + CI only so far).
- Pedantic clippy cosmetics; JSON f64 integer precision >2^53.

## Result

Version bumped **0.4.0 → 0.4.1** (security fixes). Full suite,
packaging, installer E2E and Wine smoke re-run at integration; see
CHANGELOG [0.4.1]. Push to the private repo happened only after
everything above was green.
