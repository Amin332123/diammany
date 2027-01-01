#!/bin/sh
# Build a Diammany AppImage (one file that runs on most Linux distros),
# or, if appimagetool is not installed, create the AppDir layout and say
# clearly what is missing. Nothing is faked: no AppImage is claimed
# unless appimagetool actually produced one.
#
#   scripts/build-appimage.sh
#
# Needs the two built programs:
#   shell/target/release/diammany   (or build/diammany)
#   build/engine-core
# Build them first with scripts/package.sh, or by hand:
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build
#   cargo build --release --manifest-path shell/Cargo.toml
#
# AppDir:  build/appimage/Diammany.AppDir/   (always created)
# Output:  ../files/Diammany-<version>-x86_64.AppImage (override the
#          folder with DIAMMANY_OUT_DIR; version from ./VERSION if
#          present, else 0.4.0, override with DIAMMANY_VERSION)
#
# Inside the AppImage, diammany and engine-core sit side by side in
# usr/bin/, which is exactly where shell/src/client.rs find_core()
# looks (next to the diammany executable). AppRun also sets
# DIAMMANY_CORE to the bundled core as a belt-and-braces fallback.
# The demo model sits in usr/share/diammany/, where serve --demo looks
# (<exe-dir>/../share/diammany/demo.gguf).
#
# Running the AppImage needs FUSE (libfuse2 on Ubuntu 22.04+:
# sudo apt install libfuse2), or run it with --appimage-extract-and-run.
# The binaries inside need glibc >= 2.35 (release builds use Ubuntu
# 22.04) and libgcc_s.so.1 from the host; neither is bundled.
set -eu
# Staged package dirs must be world-readable regardless of the
# builder's umask (umask 077 would ship root-owned 700 dirs).
umask 022
# Resolve a relative output dir against the caller's folder.
if [ -n "${DIAMMANY_OUT_DIR:-}" ]; then
  case "$DIAMMANY_OUT_DIR" in
    /*) ;;
    *) DIAMMANY_OUT_DIR="$PWD/$DIAMMANY_OUT_DIR" ;;
  esac
fi
cd "$(dirname "$0")/.."
ROOT="$(pwd)"

if [ -n "${DIAMMANY_VERSION:-}" ]; then
  VERSION="$DIAMMANY_VERSION"
elif [ -f VERSION ]; then
  VERSION="$(tr -d ' \t\r\n' < VERSION)"
else
  echo "ERROR: VERSION file missing and DIAMMANY_VERSION not set." >&2
  exit 1
fi
case "$VERSION" in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *) echo "ERROR: bad version '$VERSION'." >&2; exit 1 ;;
esac
case "$VERSION" in
  *[!0-9.]*) echo "ERROR: bad version '$VERSION'." >&2; exit 1 ;;
esac
OUT_DIR="${DIAMMANY_OUT_DIR:-$ROOT/../files}"
APPDIR="build/appimage/Diammany.AppDir"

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
         packaging/diammany.desktop README.md LICENSE demo.gguf; do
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

# The AppImage is x86_64; refuse to label other-arch binaries as such.
if [ "$(uname -m)" != "x86_64" ]; then
  echo "ERROR: AppImage is x86_64; this machine is $(uname -m)." >&2
  exit 1
fi
if command -v file >/dev/null 2>&1; then
  for _bin in "$SHELL_BIN" build/engine-core; do
    if ! file "$_bin" | grep -q 'x86-64'; then
      echo "ERROR: $_bin is not an x86-64 binary:" >&2
      file "$_bin" >&2
      exit 1
    fi
  done
fi

# ------------------------------------------------------- AppDir layout
echo "== Creating AppDir: $APPDIR =="
# Guard the rm -rf: never follow a symlinked build/ out of the repo.
for _d in build build/appimage "$APPDIR"; do
  if [ -L "$_d" ]; then
    echo "ERROR: $_d is a symlink; refusing to rm -rf through it." >&2
    exit 1
  fi
done
if [ -d build/appimage ]; then
  _real="$(cd build/appimage && pwd -P)"
  case "$_real" in
    "$ROOT"/*) ;;
    *) echo "ERROR: build/appimage resolves outside the repo: $_real" >&2; exit 1 ;;
  esac
fi
rm -rf "$APPDIR"
mkdir -p "$APPDIR/usr/bin" \
         "$APPDIR/usr/share/bash-completion/completions" \
         "$APPDIR/usr/share/zsh/site-functions" \
         "$APPDIR/usr/share/fish/vendor_completions.d" \
         "$APPDIR/usr/share/man/man1" \
         "$APPDIR/usr/share/applications" \
         "$APPDIR/usr/share/diammany" \
         "$APPDIR/usr/share/doc/diammany"

cp "$SHELL_BIN" "$APPDIR/usr/bin/diammany"
cp build/engine-core "$APPDIR/usr/bin/engine-core"
ln -s diammany "$APPDIR/usr/bin/engine"
chmod +x "$APPDIR/usr/bin/diammany" "$APPDIR/usr/bin/engine-core"

cp completions/diammany.bash "$APPDIR/usr/share/bash-completion/completions/diammany"
cp completions/_diammany "$APPDIR/usr/share/zsh/site-functions/_diammany"
cp completions/diammany.fish "$APPDIR/usr/share/fish/vendor_completions.d/diammany.fish"
cp man/diammany.1 "$APPDIR/usr/share/man/man1/diammany.1"
cp README.md "$APPDIR/usr/share/doc/diammany/README.md"
cp LICENSE "$APPDIR/usr/share/doc/diammany/LICENSE"
# Demo model where serve --demo looks: usr/bin/../share/diammany/.
cp demo.gguf "$APPDIR/usr/share/diammany/demo.gguf"

# Desktop entry at the AppDir root (AppImage requirement) and in the
# usual share/ place. Inside an AppImage the icon must be a file in the
# AppDir, so Icon=diammany (diammany.png below), not a theme icon.
sed -e 's/^Icon=.*/Icon=diammany/' -e 's/^Exec=.*/Exec=diammany/' \
  packaging/diammany.desktop > "$APPDIR/diammany.desktop"
cp "$APPDIR/diammany.desktop" "$APPDIR/usr/share/applications/diammany.desktop"

# Diamond icon (256x256 PNG): the checked-in packaging/diammany.png.
# Replace with real artwork when it exists.
if [ -f packaging/diammany.png ]; then
  cp packaging/diammany.png "$APPDIR/diammany.png"
elif ! command -v python3 >/dev/null 2>&1; then
  echo "ERROR: python3 not found; needed to generate the AppImage icon." >&2
  echo "Install python3, or drop a real diammany.png into $APPDIR/ and" >&2
  echo "remove this icon-generation block from scripts/build-appimage.sh." >&2
  exit 1
else
python3 - "$APPDIR/diammany.png" <<'PYEOF'
import struct, sys, zlib
S = 256
def px(x, y):
    d = abs(x - 128) / 90 + abs(y - 128) / 110
    if d < 1:
        return (139, 92, 246, 255) if x < 128 else (109, 40, 217, 255)
    return (24, 24, 32, 255)
raw = b"".join(b"\x00" + b"".join(bytes(px(x, y)) for x in range(S))
               for y in range(S))
def chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))
png = (b"\x89PNG\r\n\x1a\n"
       + chunk(b"IHDR", struct.pack(">IIBBBBB", S, S, 8, 6, 0, 0, 0))
       + chunk(b"IDAT", zlib.compress(raw, 9))
       + chunk(b"IEND", b""))
open(sys.argv[1], "wb").write(png)
PYEOF
fi
ln -sf diammany.png "$APPDIR/.DirIcon"

# AppRun: the entry point inside the AppImage.
cat > "$APPDIR/AppRun" <<'EOF'
#!/bin/sh
# Diammany AppImage entry point.
HERE="$(dirname "$(readlink -f "$0")")"
# Always the bundled core: a stray DIAMMANY_CORE in the environment
# must not silently swap the brain of a packaged AppImage.
export DIAMMANY_CORE="$HERE/usr/bin/engine-core"
exec "$HERE/usr/bin/diammany" "$@"
EOF
chmod +x "$APPDIR/AppRun"

echo "AppDir ready:"
find "$APPDIR" | sort | sed 's/^/  /'

# ------------------------------------------------------------ AppImage
if ! command -v appimagetool >/dev/null 2>&1; then
  echo ""
  echo "appimagetool is NOT installed, so no .AppImage file was created."
  echo "The AppDir above is complete and ready. To finish the job:"
  echo "  1. Get appimagetool from https://github.com/AppImage/appimagetool/releases"
  echo "     (download the x86_64 AppImage, VERIFY it against the checksum"
  echo "     published on that release page before running it, chmod +x it,"
  echo "     and put it on your PATH - never run an unverified download)"
  echo "  2. Re-run: scripts/build-appimage.sh"
  echo "     or run it by hand:"
  echo "       ARCH=x86_64 appimagetool $APPDIR Diammany-$VERSION-x86_64.AppImage"
  echo "You can also test the AppDir right now without appimagetool:"
  echo "  $APPDIR/AppRun doctor"
  exit 1
fi

mkdir -p "$OUT_DIR"
OUT_FILE="$OUT_DIR/Diammany-$VERSION-x86_64.AppImage"
echo "== Building AppImage with appimagetool =="
ARCH=x86_64 appimagetool "$APPDIR" "$OUT_FILE"
chmod +x "$OUT_FILE"
echo "AppImage: $OUT_FILE"
echo "Run it with: $OUT_FILE doctor"
echo "Note: running an AppImage needs FUSE (Ubuntu 22.04+: sudo apt"
echo "install libfuse2), or use: $OUT_FILE --appimage-extract-and-run doctor"
