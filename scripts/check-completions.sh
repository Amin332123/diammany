#!/bin/sh
# Verify completions/* and man/diammany.1 cover every CLI command.
#
# The command list is read from shell/src/main.rs (the `known` array in
# the unknown-command handler), so adding a command there without
# updating completions/man fails this check instead of drifting.
# Run by CI; also runnable by hand: scripts/check-completions.sh
set -eu
cd "$(dirname "$0")/.."

COMMANDS="$(sed -n '/let known = \[/,/\];/p' shell/src/main.rs |
  tr -d '\n' | sed 's/.*\[//; s/\].*//' | tr ',' ' ' | tr -d '"')"
if [ -z "$COMMANDS" ]; then
  echo "ERROR: could not read the command list from shell/src/main.rs" >&2
  exit 1
fi
echo "CLI commands: $COMMANDS"

FAIL=0
for cmd in $COMMANDS; do
  for f in completions/diammany.bash completions/_diammany \
           completions/diammany.fish completions/diammany.ps1 \
           man/diammany.1; do
    if ! grep -qw "$cmd" "$f"; then
      echo "MISSING: command '$cmd' not found in $f" >&2
      FAIL=1
    fi
  done
done
# config's only subcommand must be completed too.
for f in completions/diammany.bash completions/_diammany \
         completions/diammany.fish completions/diammany.ps1; do
  if ! grep -qw "init" "$f"; then
    echo "MISSING: 'config init' not found in $f" >&2
    FAIL=1
  fi
done
if [ "$FAIL" = "1" ]; then
  echo "Completions/man are out of sync with shell/src/main.rs." >&2
  exit 1
fi
echo "Completions and man page cover all commands."
