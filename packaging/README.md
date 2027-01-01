# Packaging — Diammany on every Linux

Diammany is two programs that must stay together:

| Program | Language | Job |
|---|---|---|
| `diammany` | Rust (std-only) | The tool you touch: commands, PC check, model catalog/downloads, API server |
| `engine-core` | C++20 | The generation brain, in the background |

**The one rule every package follows:** `diammany` and `engine-core` are
installed **side by side in the same bin directory** (`/usr/bin` in system
packages), plus an `engine` alias symlink to `diammany`. That is because
`shell/src/client.rs` `find_core()` looks for the core in this order:

1. `$DIAMMANY_CORE` (or legacy `$OUR_ENGINE_CORE`)
2. next to the `diammany` executable: `<exe-dir>/engine-core`
3. `<exe-dir>/build/engine-core`
4. `./engine-core`, `./build/engine-core`, then bare `engine-core` (PATH)

It does **not** look in `/usr/lib/diammany/` or `../libexec/`. Putting the
core there would break `chat`/`run`/`serve`/`bench` until `find_core()`
learns that path — so no package here does that. (If that path is ever
added to `find_core()`, packages can move the core out of `/usr/bin` then,
and not before.)

All packages below are **binary packages**: they wrap already-built
programs, exactly like the existing `.deb` from `scripts/package.sh`.
Build the programs first:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
cargo build --release --manifest-path shell/Cargo.toml
# …or just: scripts/package.sh   (builds both, plus tarball + .deb)
```

Version is **0.4.0**, single-sourced from the `VERSION` file
(`DIAMMANY_VERSION` overrides in the build scripts; the PKGBUILD reads
`../VERSION` at makepkg time). Release CI refuses to build when the
git tag does not match `VERSION`.

## One artifact-name scheme

Every builder (release CI, `scripts/package.sh`, `scripts/build-rpm.sh`)
produces exactly the names the one-command installers request — this
table is the contract, and CI asserts it:

| Asset | Requested by |
|---|---|
| `diammany-<version>-linux-x86_64.tar.gz` | `install.sh` (default, no sudo) |
| `diammany-<version>-ubuntu-x86_64.tar.gz` | same tarball, Ubuntu name |
| `diammany_<version>_amd64.deb` | `install.sh --system` on Debian family |
| `diammany-<version>-1.x86_64.rpm` | `install.sh --system` on Fedora family (no `%{?dist}` tag, on purpose) |
| `diammany-<version>-windows-x64.zip` | `install.ps1` |
| `diammany-<version>-macos-arm64.tar.gz` | manual download (experimental, unsigned) |
| `install.sh`, `install.ps1`, `SHA256SUMS` | the installers themselves + checksums |

Release CI creates a **draft** GitHub release with these assets.
Publishing is a manual owner step, and so is mirroring: copy every
asset to `https://get.diammany.com/releases/v<version>/` (the
installers' default `DIAMMANY_RELEASE_BASE`) and the installer scripts
to `https://get.diammany.com/install.sh` / `install.ps1`. Nothing in
CI uploads to that host by itself. Until the mirror exists, the
one-command install cannot download — say so honestly.

**glibc floor:** Linux release binaries are built on Ubuntu 22.04 and
need glibc ≥ 2.35 (Ubuntu 22.04 / Debian 12 and newer). The .deb
declares `Depends: libc6 (>= <floor>), libgcc-s1` with the floor read
from the actual binaries; the installer checks the machine's glibc
(and refuses musl/Alpine) before downloading. Windows builds use the
static CRT (`/MT` + Rust `crt-static`), so no VC++ redistributable is
needed on a clean Windows 10.

## What each file is

| File | For | How to build / use |
|---|---|---|
| `packaging/diammany.spec` | Fedora / RHEL / Rocky / Alma (`.rpm`) | `scripts/build-rpm.sh` |
| `packaging/PKGBUILD` | Arch / Manjaro (`.pkg.tar.zst`) | `cd packaging && makepkg -f` |
| `packaging/diammany.desktop` | App menus (all distros) | Installed by the packages above |
| `scripts/build-rpm.sh` | Builds the `.rpm` into `../files/` | See below |
| `scripts/build-appimage.sh` | AppImage (any distro, one file) | See below |
| `completions/diammany.bash` | Bash tab-completion | Installed by packages; or `diammany completions bash` |
| `completions/_diammany` | Zsh tab-completion | Installed by packages; or `diammany completions zsh` |
| `completions/diammany.fish` | Fish tab-completion | Installed by packages; or `diammany completions fish` |
| `completions/diammany.ps1` | PowerShell tab-completion | `diammany completions powershell \| Out-String \| Invoke-Expression` |
| `man/diammany.1` | `man diammany` | Installed by packages to `/usr/share/man/man1/` |

`scripts/package.sh` builds the tarball, .deb, .rpm and Windows zip
(strict mode in release CI: any missing format fails the release, and
`SHA256SUMS` only ever lists artifacts produced by that run — stale
files from earlier runs are deleted first). The one-command installers
live in `installers/`
(`curl -fsSL https://get.diammany.com/install.sh | sh`). The website's job
stays the same: show/copy the one command per OS.

## Fedora / RHEL — `.rpm`

```sh
scripts/build-rpm.sh
# → ../files/diammany-0.4.0-1.x86_64.rpm
sudo dnf install ./diammany-0.4.0-1.x86_64.rpm
diammany doctor
```

Needs `rpmbuild` (`sudo dnf install rpm-build` on Fedora/RHEL,
`sudo apt install rpm` on Ubuntu). The script fails with a clear message
if the binaries or `rpmbuild` are missing; it stages the binaries,
completions, man page and desktop file into a temporary rpmbuild tree
and runs `rpmbuild -bb packaging/diammany.spec`. To run the spec by hand,
copy those same files (named as in the spec's `Source0`…`Source10`) into
`%{_sourcedir}` first.

Installs: `/usr/bin/diammany`, `/usr/bin/engine-core`, `/usr/bin/engine`
(alias), bash/zsh/fish completions, man page, desktop entry + icon,
demo model in `/usr/share/diammany/demo.gguf` (where `serve --demo`
looks), licence via `%license`, README in `/usr/share/doc/diammany/`.
Runtime deps (glibc symbols, `libgcc_s.so.1`) are auto-detected by rpm.

## Arch — `PKGBUILD`

```sh
cd packaging
makepkg -f
sudo pacman -U diammany-0.4.0-1-x86_64.pkg.tar.zst
diammany doctor
```

The PKGBUILD packages the binaries already built in this checkout
(`shell/target/release/diammany` or `build/diammany`, plus
`build/engine-core`) and fails clearly if they are missing. It installs
the same layout as the RPM, including demo model, icon and licence
(`/usr/share/licenses/diammany/LICENSE`), and depends on
`glibc` + `gcc-libs` (the Rust shell links `libgcc_s.so.1`).
**Limitation:** it only works inside a full checkout — not in a clean
chroot or on the AUR — until a public tarball exists to list in
`source=()` with checksums. For the AUR this would be `diammany-bin`
(prebuilt); a source-built `diammany` PKGBUILD makes sense once a public
source tarball exists — no download URL is invented here.

## AppImage — one file, any distro

```sh
scripts/build-appimage.sh
# → ../files/Diammany-0.4.0-x86_64.AppImage   (if appimagetool is installed)
./Diammany-0.4.0-x86_64.AppImage doctor
```

The script always creates the complete AppDir at
`build/appimage/Diammany.AppDir/` (`usr/bin/diammany` + `engine-core`
side by side, `AppRun`, desktop entry, icon, completions, man page).
If `appimagetool` is not installed it says so clearly, prints how to get
it (verify its checksum before running it), and exits non-zero
**without** claiming an AppImage was made — you can still test with
`build/appimage/Diammany.AppDir/AppRun doctor`. Running an AppImage
needs FUSE (`sudo apt install libfuse2` on Ubuntu 22.04+) or
`--appimage-extract-and-run`. The AppImage bundles neither glibc nor
`libgcc_s.so.1`; the host must provide glibc ≥ 2.35.

## Completions and man page

Completions cover all commands (`doctor models pull list chat run serve
bench rm config version completions help`, including `config init`),
only the options the CLI actually implements (`--help` is global and
for `serve` only; `--yes` is `rm` only), and the catalog model
ids (`smollm2-135m`, `smollm2-135m-q8`, `smollm2-360m`, `qwen2.5-0.5b`).
`scripts/check-completions.sh` (run in CI) diffs the command list in
`shell/src/main.rs` against `completions/*` and `man/diammany.1`, so a
new command cannot ship without completions. When the catalog in
`shell/src/catalog.rs` grows, update the model lists in
`completions/*` and `man/diammany.1` in the same change.

System packages install completions and the man page for you. Manual
install locations are in each completion file's header.

## Honest gaps / before publishing anywhere public

- **Licence:** `LICENSE` in the repo root is proprietary ("all rights
  reserved"). Every package installs it (deb copyright file, rpm
  `%license`, Arch `/usr/share/licenses/diammany/`, docs folder in
  tarball/zip/AppImage). Fedora/EPEL/AUR submission would require an
  approved open licence instead — a business decision, not yet made.
- **Icon:** `packaging/diammany.png` is a simple generated diamond;
  all system packages install it to
  `/usr/share/icons/hicolor/256x256/apps/diammany.png`. Replace with
  real artwork when it exists.
- **Architecture:** x86_64 only, matching the current binaries
  (`ExclusiveArch: x86_64` in the spec, `arch=('x86_64')` in the PKGBUILD).
- **Signing/hosting:** packages are unsigned (Windows SmartScreen and
  macOS Gatekeeper will warn; both are labelled experimental) and the
  `get.diammany.com` mirror is a manual owner step (see above). The
  one-command installer + SHA256-over-https flow remains the
  user-facing path; signing `SHA256SUMS` with a key pinned in the
  installers is still TODO (needs an owner-held key).
