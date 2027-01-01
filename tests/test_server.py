#!/usr/bin/env python3
"""Automated tests for the API server. Stdlib only.

Usage:
  python3 tests/test_server.py [path-to-engine-binary] [--real MODEL.gguf]
                               [--cwd DIR] [--start-timeout SECONDS]

Starts the server on an ephemeral port with the demo model, tests every
endpoint, streaming, concurrency, malformed/abusive requests and clean
shutdown. With --real, also checks a real model answers through the API.
Every wait has a deadline: a hung server fails the test, never hangs CI.
"""
import argparse
import http.client
import json
import os
import queue
import signal
import socket
import subprocess
import sys
import threading
import time
import urllib.request
import urllib.error

CHECKS = 0
FAILURES = 0
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def check(cond, label):
    global CHECKS, FAILURES
    CHECKS += 1
    if not cond:
        FAILURES += 1
        print(f"  FAIL: {label}")


def start_server(engine, model_args, cwd=None, start_timeout=60):
    """Start serve on port 0; return (proc, link). Hard deadline: the
    output is read in a thread and waited on with a timeout, so a server
    that prints partial output then hangs is killed, not waited on."""
    proc = subprocess.Popen(
        [engine, "serve", *model_args, "--port", "0", "--threads", "2"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
        cwd=cwd or REPO_ROOT,
    )
    lines_q = queue.Queue()

    def reader():
        try:
            for line in proc.stdout:
                lines_q.put(line)
        except ValueError:
            pass
        lines_q.put(None)  # EOF sentinel

    threading.Thread(target=reader, daemon=True).start()
    lines = []
    deadline = time.monotonic() + start_timeout
    link = None
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            proc.kill()
            proc.wait(timeout=10)
            raise RuntimeError(
                f"server did not print its link within {start_timeout}s:\n"
                + "".join(lines))
        try:
            line = lines_q.get(timeout=remaining)
        except queue.Empty:
            continue  # loop re-checks the deadline and kills
        if line is None:
            break  # server exited
        lines.append(line)
        if "Your link:" in line:
            link = line.split("Your link:")[1].strip()
            break
    if not link:
        proc.kill()
        proc.wait(timeout=10)
        raise RuntimeError("server did not start:\n" + "".join(lines))
    return proc, link


def stop_server(proc, label="server"):
    """SIGINT, wait with deadline, kill if it ignores us. Returns exit code
    or None if we had to kill it."""
    if proc.poll() is not None:
        return proc.returncode
    proc.send_signal(signal.SIGINT)
    try:
        return proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        print(f"  {label} ignored SIGINT for 10s; killing")
        proc.kill()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        return None


def request(link, method, path, body=None, raw=None, headers=None, timeout=30):
    url = link + path
    data = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
    req = urllib.request.Request(url, data=data, method=method,
                                 headers=headers or {"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.headers.get_content_type(), resp.read().decode()
    except urllib.error.HTTPError as e:
        return e.code, e.headers.get_content_type(), e.read().decode()


def raw_request(link, payload, timeout=10):
    """Send raw bytes, return the HTTP status code from the status line."""
    host, port = link.split("://")[1].split(":")
    with socket.create_connection((host, int(port)), timeout=timeout) as sock:
        sock.settimeout(timeout)
        sock.sendall(payload)
        data = b""
        while b"\r\n\r\n" not in data and len(data) < 65536:
            chunk = sock.recv(4096)
            if not chunk:
                break
            data += chunk
    first = data.split(b"\r\n", 1)[0].decode(errors="replace")
    parts = first.split()
    return int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else -1


def main():
    ap = argparse.ArgumentParser(description="Diammany API server tests")
    ap.add_argument("engine", nargs="?", default="./build/engine",
                    help="path to the diammany/engine binary")
    ap.add_argument("--real", metavar="MODEL.gguf",
                    help="also test this real model file")
    ap.add_argument("--cwd", default=None,
                    help="working directory for the server "
                         "(default: repo root, where demo.gguf lives)")
    ap.add_argument("--start-timeout", type=float, default=60,
                    help="seconds to wait for the server link (default 60)")
    args = ap.parse_args()
    engine, real_model = args.engine, args.real

    print("[test] server with demo model")
    proc, link = start_server(engine, ["--demo"], cwd=args.cwd,
                              start_timeout=args.start_timeout)
    try:
        status, ctype, body = request(link, "GET", "/health")
        check(status == 200, "health 200")
        health = json.loads(body)
        check(health["status"] == "ok" and "model" in health, "health body")

        status, _, body = request(link, "GET", "/v1/models")
        check(status == 200 and json.loads(body)["data"][0]["id"], "models list")

        status, ctype, body = request(link, "GET", "/")
        check(status == 200 and "text/html" in ctype and "Diammany" in body, "root page")

        status, _, body = request(link, "POST", "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "Hello"}],
            "max_tokens": 8, "temperature": 0})
        data = json.loads(body)
        check(status == 200, "chat 200")
        check(data["object"] == "chat.completion", "chat object type")
        check(data["choices"][0]["message"]["role"] == "assistant", "chat role")
        check(data["usage"]["completion_tokens"] > 0, "chat usage")
        check(data["usage"]["total_tokens"] ==
              data["usage"]["prompt_tokens"] + data["usage"]["completion_tokens"], "usage total")
        check(data["choices"][0]["finish_reason"] in ("stop", "length"), "finish_reason")

        # system + user + content-parts form
        status, _, body = request(link, "POST", "/v1/chat/completions", {
            "messages": [{"role": "system", "content": "Be brief."},
                         {"role": "user", "content": [{"type": "text", "text": "Hi"}]}],
            "max_tokens": 4, "temperature": 0})
        check(status == 200, "chat system+parts 200")

        status, _, body = request(link, "POST", "/v1/completions", {
            "prompt": "Hello", "max_tokens": 8, "temperature": 0})
        data = json.loads(body)
        check(status == 200 and data["object"] == "text_completion", "completions 200")
        check("text" in data["choices"][0], "completions text field")

        # streaming
        status, ctype, body = request(link, "POST", "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "Hello"}],
            "max_tokens": 8, "temperature": 0, "stream": True})
        check(status == 200 and "text/event-stream" in ctype, "stream content type")
        chunks = [l[6:] for l in body.splitlines() if l.startswith("data: ")]
        check(chunks and chunks[-1] == "[DONE]", "stream ends with [DONE]")
        pieces = []
        finish = None
        for c in chunks[:-1]:
            parsed = json.loads(c)
            check(parsed["object"] == "chat.completion.chunk", "chunk object type")
            pieces.append(parsed["choices"][0]["delta"].get("content", ""))
            finish = parsed["choices"][0]["finish_reason"] or finish
        check(len(pieces) >= 2, "stream has multiple chunks")
        check(finish in ("stop", "length"), "stream finish_reason")

        # errors: clean JSON, right status, server stays alive
        cases = [
            ("POST", "/v1/chat/completions", None, b"not json", 400, "bad JSON"),
            ("POST", "/v1/chat/completions", {}, None, 400, "missing messages"),
            ("POST", "/v1/chat/completions", {"messages": []}, None, 400, "empty messages"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "robot", "content": "hi"}]}, None, 400, "bad role"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user"}]}, None, 400, "missing content"),
            ("POST", "/v1/completions", {}, None, 400, "missing prompt"),
            ("POST", "/v1/completions", {"prompt": ""}, None, 400, "empty prompt"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user", "content": "hi"}], "temperature": 99},
             None, 400, "temperature out of range"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user", "content": "hi"}], "max_tokens": -5},
             None, 400, "negative max_tokens"),
            ("GET", "/nope", None, None, 404, "unknown route"),
            ("GET", "/v1/chat/completions", None, None, 405, "wrong method"),
            ("DELETE", "/health", None, None, 405, "wrong method health"),
            ("PUT", "/v1/completions", {"prompt": "hi"}, None, 405, "PUT completions 405"),
            ("POST", "/health", {}, None, 405, "POST health 405"),
            ("POST", "/v1/models", {}, None, 405, "POST models 405"),
            ("GET", "/v1/embeddings", None, None, 404, "embeddings not offered (404)"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user", "content": "hi"}], "max_tokens": 0},
             None, 400, "max_tokens zero"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user", "content": "hi"}], "max_tokens": 100001},
             None, 400, "max_tokens above validation bound"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user", "content": "hi"}], "temperature": -0.1},
             None, 400, "temperature below range"),
            ("POST", "/v1/chat/completions",
             {"messages": [{"role": "user", "content": "hi"}], "temperature": 2.1},
             None, 400, "temperature above range"),
        ]
        for method, path, body_obj, raw, want, label in cases:
            status, _, body = request(link, method, path, body_obj, raw=raw)
            check(status == want, f"{label}: status {status} != {want}")
            check("error" in json.loads(body), f"{label}: JSON error body")

        # oversized body -> 413 (headers only, server must not wait for body)
        host = link.split("://")[1]
        conn = http.client.HTTPConnection(host, timeout=10)
        conn.putrequest("POST", "/v1/chat/completions")
        conn.putheader("Content-Type", "application/json")
        conn.putheader("Content-Length", str(10 * 1024 * 1024))
        conn.endheaders()
        resp = conn.getresponse()
        check(resp.status == 413, f"oversized body 413 (got {resp.status})")
        resp.read()
        conn.close()

        # query strings are ignored for routing (OpenAI clients add them)
        for path in ["/health?probe=1", "/v1/models?limit=1"]:
            status, _, _ = request(link, "GET", path)
            check(status == 200, f"query string route {path} -> {status}")
        status, _, _ = request(link, "POST", "/v1/chat/completions?x=1", {
            "messages": [{"role": "user", "content": "Hello"}],
            "max_tokens": 4, "temperature": 0})
        check(status == 200, f"query string chat -> {status}")

        # temperature boundary 2.0 is accepted
        status, _, _ = request(link, "POST", "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "Hello"}],
            "max_tokens": 2, "temperature": 2.0, "seed": 3})
        check(status == 200, f"temperature 2.0 boundary -> {status}")

        # completions streaming (text chunks, [DONE] at the end)
        status, ctype, body = request(link, "POST", "/v1/completions", {
            "prompt": "Hello", "max_tokens": 8, "temperature": 0, "stream": True})
        chunks = [l[6:] for l in body.splitlines() if l.startswith("data: ")]
        check(status == 200 and "text/event-stream" in ctype
              and chunks and chunks[-1] == "[DONE]",
              "completions streaming ends with [DONE]")
        if len(chunks) > 1:
            first = json.loads(chunks[0])
            check("text" in first["choices"][0], "completions stream chunk has text")

        # raw-socket abuse: oversized headers -> 431, chunked -> 411,
        # HEAD on a GET route -> 405. Server must stay alive after each.
        host_hdr = link.split("://")[1]
        big = ("GET /health HTTP/1.1\r\nHost: " + host_hdr +
               "\r\nX-Pad: " + "a" * 20000 + "\r\n\r\n").encode()
        check(raw_request(link, big) == 431, "oversized headers 431")
        chunked = ("POST /v1/chat/completions HTTP/1.1\r\nHost: " + host_hdr +
                   "\r\nContent-Type: application/json"
                   "\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n").encode()
        check(raw_request(link, chunked) == 411, "chunked body 411")
        head = ("HEAD /health HTTP/1.1\r\nHost: " + host_hdr + "\r\n\r\n").encode()
        check(raw_request(link, head) == 405, "HEAD /health 405")

        # slowloris-style partial headers must not block other clients
        host, port = host_hdr.split(":")
        partial = socket.create_connection((host, int(port)), timeout=10)
        try:
            partial.sendall(b"GET /health HTTP/1.1\r\nHost: x")  # never finished
            status, _, _ = request(link, "GET", "/health", timeout=10)
            check(status == 200, "health answers while partial request held open")
        finally:
            partial.close()

        # oversized prompt (past context): clean JSON error, server alive
        status, _, body = request(link, "POST", "/v1/completions", {
            "prompt": "word " * 4000, "max_tokens": 4, "temperature": 0})
        check(status in (400, 500) and "error" in json.loads(body),
              f"oversized prompt clean error (got {status})")
        status, _, _ = request(link, "GET", "/health")
        check(status == 200, "server alive after oversized prompt")

        # stream client disconnects mid-generation: server stays usable
        conn = http.client.HTTPConnection(host_hdr, timeout=10)
        conn.request("POST", "/v1/chat/completions",
                     body=json.dumps({"messages": [{"role": "user",
                                                     "content": "Hello"}],
                                      "max_tokens": 256, "temperature": 0,
                                      "stream": True}),
                     headers={"Content-Type": "application/json"})
        resp = conn.getresponse()
        check(resp.status == 200, "stream starts before disconnect")
        resp.read(64)
        conn.close()  # walk away mid-stream
        status, _, _ = request(link, "GET", "/health", timeout=10)
        check(status == 200, "health after stream disconnect")
        status, _, _ = request(link, "POST", "/v1/chat/completions", {
            "messages": [{"role": "user", "content": "Hello"}],
            "max_tokens": 4, "temperature": 0})
        check(status == 200, "chat works after stream disconnect")

        # max_tokens cap: ask for a million, get at most the cap
        status, _, body = request(link, "POST", "/v1/completions", {
            "prompt": "Hello", "max_tokens": 100000, "temperature": 0})
        capped = json.loads(body)
        check(status == 200 and capped["usage"]["completion_tokens"] <= 1024,
              "max_tokens capped at 1024")
        check(capped["choices"][0]["finish_reason"] in ("stop", "length"),
              "capped request finish_reason sane")
        # Note: if the demo model emits EOS early this cannot prove the cap
        # alone; the 100001 -> 400 case above proves the validation bound,
        # and MAX_TOKENS_CAP=1024 is enforced in server.rs parse step.

        # concurrent requests queue safely; health answers during generation
        results = []
        def ask(i):
            s, _, b = request(link, "POST", "/v1/chat/completions", {
                "messages": [{"role": "user", "content": f"Hello {i}"}],
                "max_tokens": 16, "temperature": 0})
            results.append(s)
        threads = [threading.Thread(target=ask, args=(i,)) for i in range(6)]
        for t in threads: t.start()
        status, _, _ = request(link, "GET", "/health", timeout=10)
        check(status == 200, "health during concurrent generation")
        for t in threads: t.join(timeout=60)
        check(not any(t.is_alive() for t in threads),
              "concurrent requests all finished (no hang)")
        check(results == [200] * 6, f"6 concurrent requests all 200 (got {results})")

        # deterministic with temperature 0 + fixed seed
        answers = []
        for _ in range(2):
            _, _, body = request(link, "POST", "/v1/chat/completions", {
                "messages": [{"role": "user", "content": "Hello"}],
                "max_tokens": 12, "temperature": 0, "seed": 7})
            answers.append(json.loads(body)["choices"][0]["message"]["content"])
        check(answers[0] == answers[1], "deterministic greedy answers")

        # same seed + temperature > 0 is reproducible too
        answers = []
        for _ in range(2):
            _, _, body = request(link, "POST", "/v1/chat/completions", {
                "messages": [{"role": "user", "content": "Hello"}],
                "max_tokens": 12, "temperature": 0.8, "seed": 7})
            answers.append(json.loads(body)["choices"][0]["message"]["content"])
        check(answers[0] == answers[1], "seeded temperature answers reproducible")
    finally:
        code = stop_server(proc)
        check(code == 0, f"clean Ctrl+C shutdown (exit {code})")

    if real_model:
        print("[test] server with real model:", real_model)
        proc, link = start_server(engine, ["-m", os.path.abspath(real_model)],
                                  cwd=args.cwd, start_timeout=args.start_timeout)
        try:
            status, _, body = request(link, "POST", "/v1/chat/completions", {
                "messages": [{"role": "user", "content": "What is the capital of France?"}],
                "max_tokens": 24, "temperature": 0}, timeout=120)
            answer = json.loads(body)["choices"][0]["message"]["content"]
            print("  real answer:", answer)
            check(status == 200 and "Paris" in answer, "real model answers Paris via API")
        finally:
            code = stop_server(proc, label="real-model server")
            check(code == 0, f"real-model clean shutdown (exit {code})")

    print(f"\n{CHECKS} checks, {FAILURES} failures")
    return 1 if FAILURES else 0


if __name__ == "__main__":
    sys.exit(main())
