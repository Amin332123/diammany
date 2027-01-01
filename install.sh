#!/bin/sh
# Install Diammany from an extracted release tarball. Very simple:
#   ./install.sh            -> installs to ~/.local/bin (no sudo needed)
#   ./install.sh /usr/local -> installs to /usr/local/bin (may need sudo)
# After install you just type:  diammany doctor
# (`engine` also works - it is an alias link to diammany.)
# This file ships inside the Linux tarball next to the two programs.
set -eu

if [ "$#" -gt 1 ]; then
  echo "Usage: ./install.sh [PREFIX]   (default: ~/.local)" >&2
  exit 2
fi
case "${1:-}" in
  -h|--help) echo "Usage: ./install.sh [PREFIX]   (default: ~/.local)"; exit 0 ;;
esac

# Resolve a relative PREFIX against the caller's folder, not this script's.
PREFIX="${1:-$HOME/.local}"
case "$PREFIX" in
  /*) ;;
  *) PREFIX="$PWD/$PREFIX" ;;
esac
cd "$(dirname "$0")"

# Preflight: right OS/arch, both programs present — before touching
# anything, so a bad tarball cannot leave a half install.
if [ "$(uname -s)" != "Linux" ]; then
  echo "This package is for Linux. On Windows use the PowerShell installer:" >&2
  echo "  irm https://get.diammany.com/install.ps1 | iex" >&2
  exit 1
fi
case "$(uname -m)" in
  x86_64|amd64) ;;
  *)
    echo "Sorry: this package is for x86_64 PCs only (yours: $(uname -m))." >&2
    exit 1
    ;;
esac
for f in diammany engine-core; do
  if [ ! -f "./$f" ]; then
    echo "Missing ./$f — run this script from the extracted Diammany folder." >&2
    exit 1
  fi
done

BIN_DIR="$PREFIX/bin"
SUDO=""
# Writable if the nearest existing ancestor of $BIN_DIR is writable.
_ancestor="$BIN_DIR"
while [ ! -d "$_ancestor" ]; do _ancestor="$(dirname "$_ancestor")"; done
if [ "$(id -u)" != "0" ] && [ ! -w "$_ancestor" ]; then
  if command -v sudo >/dev/null 2>&1; then
    SUDO="sudo"
  else
    echo "Cannot write to $PREFIX and sudo is not installed." >&2
    echo "Try the default install instead:  ./install.sh" >&2
    exit 1
  fi
fi
$SUDO mkdir -p "$BIN_DIR"

# Copy via temp name + rename: never a half-written binary, and
# renaming over a running program is safe on Linux.
install_file() {
  _tmp="$2.new.$$"
  $SUDO cp "$1" "$_tmp" && $SUDO chmod "$3" "$_tmp" && $SUDO mv -f "$_tmp" "$2"
}
if ! install_file ./diammany "$BIN_DIR/diammany" 755 ||
   ! install_file ./engine-core "$BIN_DIR/engine-core" 755; then
  echo "Could not write to $BIN_DIR." >&2
  echo "If 'diammany serve' is running, stop it (Ctrl+C) and re-run." >&2
  exit 1
fi
if [ -f demo.gguf ]; then install_file ./demo.gguf "$BIN_DIR/demo.gguf" 644; fi
# engine alias: never overwrite somebody else's program.
if [ -L "$BIN_DIR/engine" ] && [ "$(readlink "$BIN_DIR/engine")" = "diammany" ]; then
  :
elif [ -e "$BIN_DIR/engine" ] || [ -L "$BIN_DIR/engine" ]; then
  echo "  Note: $BIN_DIR/engine already exists and is not ours — kept it."
else
  $SUDO ln -s diammany "$BIN_DIR/engine"
fi

# Smoke test: the installed program must actually run.
if ! "$BIN_DIR/diammany" version >/dev/null 2>&1; then
  echo "Installed program does not run: $BIN_DIR/diammany version failed." >&2
  echo "(Wrong architecture or too-old glibc are the usual causes.)" >&2
  exit 1
fi
echo ""
echo "  Installed: $BIN_DIR/diammany  (alias: engine)"

# PATH advice: literal membership test, right rc file, quoted path.
ON_PATH=0
_old_ifs="$IFS"; IFS=:
# shellcheck disable=SC2086 # splitting $PATH on : is the point here
for _p in $PATH; do
  if [ "$_p" = "$BIN_DIR" ]; then ON_PATH=1; fi
done
IFS="$_old_ifs"
if [ "$ON_PATH" = "1" ]; then
  echo ""
  echo "  Start here:"
  echo "    diammany doctor              check this computer"
  echo "    diammany models              see models + approx speed here"
  echo "    diammany pull smollm2-135m   download a small model"
  echo "    diammany chat smollm2-135m   talk to it"
else
  SQ_BIN="$(printf '%s' "$BIN_DIR" | sed "s/'/'\\\\''/g")"
  echo ""
  echo "  One more step: add this folder to your PATH:"
  case "$(basename "${SHELL:-sh}")" in
    zsh)
      echo "    echo 'export PATH='\"'\"'$SQ_BIN'\"'\"':\$PATH' >> ~/.zshrc"
      echo "    source ~/.zshrc"
      ;;
    fish)
      echo "    fish_add_path '$SQ_BIN'"
      ;;
    *)
      echo "    echo 'export PATH='\"'\"'$SQ_BIN'\"'\"':\$PATH' >> ~/.bashrc"
      echo "    source ~/.bashrc"
      ;;
  esac
  echo "  Then run:  diammany doctor"
fi
echo ""
