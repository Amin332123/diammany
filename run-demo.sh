#!/bin/sh
# One-command demo. Works offline. Tiny built-in demo model
# (random weights - only proves Diammany runs on your machine).
set -eu
cd "$(dirname "$0")"
# The user-facing program is diammany; engine-core is its background
# brain. In a source checkout the shell is built to build/diammany.
if [ -x ./diammany ]; then
  BIN=./diammany
elif [ -x ./build/diammany ]; then
  BIN=./build/diammany
elif [ -x ./engine ]; then
  BIN=./engine
else
  echo "Diammany binary not found. See INSTALL.md." >&2
  exit 1
fi
"$BIN" doctor
"$BIN" --demo
echo ""
echo "Demo works. Now get a real model:"
echo "  $BIN models"
echo "  $BIN pull smollm2-135m"
echo "  $BIN chat smollm2-135m"
