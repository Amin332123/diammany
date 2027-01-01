#!/bin/sh
# Build the Diammany .rpm (Fedora / RHEL family) from already-built binaries.
#
#   scripts/build-rpm.sh [OUTPUT_DIR]
#
# Output: diammany-<version>-1.x86_64.rpm in OUTPUT_DIR (first argument,
# else $DIAMMANY_OUT_DIR, else ../files). The name has no %{?dist} tag
# on purpose: installers/install.sh requests exactly this filename, so
# an rpm built on Fedora must not come out as ...-1.fc41.x86_64.rpm.
# Relative output dirs are resolved against the caller's folder.
# Version comes from ./VERSION (override with DIAMMANY_VERSION).
#
# Needs: rpmbuild (Fedora/RHEL: sudo dnf install rpm-build; Ubuntu:
# sudo apt install rpm) and the two built programs:
#   shell/target/release/diammany   (or build/diammany)
#   build/engine-core
# Build them first with scripts/package.sh, or by hand:
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
#   cargo build --release --manifest-path shell/Cargo.toml
set -eu
# Staged package dirs must be world-readable regardless of the
# builder's umask (umask 077 would ship root-owned 700 dirs).
umask 022

# Resolve the output dir before cd-ing to the repo root, so a relative
# path means what the caller meant.
OUT_DIR="${1:-${DIAMMANY_OUT_DIR:-}}"
if [ -n "$OUT_DIR" ]; then
  case "$OUT_DIR" in
    /*) ;;
    *) OUT_DIR="$PWD/$OUT_DIR" ;;
  esac
fi

cd "$(dirname "$0")/.."
ROOT="$(pwd)"
if [ -z "$OUT_DIR" ]; then OUT_DIR="$ROOT/../files"; fi

if [ -n "${DIAMMANY_VERSION:-}" ]; then
  VERSION="$DIAMMANY_VERSION"
elif [ -f VERSION ]; then
  VERSION="$(tr -d ' \t\r\n' < VERSION)"
else
  echo "ERROR: VERSION file missing and DIAMMANY_VERSION not set." >&2
  exit 1
fi
# Validate before the version flows into rpmbuild --define (macro
# injection via %{} or spaces) or into filenames.
case "$VERSION" in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *) echo "ERROR: bad version '$VERSION' (expected a version like 0.4.0)." >&2; exit 1 ;;
esac
case "$VERSION" in
  *[!0-9.]*) echo "ERROR: bad version '$VERSION'." >&2; exit 1 ;;
esac
if [ "$(uname -m)" != "x86_64" ]; then
  echo "ERROR: the .rpm is x86_64; this machine is $(uname -m)." >&2
  exit 1
fi

# ---------------------------------------------------------- check inputs
MISSING=0
SHELL_BIN=""
if [ -x shell/target/release/diammany ]; then
  SHELL_BIN="shell/target/release/diammany"
elif [ -x build/diammany ]; then
  SHELL_BIN="build/diammany"
else
  echo "ERROR: diammany binary not found." >&2
  echo "  Looked in: shell/target/release/diammany, build/diammany" >&2
  MISSING=1
fi
if [ ! -x build/engine-core ]; then
  echo "ERROR: engine-core binary not found at build/engine-core" >&2
  MISSING=1
fi
for f in completions/diammany.bash completions/_diammany \
         completions/diammany.fish man/diammany.1 \
         packaging/diammany.desktop packaging/diammany.png \
         packaging/diammany.spec README.md LICENSE demo.gguf; do
  if [ ! -f "$f" ]; then
    echo "ERROR: required packaging file missing: $f" >&2
    MISSING=1
  fi
done
if [ "$MISSING" = "1" ]; then
  echo "" >&2
  echo "Build the programs first, then re-run this script:" >&2
  echo "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build" >&2
  echo "  cargo build --release --manifest-path shell/Cargo.toml" >&2
  echo "(or run scripts/package.sh, which builds both)" >&2
  exit 1
fi
if ! command -v rpmbuild >/dev/null 2>&1; then
  echo "ERROR: rpmbuild not found. Install it first:" >&2
  echo "  Fedora/RHEL:  sudo dnf install rpm-build" >&2
  echo "  Ubuntu:       sudo apt install rpm" >&2
  exit 1
fi

# --------------------------------------------------------------- stage it
TOP="$(mktemp -d)"
trap 'rm -rf "$TOP"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
mkdir -p "$TOP/SOURCES" "$TOP/SPECS" "$TOP/BUILD" "$TOP/RPMS" "$TOP/SRPMS" "$OUT_DIR"

# File names must match Source0..Source10 in packaging/diammany.spec.
install -m 0755 "$SHELL_BIN"            "$TOP/SOURCES/diammany"
install -m 0755 build/engine-core       "$TOP/SOURCES/engine-core"
install -m 0644 completions/diammany.bash "$TOP/SOURCES/diammany.bash"
install -m 0644 completions/_diammany     "$TOP/SOURCES/_diammany"
install -m 0644 completions/diammany.fish "$TOP/SOURCES/diammany.fish"
install -m 0644 man/diammany.1            "$TOP/SOURCES/diammany.1"
install -m 0644 packaging/diammany.desktop "$TOP/SOURCES/diammany.desktop"
install -m 0644 README.md                 "$TOP/SOURCES/README.md"
install -m 0644 demo.gguf                 "$TOP/SOURCES/demo.gguf"
install -m 0644 LICENSE                   "$TOP/SOURCES/LICENSE"
install -m 0644 packaging/diammany.png    "$TOP/SOURCES/diammany.png"

echo "== Building Diammany $VERSION .rpm =="
echo "   shell: $SHELL_BIN"
echo "   core:  build/engine-core"
rpmbuild -bb \
  --define "_topdir $TOP" \
  --define "_sourcedir $TOP/SOURCES" \
  --define "diammany_version $VERSION" \
  packaging/diammany.spec

# Select the exact expected filename, never "the first .rpm we find".
EXPECTED="diammany-$VERSION-1.x86_64.rpm"
RPM_FILE="$TOP/RPMS/x86_64/$EXPECTED"
if [ ! -f "$RPM_FILE" ]; then
  echo "ERROR: rpmbuild finished but $EXPECTED was not produced." >&2
  find "$TOP/RPMS" -name '*.rpm' >&2 || true
  exit 1
fi
install -m 0644 "$RPM_FILE" "$OUT_DIR/$EXPECTED"
echo "RPM: $OUT_DIR/$EXPECTED"
echo "Install on Fedora/RHEL with:"
echo "  sudo dnf install ./$EXPECTED"
echo "Then: diammany doctor"
