#!/bin/sh
# Build Diammany USER packages (no source in user packages):
#   diammany-<version>-linux-x86_64.tar.gz    universal Linux tarball
#   diammany-<version>-ubuntu-x86_64.tar.gz   same tarball, Ubuntu name
#   diammany_<version>_amd64.deb              Debian/Ubuntu system package
#   diammany-<version>-1.x86_64.rpm           Fedora/RHEL system package
#   diammany-<version>-windows-x64.zip        Windows 10/11 x64
# These are exactly the names installers/install.sh and
# installers/install.ps1 request; release CI uses this script for the
# Linux packages so the names cannot drift apart again.
#
# Output folder: ../files/ by default, override with DIAMMANY_OUT_DIR.
# Formats: DIAMMANY_PACKAGE_FORMATS="tarball deb rpm windows" (default
# all). A format whose tooling is missing is skipped with a warning,
# unless DIAMMANY_PACKAGE_STRICT=1, which makes any skip/failure fatal
# (release CI sets this). Stale artifacts from earlier runs are deleted
# first and SHA256SUMS only ever lists files produced by THIS run, so
# a failed build can never be certified by an old file.
# Tests run before packaging unless DIAMMANY_SKIP_TESTS=1 (release CI
# sets that only because it already ran the same tests in earlier steps).
# Version single source: ./VERSION
set -eu
# Staged package dirs must be world-readable regardless of the
# builder's umask (umask 077 would ship root-owned 700 dirs).
umask 022
cd "$(dirname "$0")/.."
VERSION="$(tr -d ' \t\r\n' < VERSION)"
case "$VERSION" in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *) echo "Bad VERSION '$VERSION' (expected a version like 0.4.0)." >&2; exit 1 ;;
esac
case "$VERSION" in
  *[!0-9.]*) echo "Bad VERSION '$VERSION'." >&2; exit 1 ;;
esac
# Installer default versions must match VERSION (single source), or the
# one-command install downloads a release that does not exist.
grep -q "DIAMMANY_VERSION:-$VERSION}" installers/install.sh || {
  echo "ERROR: installers/install.sh default version != VERSION ($VERSION)" >&2; exit 1; }
grep -q "\"$VERSION\"" installers/install.ps1 || {
  echo "ERROR: installers/install.ps1 default version != VERSION ($VERSION)" >&2; exit 1; }
grep -q "version = \"$VERSION\"" shell/Cargo.toml || {
  echo "ERROR: shell/Cargo.toml version != VERSION ($VERSION)" >&2; exit 1; }
if [ "$(uname -m)" != "x86_64" ]; then
  echo "ERROR: packages are x86_64; this machine is $(uname -m)." >&2
  echo "Refusing to label $(uname -m) binaries as x86_64." >&2
  exit 1
fi
FORMATS="${DIAMMANY_PACKAGE_FORMATS:-tarball deb rpm windows}"
STRICT="${DIAMMANY_PACKAGE_STRICT:-0}"
OUT_DIR="${DIAMMANY_OUT_DIR:-../files}"
case "$OUT_DIR" in
  /*) ;;
  *) OUT_DIR="$PWD/$OUT_DIR" ;;
esac
mkdir -p "$OUT_DIR"
FILES="$(cd "$OUT_DIR" && pwd)"
export PATH="$HOME/.cargo/bin:$PATH"

want() {
  case " $FORMATS " in *" $1 "*) return 0 ;; *) return 1 ;; esac
}

# Required inputs must exist; a renamed LICENSE/README must fail the
# build loudly, not ship a package without its licence.
for f in README.md INSTALL.md FEATURE_MATRIX.md CHANGELOG.md LICENSE \
         demo.gguf run-demo.sh install.sh \
         examples/python_client.py examples/curl_examples.sh \
         completions/diammany.bash completions/_diammany \
         completions/diammany.fish completions/diammany.ps1 \
         man/diammany.1 packaging/diammany.desktop packaging/diammany.png \
         installers/install.sh installers/install.ps1; do
  if [ ! -f "$f" ]; then
    echo "ERROR: required packaging file missing: $f" >&2
    exit 1
  fi
done

# Delete every artifact this run could produce, so nothing stale can
# be picked up and certified below.
for f in "diammany-$VERSION-linux-x86_64.tar.gz" \
         "diammany-$VERSION-ubuntu-x86_64.tar.gz" \
         "diammany_${VERSION}_amd64.deb" \
         "diammany-$VERSION-1.x86_64.rpm" \
         "diammany-$VERSION-windows-x64.zip" \
         SHA256SUMS; do
  rm -f "$FILES/$f"
done

PRODUCED=""
FAILED=0
note_produced() { PRODUCED="$PRODUCED $1"; }
note_failed() {
  echo "$1" >&2
  FAILED=1
}

echo "== Building C++ generation core (Linux) =="
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build build -j2
echo "== Building Rust app/server shell (Linux) =="
cargo build --release --manifest-path shell/Cargo.toml
cp shell/target/release/diammany build/diammany
ln -sf diammany build/engine

if [ "${DIAMMANY_SKIP_TESTS:-0}" = "1" ]; then
  echo "== Tests skipped (DIAMMANY_SKIP_TESTS=1) =="
else
  echo "== Running tests before packaging =="
  ctest --test-dir build --output-on-failure
  cargo test --manifest-path shell/Cargo.toml
fi
echo "== Smoke test (version + doctor + demo through the core) =="
./build/diammany version
./build/diammany doctor >/dev/null
./build/diammany --demo >/dev/null
echo "Smoke test passed."

# Honest glibc floor for the .deb Depends: the highest GLIBC_x.y symbol
# either binary needs. Release CI builds on Ubuntu 22.04, so this is
# 2.35 there; a local build on a newer Ubuntu honestly declares more.
GLIBC_FLOOR="2.35"
if command -v objdump >/dev/null 2>&1; then
  _floor="$(objdump -T build/diammany build/engine-core 2>/dev/null |
    grep -o 'GLIBC_[0-9][0-9.]*' | sed 's/GLIBC_//' | sort -V | tail -1)"
  if [ -n "$_floor" ]; then GLIBC_FLOOR="$_floor"; fi
fi
echo "glibc floor of these binaries: $GLIBC_FLOOR"
if [ "$GLIBC_FLOOR" != "2.35" ]; then
  echo "NOTE: release packages must be built on Ubuntu 22.04 (glibc 2.35)"
  echo "      so they run on old PCs. This build needs glibc $GLIBC_FLOOR."
fi

STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

stage_user() {
  # stage_user DIR — docs/examples/completions/man next to the binaries.
  mkdir -p "$1/examples" "$1/completions" "$1/man"
  install -m 0644 README.md INSTALL.md FEATURE_MATRIX.md CHANGELOG.md \
    LICENSE "$1/"
  install -m 0644 examples/python_client.py examples/curl_examples.sh \
    "$1/examples/"
  install -m 0644 completions/diammany.bash completions/_diammany \
    completions/diammany.fish completions/diammany.ps1 "$1/completions/"
  install -m 0644 man/diammany.1 "$1/man/"
}

# ------------------------------------------------------------- tarball
if want tarball; then
  PKG="$STAGE/diammany"
  mkdir -p "$PKG"
  install -m 0755 build/diammany "$PKG/diammany"
  install -m 0755 build/engine-core "$PKG/engine-core"
  strip "$PKG/diammany" "$PKG/engine-core" 2>/dev/null || true
  install -m 0644 demo.gguf "$PKG/demo.gguf"
  cp "$PKG/diammany" "$PKG/engine"  # copy, not symlink: installer refuses link members
  install -m 0755 run-demo.sh "$PKG/run-demo.sh"
  install -m 0755 install.sh "$PKG/install.sh"
  stage_user "$PKG"
  TARBALL="diammany-$VERSION-linux-x86_64.tar.gz"
  tar -czf "$FILES/$TARBALL" -C "$STAGE" diammany
  cp "$FILES/$TARBALL" "$FILES/diammany-$VERSION-ubuntu-x86_64.tar.gz"
  note_produced "$TARBALL"
  note_produced "diammany-$VERSION-ubuntu-x86_64.tar.gz"
  echo "Tarball: $FILES/$TARBALL"
fi

# ----------------------------------------------------------------- deb
if want deb; then
  if ! command -v dpkg-deb >/dev/null 2>&1; then
    if [ "$STRICT" = "1" ]; then
      note_failed "Deb: FAILED (dpkg-deb missing, strict mode)"
    else
      echo "Deb: skipped (dpkg-deb missing)"
    fi
  else
    DEB="$STAGE/deb"
    mkdir -p "$DEB/DEBIAN" "$DEB/usr/bin" \
      "$DEB/usr/share/diammany/examples" \
      "$DEB/usr/share/doc/diammany" \
      "$DEB/usr/share/man/man1" \
      "$DEB/usr/share/bash-completion/completions" \
      "$DEB/usr/share/zsh/site-functions" \
      "$DEB/usr/share/fish/vendor_completions.d" \
      "$DEB/usr/share/applications" \
      "$DEB/usr/share/icons/hicolor/256x256/apps"
    # One layout everywhere: programs in /usr/bin, demo model in
    # /usr/share/diammany (where serve --demo looks: ../share/diammany).
    install -m 0755 build/diammany "$DEB/usr/bin/diammany"
    install -m 0755 build/engine-core "$DEB/usr/bin/engine-core"
    strip "$DEB/usr/bin/diammany" "$DEB/usr/bin/engine-core" 2>/dev/null || true
    ln -s diammany "$DEB/usr/bin/engine"
    install -m 0644 demo.gguf "$DEB/usr/share/diammany/demo.gguf"
    install -m 0644 examples/python_client.py examples/curl_examples.sh \
      "$DEB/usr/share/diammany/examples/"
    install -m 0644 README.md INSTALL.md FEATURE_MATRIX.md \
      "$DEB/usr/share/doc/diammany/"
    install -m 0644 LICENSE "$DEB/usr/share/doc/diammany/copyright"
    # Debian-format changelog (gzipped, as policy expects).
    {
      echo "diammany ($VERSION) stable; urgency=medium"
      echo ""
      echo "  * Diammany $VERSION. See CHANGELOG.md in the release notes."
      echo ""
      echo " -- Diammany Team  $(date -R)"
    } > "$STAGE/changelog"
    gzip -9n -c "$STAGE/changelog" > "$DEB/usr/share/doc/diammany/changelog.gz"
    chmod 0644 "$DEB/usr/share/doc/diammany/changelog.gz"
    gzip -9n -c man/diammany.1 > "$DEB/usr/share/man/man1/diammany.1.gz"
    chmod 0644 "$DEB/usr/share/man/man1/diammany.1.gz"
    install -m 0644 completions/diammany.bash \
      "$DEB/usr/share/bash-completion/completions/diammany"
    install -m 0644 completions/_diammany \
      "$DEB/usr/share/zsh/site-functions/_diammany"
    install -m 0644 completions/diammany.fish \
      "$DEB/usr/share/fish/vendor_completions.d/diammany.fish"
    install -m 0644 packaging/diammany.desktop \
      "$DEB/usr/share/applications/diammany.desktop"
    install -m 0644 packaging/diammany.png \
      "$DEB/usr/share/icons/hicolor/256x256/apps/diammany.png"
    INSTALLED_SIZE="$(du -sk "$DEB/usr" | awk '{print $1}')"
    cat > "$DEB/DEBIAN/control" <<EOF
Package: diammany
Version: $VERSION
Section: utils
Priority: optional
Architecture: amd64
Maintainer: Diammany Team
Homepage: https://get.diammany.com
Installed-Size: $INSTALLED_SIZE
Depends: libc6 (>= $GLIBC_FLOOR), libgcc-s1
Description: Local AI for any computer - professional terminal tool
 Check your PC (diammany doctor), see models with approx speed on your
 machine (diammany models), download (diammany pull), chat in the terminal
 (diammany chat) or run an API server with a link (diammany serve).
 Rust app shell + C++ generation core. Private, offline, no telemetry.
EOF
    chmod 0755 "$DEB" "$DEB/DEBIAN"
    DEB_FILE="diammany_${VERSION}_amd64.deb"
    dpkg-deb --build --root-owner-group "$DEB" "$FILES/$DEB_FILE" >/dev/null
    note_produced "$DEB_FILE"
    echo "Deb: $FILES/$DEB_FILE (Depends: libc6 >= $GLIBC_FLOOR, libgcc-s1)"
  fi
fi

# ----------------------------------------------------------------- rpm
if want rpm; then
  if command -v rpmbuild >/dev/null 2>&1 && [ -f packaging/diammany.spec ]; then
    if DIAMMANY_VERSION="$VERSION" sh scripts/build-rpm.sh "$FILES"; then
      if [ -f "$FILES/diammany-$VERSION-1.x86_64.rpm" ]; then
        note_produced "diammany-$VERSION-1.x86_64.rpm"
        echo "Rpm: built"
      else
        note_failed "Rpm: FAILED (expected diammany-$VERSION-1.x86_64.rpm not produced)"
      fi
    else
      note_failed "Rpm: FAILED (see above) - not faking it"
    fi
  elif [ "$STRICT" = "1" ]; then
    note_failed "Rpm: FAILED (rpmbuild or packaging/diammany.spec missing, strict mode)"
  else
    echo "Rpm: skipped (rpmbuild or packaging/diammany.spec missing)"
  fi
fi

# ------------------------------------------------------------- windows
if want windows; then
  if command -v x86_64-w64-mingw32-g++ >/dev/null 2>&1 && \
     rustup target list --installed 2>/dev/null | grep -q x86_64-pc-windows-gnu; then
    echo "== Building Windows 10/11 x64 (.exe, static, no DLL hunt) =="
    cmake -S . -B build-windows -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake \
      -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++" >/dev/null
    cmake --build build-windows -j2 --target engine
    x86_64-w64-mingw32-strip build-windows/engine-core.exe
    RUSTFLAGS="-C target-feature=+crt-static" cargo build --release \
      --manifest-path shell/Cargo.toml --target x86_64-pc-windows-gnu
    WIN="$STAGE/win/diammany"
    mkdir -p "$WIN"
    install -m 0755 shell/target/x86_64-pc-windows-gnu/release/diammany.exe \
      "$WIN/diammany.exe"
    install -m 0755 build-windows/engine-core.exe "$WIN/engine-core.exe"
    install -m 0644 demo.gguf "$WIN/demo.gguf"
    cp "$WIN/diammany.exe" "$WIN/engine.exe"
    stage_user "$WIN"
    WIN_FILE="diammany-$VERSION-windows-x64.zip"
    (cd "$STAGE/win" && zip -qr "$FILES/$WIN_FILE" diammany)
    note_produced "$WIN_FILE"
    echo "Windows zip: $FILES/$WIN_FILE"
  elif [ "$STRICT" = "1" ]; then
    note_failed "Windows zip: FAILED (mingw/rust-windows target missing, strict mode)"
  else
    echo "Windows zip: skipped (mingw/rust-windows target missing; CI builds it)"
  fi
fi

# ------------------------------------------------------------ checksums
install -m 0644 installers/install.sh "$FILES/install.sh"
install -m 0644 installers/install.ps1 "$FILES/install.ps1"
note_produced "install.sh"
note_produced "install.ps1"
# $PRODUCED is a space-separated list of our own fixed filenames (no
# spaces possible: version is validated above), so word splitting here
# is intended and safe.
# shellcheck disable=SC2086
(cd "$FILES" && sha256sum -- $PRODUCED > SHA256SUMS)
echo "SHA256SUMS covers only this run's artifacts:"
cat "$FILES/SHA256SUMS"
# shellcheck disable=SC2086
ls -lh "$FILES"/diammany*"$VERSION"* 2>/dev/null || true

if [ "$FAILED" = "1" ]; then
  echo "Packaging finished WITH FAILURES (see above)." >&2
  exit 1
fi
echo "Packaging done: $FILES"
