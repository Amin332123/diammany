#!/bin/sh
# Download a real small model. One time only. After this, everything is offline.
#
# Model: SmolLM2-135M-Instruct, Q4_0 quantization, about 92 MB.
# Licence: Apache-2.0 (free to use, also commercially, keep the licence note).
# Source: https://huggingface.co/bartowski/SmolLM2-135M-Instruct-GGUF
# Original model by HuggingFaceTB: https://huggingface.co/HuggingFaceTB/SmolLM2-135M-Instruct
#
# The download is resumed if interrupted and verified (exact size +
# SHA256, pinned below and in shell/src/catalog.rs) before use. A
# corrupt existing file is detected and re-downloaded, never trusted.
# Prefer `diammany pull smollm2-135m` when Diammany is installed; this
# script exists for a bare source checkout.
set -eu
cd "$(dirname "$0")"
mkdir -p models
FILE="models/SmolLM2-135M-Instruct-Q4_0.gguf"
URL="https://huggingface.co/bartowski/SmolLM2-135M-Instruct-GGUF/resolve/main/SmolLM2-135M-Instruct-Q4_0.gguf"
EXPECTED_SIZE=91893088
EXPECTED_SHA256="bcc3af2849ad6095af57e9b5cd43775256efdc66e306acb529172f92d0c04b03"

file_size() {
  # Portable byte size (stat flags differ between GNU and BSD).
  wc -c < "$1" | tr -d ' '
}
sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    echo "Need sha256sum (or shasum) to verify the download safely." >&2
    return 1
  fi
}
verify() {
  # verify PATH — exact size and SHA256 must both match.
  [ -f "$1" ] || return 1
  [ "$(file_size "$1")" = "$EXPECTED_SIZE" ] || return 1
  [ "$(sha256_of "$1")" = "$EXPECTED_SHA256" ]
}

if [ -f "$FILE" ]; then
  if verify "$FILE"; then
    echo "Model already downloaded and verified: $FILE"
  else
    echo "Existing $FILE is incomplete or corrupt — downloading again."
    mv "$FILE" "$FILE.bad"
    echo "(Kept the bad copy as $FILE.bad; delete it when you like.)"
  fi
fi

if [ ! -f "$FILE" ]; then
  PART="$FILE.part"
  # A .part larger than the real file can never become valid by resuming.
  if [ -f "$PART" ] && [ "$(file_size "$PART")" -gt "$EXPECTED_SIZE" ]; then
    echo "Removing oversized partial download $PART."
    rm -f "$PART"
  fi
  echo "Downloading SmolLM2-135M-Instruct Q4_0 (about 92 MB)..."
  echo "(Safe to stop and re-run: the download resumes.)"
  if command -v curl >/dev/null 2>&1; then
    # https only, no redirect downgrade; -C - resumes the .part file.
    curl -L --fail --proto '=https' --proto-redir '=https' --tlsv1.2 \
      --connect-timeout 15 --retry 2 -C - -o "$PART" "$URL"
  elif command -v wget >/dev/null 2>&1; then
    wget --https-only --timeout=30 --tries=2 -c -O "$PART" "$URL"
  else
    echo "Need curl or wget first:  sudo apt install curl" >&2
    exit 1
  fi
  if ! verify "$PART"; then
    echo "Downloaded file does not match the expected size/SHA256." >&2
    echo "Refusing to use it. Deleting the bad partial file; re-run to retry." >&2
    rm -f "$PART"
    exit 1
  fi
  mv "$PART" "$FILE"
  echo "Done and verified: $FILE"
fi
echo ""
echo "Now ask it something:"
echo "  ./diammany run $FILE \"What is the capital of France?\""
echo "  ./diammany chat $FILE"
echo ""
echo "Or start the server and get a link (Python/apps send questions to it):"
echo "  ./diammany serve $FILE --port 8080"
echo "  python3 examples/python_client.py"
