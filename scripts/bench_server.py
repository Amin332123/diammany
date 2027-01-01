#!/usr/bin/env python3
"""Benchmark: API server vs direct CLI, same model/settings. Stdlib only.

Usage: python3 scripts/bench_server.py MODEL.gguf [diammany-binary]
Measures time-to-first-token (streaming), total tok/s, and server RAM.
Run under `taskset -c 0,1` for the constrained old-PC numbers.
"""
import argparse
import json
import os
import queue
import subprocess
import sys
import threading
import time
import urllib.request

PROMPT = "What is the capital of France?"
MAX_TOKENS = 64
STARTUP_TIMEOUT = 120  # seconds to wait for the server's "Your link:" line


def find_binary(given):
    if given:
        return given
    for cand in ("./build/diammany", "./diammany", "./build/engine"):
        if os.path.isfile(cand) and os.access(cand, os.X_OK):
            return cand
    return None


def rss_mb(pid):
    total = 0
    # Sum RSS of pid + its children (Rust shell + C++ worker).
    pids = [pid]
    try:
        children = subprocess.check_output(
            ["pgrep", "-P", str(pid)], text=True).split()
        pids += [int(c) for c in children]
    except Exception:
        pass
    for p in pids:
        try:
            with open(f"/proc/{p}/status") as f:
                for line in f:
                    if line.startswith("VmRSS:"):
                        total += int(line.split()[1]) / 1024.0
        except Exception:
            pass
    return total


def cli_run(engine, model):
    start = time.time()
    out = subprocess.run(
        [engine, "-m", model, "--chat", "-p", PROMPT, "-n", str(MAX_TOKENS),
         "--threads", "2", "--stats"],
        capture_output=True, text=True, timeout=300)
    elapsed = time.time() - start
    if out.returncode != 0:
        raise RuntimeError(
            f"CLI run failed (exit {out.returncode}):\n{out.stdout[-500:]}\n{out.stderr[-500:]}")
    stats = [l for l in out.stdout.splitlines() if l.startswith("[stats]")]
    return elapsed, stats[0] if stats else out.stdout[-200:]


def wait_for_link(proc, timeout=STARTUP_TIMEOUT):
    """Read server output until 'Your link:' appears, with a timeout.

    Returns (link, drain_thread). Raises RuntimeError if the server
    exits first or never prints the link.
    """
    lines = queue.Queue()

    def reader():
        try:
            for line in proc.stdout:
                lines.put(line)
        except Exception:
            pass
        lines.put(None)  # EOF sentinel

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()
    seen = []
    deadline = time.time() + timeout
    while True:
        remaining = deadline - time.time()
        if remaining <= 0:
            raise RuntimeError(
                f"server did not print 'Your link:' within {timeout}s.\n"
                + "".join(seen[-20:]))
        try:
            line = lines.get(timeout=min(remaining, 1.0))
        except queue.Empty:
            if proc.poll() is not None:
                raise RuntimeError(
                    f"server exited (code {proc.returncode}) before printing "
                    f"its link.\n" + "".join(seen[-20:]))
            continue
        if line is None:
            raise RuntimeError(
                f"server closed its output (exit {proc.poll()}) before "
                f"printing its link.\n" + "".join(seen[-20:]))
        seen.append(line)
        if "Your link:" in line:
            link = line.split("Your link:", 1)[1].strip()
            if not link:
                raise RuntimeError(f"server printed an empty link: {line!r}")
            # Keep draining so the server never blocks on a full pipe.
            threading.Thread(
                target=lambda: [None for _ in iter(lines.get, None)],
                daemon=True).start()
            return link


def stop_server(proc):
    if proc.poll() is not None:
        return
    proc.terminate()
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        proc.kill()
        try:
            proc.wait(timeout=10)
        except subprocess.TimeoutExpired:
            print("WARNING: server process would not die after SIGKILL",
                  file=sys.stderr)


def server_run(engine, model):
    proc = subprocess.Popen(
        [engine, "serve", "-m", model, "--port", "0", "--threads", "2"],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    try:
        link = wait_for_link(proc)
        body = json.dumps({
            "messages": [{"role": "user", "content": PROMPT}],
            "max_tokens": MAX_TOKENS, "temperature": 0, "stream": True,
        }).encode()
        # Warm request first (model already loaded; this fills caches).
        req = urllib.request.Request(link + "/v1/chat/completions", data=body,
                                     headers={"Content-Type": "application/json"})
        with urllib.request.urlopen(req, timeout=300) as resp:
            resp.read()
        # Measured request.
        req = urllib.request.Request(link + "/v1/chat/completions", data=body,
                                     headers={"Content-Type": "application/json"})
        start = time.time()
        first_token_at = None
        tokens = 0
        with urllib.request.urlopen(req, timeout=300) as resp:
            for raw in resp:
                line = raw.decode(errors="replace").strip()
                if not line.startswith("data: ") or line == "data: [DONE]":
                    continue
                try:
                    chunk = json.loads(line[6:])
                except json.JSONDecodeError:
                    continue
                choices = chunk.get("choices") or []
                if not choices:
                    continue  # usage/keepalive chunk with no choices
                delta = choices[0].get("delta") or {}
                if delta.get("content"):
                    if first_token_at is None:
                        first_token_at = time.time()
                    tokens += 1
        total = time.time() - start
        if first_token_at is None or tokens == 0:
            raise RuntimeError("server streamed no content tokens; "
                               "cannot measure time-to-first-token")
        ram = rss_mb(proc.pid)
        return first_token_at - start, total, tokens, ram
    finally:
        stop_server(proc)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Benchmark the Diammany API server vs the direct CLI.")
    parser.add_argument("model", help="path to a .gguf model file")
    parser.add_argument("engine", nargs="?", default=None,
                        help="diammany binary (default: ./build/diammany)")
    args = parser.parse_args(argv)

    engine = find_binary(args.engine)
    if not engine or not (os.path.isfile(engine) and os.access(engine, os.X_OK)):
        parser.error(
            f"diammany binary not found/executable: {args.engine or './build/diammany'} "
            "(build it first, or pass its path)")
    if not os.path.isfile(args.model):
        parser.error(f"model file not found: {args.model}")

    print(f"model={args.model} engine={engine} prompt={PROMPT!r} "
          f"max_tokens={MAX_TOKENS} threads=2")
    try:
        elapsed, stats = cli_run(engine, args.model)
        print(f"CLI    total {elapsed:.2f}s (includes model load)")
        print(f"       {stats}")
        ttft, total, tokens, ram = server_run(engine, args.model)
    except (RuntimeError, subprocess.TimeoutExpired, OSError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    rate = tokens / total if total > 0 else 0.0
    print(f"SERVER time-to-first-token {ttft*1000:.0f} ms | total {total:.2f}s | "
          f"{tokens} streamed pieces | {rate:.1f} tok/s end-to-end | RAM {ram:.0f} MB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
