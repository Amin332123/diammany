#!/bin/sh
# Diammany — AI for any computer. One-command installer for Linux.
#
#   curl -fsSL https://diammany.vercel.app/install.sh | sh
#
# That is all. No sudo by default: installs to ~/.local/bin.
# System install (all users):  curl -fsSL .../install.sh | sh -s -- --system
# Uninstall:                   curl -fsSL .../install.sh | sh -s -- --uninstall
#
# The download is verified with SHA256 before anything is installed.
# Downloads are https-only (no redirect downgrade to http). The only
# exception is an explicit http://127.0.0.1 / http://localhost release
# base, which exists so the installer itself can be tested locally.
#
# Release assets this installer requests (release CI and
# scripts/package.sh produce exactly these names):
#   diammany-<version>-linux-x86_64.tar.gz   (default, no sudo)
#   diammany_<version>_amd64.deb             (--system, Debian family)
#   diammany-<version>-1.x86_64.rpm          (--system, Fedora family)
# plus SHA256SUMS next to them. The owner mirrors the release assets to
# https://diammany.vercel.app/releases/v<version>/ (TODO: move to get.diammany.com when domain is bought) (see packaging/README.md).
set -eu

VERSION="${DIAMMANY_VERSION:-0.4.1}"
# Validate before the version flows into URLs or file paths.
case "$VERSION" in
  *[!0-9.]*|.*|*.|*..*|'')
    echo "Bad DIAMMANY_VERSION '$VERSION' (expected a version like 0.4.0)." >&2
    exit 2
    ;;
esac
case "$VERSION" in
  [0-9]*.[0-9]*.[0-9]*) ;;
  *)
    echo "Bad DIAMMANY_VERSION '$VERSION' (expected a version like 0.4.0)." >&2
    exit 2
    ;;
esac
BASE="${DIAMMANY_RELEASE_BASE:-https://diammany.vercel.app/releases/v$VERSION}"
BASE="${BASE%/}"
# https only; plain http is refused except for a localhost test server.
LOCAL_HTTP=0
case "$BASE" in
  https://*) ;;
  http://127.0.0.1|http://127.0.0.1:*|http://127.0.0.1/*|\
  http://localhost|http://localhost:*|http://localhost/*)
    LOCAL_HTTP=1
    ;;
  *)
    echo "Refusing release base '$BASE': downloads must use https." >&2
    echo "(http is allowed only for http://127.0.0.1 or http://localhost tests.)" >&2
    exit 2
    ;;
esac

SYSTEM=0
UNINSTALL=0
for arg in "$@"; do
  case "$arg" in
    --system) SYSTEM=1 ;;
    --uninstall) UNINSTALL=1 ;;
    *) echo "Unknown option: $arg (use --system or --uninstall)" >&2; exit 2 ;;
  esac
done
if [ "${DIAMMANY_SYSTEM:-0}" = "1" ]; then SYSTEM=1; fi

if [ "$SYSTEM" = "1" ]; then
  BIN_DIR="${DIAMMANY_INSTALL_DIR:-/usr/local/bin}"
else
  BIN_DIR="${DIAMMANY_INSTALL_DIR:-$HOME/.local/bin}"
fi

say() { printf '%s\n' "$*"; }

# Where downloaded models live (must match shell/src/catalog.rs store_dir).
models_dir() {
  if [ -n "${DIAMMANY_HOME:-}" ]; then
    printf '%s/models' "$DIAMMANY_HOME"
  elif [ -n "${XDG_DATA_HOME:-}" ]; then
    printf '%s/diammany/models' "$XDG_DATA_HOME"
  else
    printf '%s/.local/share/diammany/models' "$HOME"
  fi
}

# sudo only when needed and available; empty when already root.
SUDO=""
need_sudo() {
  # need_sudo PATH — true if writing PATH needs sudo. Sets $SUDO.
  # Writable means the nearest existing ancestor is writable, so a
  # not-yet-created ~/.local/bin does not trigger a sudo prompt.
  if [ "$(id -u)" = "0" ]; then SUDO=""; return 1; fi
  _ancestor="$1"
  while [ ! -d "$_ancestor" ]; do _ancestor="$(dirname "$_ancestor")"; done
  if [ -w "$_ancestor" ]; then SUDO=""; return 1; fi
  if command -v sudo >/dev/null 2>&1; then SUDO="sudo"; return 0; fi
  say "This step needs administrator rights, but 'sudo' is not installed."
  say "Install sudo, run as root, or use the normal install (no --system)."
  exit 1
}

# Is a system package installed? (deb/rpm installs are owned by the
# package manager; uninstall must go through it, not rm.)
deb_installed() {
  command -v dpkg-query >/dev/null 2>&1 &&
    dpkg-query -W -f='${Status}' diammany 2>/dev/null | grep -q 'install ok installed'
}
rpm_installed() {
  command -v rpm >/dev/null 2>&1 && rpm -q diammany >/dev/null 2>&1
}

# Remove the files a tarball install put in $1 (only our own names; the
# engine alias only if it is still our symlink). Echoes what was removed.
# Returns 0 if anything was removed.
remove_tarball_files() {
  _dir="$1"
  _removed=0
  for _f in diammany engine-core demo.gguf .diammany-install; do
    if [ -e "$_dir/$_f" ] || [ -L "$_dir/$_f" ]; then
      if need_sudo "$_dir"; then $SUDO rm -f "$_dir/$_f"; else rm -f "$_dir/$_f"; fi
      say "  Removed $_dir/$_f"
      _removed=1
    fi
  done
  if [ -L "$_dir/engine" ] && [ "$(readlink "$_dir/engine")" = "diammany" ]; then
    if need_sudo "$_dir"; then $SUDO rm -f "$_dir/engine"; else rm -f "$_dir/engine"; fi
    say "  Removed $_dir/engine (alias)"
    _removed=1
  elif [ -e "$_dir/engine" ]; then
    say "  Kept $_dir/engine (it is not our alias link any more)."
  fi
  [ "$_removed" = "1" ]
}

# ------------------------------------------------------------- uninstall
if [ "$UNINSTALL" = "1" ]; then
  say ""
  REMOVED=0
  # 1. System package, if present — whoever asks, with or without
  #    --system, so an uninstall never silently leaves it behind.
  if deb_installed; then
    say "  Removing the Diammany system package (.deb) ..."
    if [ "$(id -u)" = "0" ]; then
      apt-get remove -y diammany
    elif command -v sudo >/dev/null 2>&1; then
      sudo apt-get remove -y diammany
    else
      say "  Need sudo (or root) to remove the .deb package. Nothing removed."
      exit 1
    fi
    REMOVED=1
  elif rpm_installed; then
    say "  Removing the Diammany system package (.rpm) ..."
    if [ "$(id -u)" = "0" ]; then
      if command -v dnf >/dev/null 2>&1; then dnf remove -y diammany; else rpm -e diammany; fi
    elif command -v sudo >/dev/null 2>&1; then
      if command -v dnf >/dev/null 2>&1; then sudo dnf remove -y diammany; else sudo rpm -e diammany; fi
    else
      say "  Need sudo (or root) to remove the .rpm package. Nothing removed."
      exit 1
    fi
    REMOVED=1
  fi
  # 2. Tarball install in the requested bin dir, and (for a plain
  #    --uninstall) also check the system tarball location, so the two
  #    install styles cannot hide from each other.
  if remove_tarball_files "$BIN_DIR"; then REMOVED=1; fi
  if [ "$SYSTEM" != "1" ] && [ -z "${DIAMMANY_INSTALL_DIR:-}" ]; then
    if [ -e /usr/local/bin/diammany ]; then
      if deb_installed || rpm_installed; then
        : # owned by the package manager; handled above
      else
        say "  Also found a system copy in /usr/local/bin — removing it too."
        if remove_tarball_files /usr/local/bin; then REMOVED=1; fi
      fi
    fi
  fi
  # 3. Completions/man page the tarball install added for this user.
  for _f in \
    "$HOME/.local/share/bash-completion/completions/diammany" \
    "$HOME/.local/share/zsh/site-functions/_diammany" \
    "$HOME/.config/fish/completions/diammany.fish" \
    "$HOME/.local/share/man/man1/diammany.1"; do
    if [ -f "$_f" ]; then rm -f "$_f"; say "  Removed $_f"; REMOVED=1; fi
  done
  if [ "$REMOVED" = "1" ]; then
    say "  Done. Your downloaded models were kept in:"
    say "    $(models_dir)"
    say "  Delete that folder too if you want everything gone."
  else
    say "  Diammany was not found in $BIN_DIR or as a system package."
    say "  Nothing was removed. (Models, if any, are in $(models_dir).)"
  fi
  say ""
  exit 0
fi

# ---------------------------------------------------------- check machine
OS="$(uname -s)"
ARCH="$(uname -m)"
if [ "$OS" != "Linux" ]; then
  say "This installer is for Linux. On Windows use PowerShell:"
  say "  irm https://diammany.vercel.app/install.ps1 | iex"
  exit 1
fi
case "$ARCH" in
  x86_64|amd64) PKG_ARCH="x86_64" ;;
  *)
    say "Sorry: Diammany v$VERSION is ready for x86_64 PCs only (yours: $ARCH)."
    say "ARM/other builds are planned — we won't install something broken."
    exit 1
    ;;
esac

# Distro family from ID + ID_LIKE, so derivatives (Zorin, elementary,
# Kali, Nobara, ...) pick the right package too.
DISTRO="linux"
ID_LIKE=""
if [ -r /etc/os-release ]; then
  DISTRO="$(sed -n 's/^ID=//p' /etc/os-release | tr -d '"' | head -1)"
  ID_LIKE="$(sed -n 's/^ID_LIKE=//p' /etc/os-release | tr -d '"' | head -1)"
  [ -n "$DISTRO" ] || DISTRO="linux"
fi
FAMILY="tarball"
case " $DISTRO $ID_LIKE " in
  *" debian "*|*" ubuntu "*) FAMILY="deb" ;;
  *" fedora "*|*" rhel "*|*" centos "*) FAMILY="rpm" ;;
esac
case "$DISTRO" in
  ubuntu|debian|linuxmint|pop|zorin|elementary|kali|raspbian|devuan|mx|antix)
    FAMILY="deb" ;;
  fedora|rhel|centos|rocky|almalinux|nobara|ol|amzn|mageia)
    FAMILY="rpm" ;;
esac

# libc check: release binaries are built on Ubuntu 22.04 and need
# glibc >= 2.35. Refuse clearly instead of installing something that
# cannot start (old distros, musl/Alpine).
GLIBC_VER=""
if command -v getconf >/dev/null 2>&1; then
  GLIBC_VER="$(getconf GNU_LIBC_VERSION 2>/dev/null | awk '{print $2}')"
fi
if [ -n "$GLIBC_VER" ]; then
  _major="${GLIBC_VER%%.*}"
  _minor="${GLIBC_VER#*.}"; _minor="${_minor%%.*}"
  case "$_major$_minor" in *[!0-9]*|'') _major=0; _minor=0 ;; esac
  if [ "$_major" -lt 2 ] || { [ "$_major" = "2" ] && [ "$_minor" -lt 35 ]; }; then
    say "Sorry: this computer has glibc $GLIBC_VER, and Diammany v$VERSION"
    say "needs glibc 2.35 or newer (Ubuntu 22.04 / Debian 12 and newer)."
    say "We won't install something that cannot start."
    exit 1
  fi
elif ldd --version 2>&1 | grep -qi musl || [ "$DISTRO" = "alpine" ]; then
  say "Sorry: this computer uses musl libc (Alpine-style), and Diammany"
  say "v$VERSION is built for glibc. A musl build is planned."
  exit 1
else
  say "  Note: could not confirm the glibc version; continuing."
fi

# Choose the best package: .deb/.rpm for system install on those
# families, otherwise the universal tarball (no sudo by default).
USE_DEB=0
USE_RPM=0
if [ "$SYSTEM" = "1" ]; then
  case "$FAMILY" in
    deb) USE_DEB=1 ;;
    rpm) USE_RPM=1 ;;
  esac
fi

say ""
say "  ◆ Diammany — AI for any computer  v$VERSION"
say "  Checking your computer: $DISTRO, $ARCH"
# Kernels need AVX2 *and* FMA for the fast path.
if grep -qw avx2 /proc/cpuinfo 2>/dev/null && grep -qw fma /proc/cpuinfo 2>/dev/null; then
  say "  Fast math (AVX2+FMA): yes"
else
  say "  Fast math (AVX2+FMA): no — small models will still work, slower."
fi

# --------------------------------------------------------------- download
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

download() {
  # download URL DEST — one attempt, https-only (no downgrade redirects).
  if command -v curl >/dev/null 2>&1; then
    if [ "$LOCAL_HTTP" = "1" ]; then
      curl -fsSL --proto '=http,https' --proto-redir '=http,https' \
        --connect-timeout 15 --retry 2 --progress-bar -o "$2" "$1"
    else
      curl -fsSL --proto '=https' --proto-redir '=https' --tlsv1.2 \
        --connect-timeout 15 --retry 2 --progress-bar -o "$2" "$1"
    fi
  elif command -v wget >/dev/null 2>&1; then
    if [ "$LOCAL_HTTP" = "1" ]; then
      wget --timeout=30 --tries=2 --show-progress -O "$2" "$1"
    else
      wget --https-only --timeout=30 --tries=2 --show-progress -O "$2" "$1"
    fi
  else
    say "Need curl or wget first:  sudo apt install curl"
    return 1
  fi
}

if [ "$USE_DEB" = "1" ]; then
  FILE="diammany_${VERSION}_amd64.deb"
elif [ "$USE_RPM" = "1" ]; then
  FILE="diammany-${VERSION}-1.x86_64.rpm"
else
  FILE="diammany-${VERSION}-linux-${PKG_ARCH}.tar.gz"
fi

say "  Downloading $FILE ..."
if ! download "$BASE/$FILE" "$TMP/$FILE" || ! download "$BASE/SHA256SUMS" "$TMP/SHA256SUMS"; then
  say ""
  say "  Could not download Diammany from $BASE"
  say "  Check your internet connection. If the public release is not"
  say "  live yet, nothing was installed — check back soon."
  exit 1
fi

say "  Verifying download (SHA256) ..."
EXPECTED="$(grep "  $FILE\$" "$TMP/SHA256SUMS" | awk '{print $1}' | head -1)"
if [ -z "$EXPECTED" ]; then
  say "Could not find checksum for $FILE — refusing to install."
  exit 1
fi
if command -v sha256sum >/dev/null 2>&1; then
  ACTUAL="$(sha256sum "$TMP/$FILE" | awk '{print $1}')"
elif command -v shasum >/dev/null 2>&1; then
  ACTUAL="$(shasum -a 256 "$TMP/$FILE" | awk '{print $1}')"
else
  say "Need sha256sum to verify the download safely."
  exit 1
fi
if [ "$ACTUAL" != "$EXPECTED" ]; then
  say "Checksum does not match — refusing to install a broken/changed file."
  exit 1
fi
say "  ✓ Verified."

# ---------------------------------------------------------------- install
# Copy SRC to DEST via a temp name in the same folder + rename, so an
# upgrade never leaves a half-written binary (and renaming over a
# running program is safe on Linux).
install_file() {
  # install_file SRC DEST MODE [sudo]
  _tmp="$2.new.$$"
  if [ "${4:-}" = "sudo" ]; then
    $SUDO cp "$1" "$_tmp" && $SUDO chmod "$3" "$_tmp" && $SUDO mv -f "$_tmp" "$2"
  else
    cp "$1" "$_tmp" && chmod "$3" "$_tmp" && mv -f "$_tmp" "$2"
  fi
}

if [ "$USE_DEB" = "1" ]; then
  say "  Installing system package (sudo may ask your password) ..."
  if ! need_sudo /usr/bin; then SUDO=""; fi
  if ! $SUDO apt-get install -y "$TMP/$FILE"; then
    say "  The .deb install failed — see the apt output above."
    exit 1
  fi
  BIN_DIR="/usr/bin"
elif [ "$USE_RPM" = "1" ]; then
  say "  Installing system package (sudo may ask your password) ..."
  if ! need_sudo /usr/bin; then SUDO=""; fi
  if command -v dnf >/dev/null 2>&1; then
    if ! $SUDO dnf install -y "$TMP/$FILE"; then
      say "  The .rpm install failed — see the dnf output above."
      exit 1
    fi
  elif command -v rpm >/dev/null 2>&1; then
    if ! $SUDO rpm -Uvh "$TMP/$FILE"; then
      say "  The .rpm install failed — see the rpm output above."
      exit 1
    fi
  else
    say "  Neither dnf nor rpm found — cannot install the .rpm."
    exit 1
  fi
  BIN_DIR="/usr/bin"
else
  # Validate the tarball before extracting: only diammany/... members,
  # no absolute paths, no .., no symlink/hardlink members.
  tar -tzf "$TMP/$FILE" > "$TMP/members.txt"
  while IFS= read -r _m; do
    case "$_m" in
      diammany|diammany/|diammany/*) ;;
      *) say "Refusing package: unexpected file '$_m' in tarball."; exit 1 ;;
    esac
    case "$_m" in
      *../*|*/..) say "Refusing package: unsafe path '$_m'."; exit 1 ;;
    esac
  done < "$TMP/members.txt"
  if tar -tvzf "$TMP/$FILE" | grep -q '^[lh]'; then
    say "Refusing package: tarball contains link members."
    exit 1
  fi
  tar -xzf "$TMP/$FILE" -C "$TMP"
  for _f in diammany engine-core; do
    if [ ! -f "$TMP/diammany/$_f" ]; then
      say "Package is missing $_f — refusing to install."
      exit 1
    fi
  done

  USE_SUDO=""
  if [ -d "$BIN_DIR" ]; then
    if need_sudo "$BIN_DIR"; then USE_SUDO="sudo"; fi
  elif need_sudo "$(dirname "$BIN_DIR")"; then
    USE_SUDO="sudo"
  fi
  if [ "$USE_SUDO" = "sudo" ]; then
    $SUDO mkdir -p "$BIN_DIR"
  else
    mkdir -p "$BIN_DIR"
  fi
  if ! install_file "$TMP/diammany/diammany" "$BIN_DIR/diammany" 755 "$USE_SUDO" ||
     ! install_file "$TMP/diammany/engine-core" "$BIN_DIR/engine-core" 755 "$USE_SUDO"; then
    say "  Could not write to $BIN_DIR."
    say "  If 'diammany serve' is running, stop it (Ctrl+C) and re-run."
    exit 1
  fi
  if [ -f "$TMP/diammany/demo.gguf" ]; then
    install_file "$TMP/diammany/demo.gguf" "$BIN_DIR/demo.gguf" 644 "$USE_SUDO"
  fi
  # engine alias: never overwrite somebody else's program.
  if [ -L "$BIN_DIR/engine" ] && [ "$(readlink "$BIN_DIR/engine")" = "diammany" ]; then
    : # already ours
  elif [ -e "$BIN_DIR/engine" ] || [ -L "$BIN_DIR/engine" ]; then
    say "  Note: $BIN_DIR/engine already exists and is not ours — kept it."
    say "  (Use 'diammany' — the alias was not created.)"
  elif [ "$USE_SUDO" = "sudo" ]; then
    $SUDO ln -s diammany "$BIN_DIR/engine"
  else
    ln -s diammany "$BIN_DIR/engine"
  fi
  # Marker so uninstall (and humans) can tell how this was installed.
  printf 'method=tarball\nversion=%s\n' "$VERSION" > "$TMP/.diammany-install"
  install_file "$TMP/.diammany-install" "$BIN_DIR/.diammany-install" 644 "$USE_SUDO"

  # Completions + man page for this user (system tarball installs get
  # them under /usr/local/share instead).
  if [ "$SYSTEM" = "1" ]; then
    SHARE_DIR="/usr/local/share"
  else
    SHARE_DIR="$HOME/.local/share"
  fi
  install_extra() {
    # install_extra SRC DEST — best-effort, never fails the install.
    [ -f "$1" ] || return 0
    if [ "$USE_SUDO" = "sudo" ]; then
      $SUDO mkdir -p "$(dirname "$2")" 2>/dev/null || return 0
      install_file "$1" "$2" 644 sudo 2>/dev/null || true
    else
      mkdir -p "$(dirname "$2")" 2>/dev/null || return 0
      install_file "$1" "$2" 644 "" 2>/dev/null || true
    fi
  }
  install_extra "$TMP/diammany/completions/diammany.bash" \
    "$SHARE_DIR/bash-completion/completions/diammany"
  install_extra "$TMP/diammany/completions/_diammany" \
    "$SHARE_DIR/zsh/site-functions/_diammany"
  if [ "$SYSTEM" != "1" ]; then
    install_extra "$TMP/diammany/completions/diammany.fish" \
      "$HOME/.config/fish/completions/diammany.fish"
  else
    install_extra "$TMP/diammany/completions/diammany.fish" \
      "$SHARE_DIR/fish/vendor_completions.d/diammany.fish"
  fi
  install_extra "$TMP/diammany/man/diammany.1" \
    "$SHARE_DIR/man/man1/diammany.1"
fi

# ------------------------------------------------------------ smoke test
# A broken install must fail loudly, not print a tick. Check both
# programs exist, the version is the one we downloaded, and doctor runs.
if [ ! -x "$BIN_DIR/diammany" ] || [ ! -x "$BIN_DIR/engine-core" ]; then
  say "  Install incomplete: diammany/engine-core missing in $BIN_DIR."
  exit 1
fi
if ! VERSION_OUT="$("$BIN_DIR/diammany" version 2>&1)"; then
  say "  Installed program does not run: $VERSION_OUT"
  say "  (Wrong architecture or too-old glibc are the usual causes.)"
  exit 1
fi
case "$VERSION_OUT" in
  *"$VERSION"*) ;;
  *)
    say "  Installed version does not match the download:"
    say "    got: $VERSION_OUT (expected $VERSION)"
    exit 1
    ;;
esac
say "  ✓ Installed: $BIN_DIR/diammany  (alias: engine)"
say ""
if ! "$BIN_DIR/diammany" doctor; then
  say "  'diammany doctor' failed — the install is not healthy."
  exit 1
fi

# PATH advice: literal membership test, right rc file for the shell,
# single-quoted path so nothing in it can become shell code.
ON_PATH=0
_old_ifs="$IFS"; IFS=:
# shellcheck disable=SC2086 # splitting $PATH on : is the point here
for _p in $PATH; do
  if [ "$_p" = "$BIN_DIR" ]; then ON_PATH=1; fi
done
IFS="$_old_ifs"
if [ "$ON_PATH" != "1" ]; then
  SQ_BIN="$(printf '%s' "$BIN_DIR" | sed "s/'/'\\\\''/g")"
  say ""
  say "  One small step — add Diammany to your PATH:"
  case "$(basename "${SHELL:-sh}")" in
    zsh)
      say "    echo 'export PATH='\"'\"'$SQ_BIN'\"'\"':\$PATH' >> ~/.zshrc"
      say "    source ~/.zshrc"
      ;;
    fish)
      say "    fish_add_path '$SQ_BIN'"
      ;;
    *)
      say "    echo 'export PATH='\"'\"'$SQ_BIN'\"'\"':\$PATH' >> ~/.bashrc"
      say "    source ~/.bashrc"
      ;;
  esac
fi

say "  Next, three commands:"
say "    diammany models              see models + approx speed on YOUR pc"
say "    diammany pull smollm2-135m   download a small model (~92 MB)"
say "    diammany chat smollm2-135m   talk to it"
say ""
