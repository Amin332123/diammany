#!/bin/sh
# Talk to Diammany with curl. First download a model (one time) and start
# the server in another terminal:
#   diammany pull smollm2-135m
#   diammany serve smollm2-135m --port 8080
# Then run:  sh examples/curl_examples.sh
#
# --fail makes curl exit non-zero on HTTP errors (400/500/...), and
# set -e stops the script at the first failure, so a broken server can
# never look like success. --max-time stops a stuck server hanging us.
set -eu
LINK="${DIAMMANY_LINK:-http://127.0.0.1:8080}"
CURL="curl -fsS --max-time 120"

echo "== Is the server alive? =="
$CURL "$LINK/health"
echo
echo
echo "== Which model is loaded? =="
$CURL "$LINK/v1/models"
echo
echo
echo "== Ask a question (full answer at once) =="
$CURL "$LINK/v1/chat/completions" \
  -H 'Content-Type: application/json' \
  -d '{"messages":[{"role":"user","content":"What is the capital of France?"}],"max_tokens":64,"temperature":0}'
echo
echo
echo "== Ask with streaming (answer piece by piece) =="
$CURL -N "$LINK/v1/chat/completions" \
  -H 'Content-Type: application/json' \
  -d '{"messages":[{"role":"user","content":"Say hello in one short sentence."}],"max_tokens":32,"temperature":0,"stream":true}'
echo
echo "== Plain text completion (no chat format) =="
$CURL "$LINK/v1/completions" \
  -H 'Content-Type: application/json' \
  -d '{"prompt":"The capital of France is","max_tokens":16,"temperature":0}'
echo
echo "All examples worked."
