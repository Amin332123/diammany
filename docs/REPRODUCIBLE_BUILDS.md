# Reproducible builds

Goal: anyone with access to this private repo can rebuild a Diammany
release from a tagged commit and get the same binaries we shipped —
or, where byte-for-byte identity is not yet achievable, can verify
exactly what was built, from what source, with which tools.

Honest status: this is the target and the current practice, not a
finished guarantee. Where a step is not yet in place, it says so.

## What a release is built from

- A single git tag, `vX.Y.Z`, on `main`. The tag is the source of
  truth; never build a release from a dirty working tree.
- No downloaded models in the build. The only model files involved
  are the tiny synthetic `demo.gguf` and the test fixture, both
  committed in the repo.
- Zero third-party dependencies: the Rust shell is std-only (no
  crates) and the C++ core uses the standard library. There is no
  dependency tree to drift. If a dependency is ever added, it must
  be pinned (exact version + checksum, committed lockfile) and
  licence-checked before merge.

## How release packages are built

Tagging `vX.Y.Z` runs `.github/workflows/release.yml`, which, for
each system (Ubuntu, Windows, macOS):

1. Checks out the tag.
2. Installs the stable Rust toolchain.
3. Builds the C++ core with CMake in Release mode (default generator
   per OS; Visual Studio/MSVC on Windows).
4. Runs the C++ unit tests and `cargo test`. A failing test stops
   the package.
5. Builds the Rust shell in release mode.
6. Stages the user package — `diammany` + `engine-core`, `demo.gguf`,
   examples, and simple docs. No source code.
7. Smoke-tests the staged tool (`diammany version`,
   `diammany doctor`).
8. Produces the package: Ubuntu tarball + `.deb`, Windows `.zip`,
   macOS tarball, named with the version from the tag.

A final job collects every package, generates `SHA256SUMS`, and
creates a **draft** GitHub release. Only the owner publishes it,
after testing on the real systems. The one-command installers
verify downloads against `SHA256SUMS` and refuse on a mismatch, so
the checksums are part of the product's safety, not decoration.
Binaries are **not code-signed or notarized** on any platform yet;
checksums are the trust mechanism today.

## Two packaging paths (known inconsistency)

There are currently two ways packages get built, and they are not
identical. This is recorded honestly until they are unified:

1. **CI (`release.yml`)** — Ubuntu tarball + `.deb`, Windows `.zip`,
   macOS tarball, `SHA256SUMS`, draft release. The CI `.deb`
   installs programs to `/usr/local/bin`.
2. **Local (`scripts/package.sh`)** — Linux + Ubuntu tarballs,
   `.deb` (programs to `/usr/bin`, plus man page and bash
   completion), `.rpm` via `scripts/build-rpm.sh` when `rpmbuild`
   exists, Windows `.zip` via mingw cross-build when the toolchain
   exists, installers copied alongside, `SHA256SUMS`. Arch
   (`packaging/PKGBUILD`) and AppImage
   (`scripts/build-appimage.sh`) are separate local paths, not in
   CI at all.

So the same version number can currently produce a `.deb` with a
different install layout depending on the path. Unifying the two
paths (one layout, ideally CI running the same packaging script)
is planned work; until then, release notes must say which path
built the published packages, and reproducibility claims apply
per-path, not across paths.

## Building the same thing yourself

From a clean checkout of the tag, on Ubuntu:

```sh
git checkout vX.Y.Z
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
cargo test --manifest-path shell/Cargo.toml
cargo build --release --manifest-path shell/Cargo.toml
```

The binaries are `build/engine-core` and
`shell/target/release/diammany`. Keep them in the same folder and
run `./diammany doctor` and `./diammany version` as a smoke test.
On Windows, use the default Visual Studio generator
(`cmake -S . -B build`, then `cmake --build build --config Release`;
binaries in `build/Release/`).

## What can still differ, and the plan for each

| Source of difference | Status / plan |
|---|---|
| Compiler and toolchain versions | CI uses current stable Rust and the runner's default C++ compiler, so versions move over time. Plan: record the exact compiler/Rust/CMake versions in the release notes for each tag; pin toolchain versions in the workflows once the ports settle. |
| Build paths embedded in binaries | Plan: build in a fixed directory and use path-remapping flags (`-ffile-prefix-map`, `--remap-path-prefix`) so binaries do not depend on where they were built. |
| Timestamps in archives | Tar/zip entries currently carry build-time timestamps. Plan: normalise with `SOURCE_DATE_EPOCH` (set from the tag commit time), sorted file order, and fixed owner/mode in packaging. |
| `.deb` metadata | Package name, version, and architecture come from the tag; plan to set the changelog/date fields from `SOURCE_DATE_EPOCH` too. |
| Two packaging paths | CI and local `package.sh` differ (see above), including `.deb` layout (`/usr/local/bin` vs `/usr/bin`). Plan: unify on one script/layout. |
| Code signing | None yet on any platform. Plan: sign/notarize before wide public release; SHA-256 until then. |
| Optimisation for old CPUs | Deliberate: no `-march=native`. The baseline is safe for old x86_64 CPUs, and AVX2/FMA kernels are selected at runtime only when the CPU supports them, so one binary serves every machine and builds do not depend on the build machine's CPU. |

Until the "plan" items land, treat a rebuild as *verifiable* (same
source, same commands, tests pass, behaviour identical) rather than
bit-for-bit identical, and say so if asked. Do not claim
reproducibility we have not demonstrated by rebuilding a tag and
comparing hashes.

## Verifying a download

```sh
sha256sum -c SHA256SUMS
```

Every file must report `OK`. The installers do this automatically
and refuse to install on a mismatch; manual downloads should be
checked the same way. If a checksum ever fails on a file we
published, treat it as a security incident (see `SECURITY.md`),
not as a packaging typo.
