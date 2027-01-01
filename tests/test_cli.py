#!/usr/bin/env python3
"""CLI tests for the professional tool layer. Stdlib only.

Usage:
  python3 tests/test_cli.py [path-to-engine] [--real MODEL_ID]
                            [--real-file PATH_TO_MODEL.gguf]

Safety: the test ALWAYS runs in a fresh temp home (DIAMMANY_HOME, HOME
and XDG dirs all point inside it), so it can never touch the user's real
models or config. With --real, the model file is COPIED into the temp
store first (from --real-file, $DIAMMANY_TEST_MODEL_FILE, or a preset
$DIAMMANY_HOME store, read-only); `rm` then deletes only the copy, and
the test verifies the original file still exists afterwards.
The expected version is read from ../VERSION, never hardcoded.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Catalog id -> file name in the model store (shell/src/catalog.rs).
CATALOG_FILES = {
    "smollm2-135m": "SmolLM2-135M-Instruct-Q4_0.gguf",
    "smollm2-135m-q8": "SmolLM2-135M-Instruct-Q8_0.gguf",
    "smollm2-360m": "SmolLM2-360M-Instruct-Q4_0.gguf",
    "qwen2.5-0.5b": "Qwen2.5-0.5B-Instruct-Q4_0.gguf",
}

fails = 0
checks = 0
ENGINE = "./build/engine"
CWD = None


def check(cond, label, extra=""):
    global fails, checks
    checks += 1
    if cond:
        print(f"  ok: {label}")
    else:
        fails += 1
        print(f"  FAIL: {label} {extra}")


def run(env, *args, inp=None, timeout=60):
    return subprocess.run([ENGINE, *args], capture_output=True, text=True,
                          env=env, input=inp, timeout=timeout, cwd=CWD)


def expected_version():
    with open(os.path.join(REPO_ROOT, "VERSION")) as f:
        return f.read().strip()


def find_real_source(model_id, real_file):
    """Locate the real model file to COPY from. Never returns a path
    inside the temp store; the original is only ever read."""
    candidates = []
    if real_file:
        candidates.append(real_file)
    if os.environ.get("DIAMMANY_TEST_MODEL_FILE"):
        candidates.append(os.environ["DIAMMANY_TEST_MODEL_FILE"])
    preset = os.environ.get("DIAMMANY_HOME")
    if preset and model_id in CATALOG_FILES:
        candidates.append(os.path.join(preset, "models", CATALOG_FILES[model_id]))
    for c in candidates:
        if c and os.path.isfile(c):
            return os.path.abspath(c)
    return None


def main():
    global ENGINE, CWD
    ap = argparse.ArgumentParser(description="Diammany CLI tests")
    ap.add_argument("engine", nargs="?", default="./build/engine")
    ap.add_argument("--real", metavar="MODEL_ID",
                    help="also test with this catalog model (copied into "
                         "the temp store; your real store is never touched)")
    ap.add_argument("--real-file", metavar="PATH",
                    help="model .gguf file to copy in for --real")
    args = ap.parse_args()
    ENGINE = os.path.abspath(args.engine)
    real = args.real
    version = expected_version()

    with tempfile.TemporaryDirectory(prefix="diammany-cli-test-") as tmp:
        home = os.path.join(tmp, "home")
        store_home = os.path.join(tmp, "diammany-home")
        os.makedirs(home)
        CWD = home  # so ./models lookups cannot see the repo's files
        env = dict(os.environ)
        for var in ("OUR_ENGINE_HOME", "DIAMMANY_RELEASE_BASE"):
            env.pop(var, None)
        env.update(
            DIAMMANY_HOME=store_home,
            HOME=home,
            XDG_CONFIG_HOME=os.path.join(tmp, "xdg-config"),
            XDG_DATA_HOME=os.path.join(tmp, "xdg-data"),
            APPDATA=os.path.join(tmp, "appdata"),
            LOCALAPPDATA=os.path.join(tmp, "localappdata"),
            NO_COLOR="1",
            TERM="dumb",
        )

        real_source = None
        if real:
            real_source = find_real_source(real, args.real_file)
            if not real_source:
                print("FAIL: --real given but no model file found. Pass "
                      "--real-file PATH or set DIAMMANY_TEST_MODEL_FILE. "
                      "Refusing to run against your real model store.")
                sys.exit(1)
            dest_dir = os.path.join(store_home, "models")
            os.makedirs(dest_dir)
            dest = os.path.join(dest_dir, CATALOG_FILES.get(
                real, os.path.basename(real_source)))
            shutil.copyfile(real_source, dest)  # copy in; original untouched
            print(f"  copied {real} into temp store (original kept)")

        r = run(env, "version")
        check(r.returncode == 0 and version in r.stdout,
              f"version matches VERSION file ({version})", r.stdout + r.stderr)
        for flag in ("--version", "-V"):
            r = run(env, flag)
            check(r.returncode == 0 and version in r.stdout, f"{flag} alias")

        r = run(env)
        check(r.returncode == 0 and "doctor" in r.stdout
              and ("First time" in r.stdout or "ready" in r.stdout),
              "first-run friendly menu", r.stdout[:200])

        r = run(env, "--help")
        check(r.returncode == 0 and "models" in r.stdout and "serve" in r.stdout
              and "config" in r.stdout and "completions" in r.stdout,
              "--help lists config + completions")
        for cmd in ["doctor", "models", "pull", "list", "chat", "run",
                    "serve", "bench", "rm", "config", "completions"]:
            r = run(env, "help", cmd)
            check(r.returncode == 0 and len(r.stdout) > 30, f"help {cmd}")

        r = run(env, "doctor")
        check(r.returncode == 0 and "RAM" in r.stdout and "tier" in r.stdout.lower(),
              "doctor human output", r.stdout[:200])
        r = run(env, "doctor", "--json")
        try:
            d = json.loads(r.stdout)
            ok = d["logical_cores"] >= 1 and d["ram_total_mb"] > 0 \
                and "recommended_tier" in d
            detail = ""
        except (ValueError, KeyError, TypeError) as e:
            ok, detail = False, f"{type(e).__name__}: {e}"
        check(r.returncode == 0 and ok, "doctor --json parses", detail)

        r = run(env, "models")
        check(r.returncode == 0 and "smollm2-135m" in r.stdout and "tok/s" in r.stdout,
              "models table", r.stdout[:200])
        r = run(env, "models", "--json")
        try:
            d = json.loads(r.stdout)
            ms = d["models"]
            ok = (len(ms) >= 4 and d["memory_bandwidth_gb_s"] > 0
                  and all(m["approx_tok_s_max"] >= m["approx_tok_s_min"] > 0 for m in ms)
                  and all(m["licence"] == "Apache-2.0" for m in ms)
                  and ms[0]["approx_tok_s_min"] > ms[-1]["approx_tok_s_min"])
            detail = ""
        except (ValueError, KeyError, TypeError) as e:
            ok, detail = False, f"{type(e).__name__}: {e}"
        check(r.returncode == 0 and ok,
              "models --json: predictions sane, bigger=slower", detail)

        # config: show before init, init creates it in the temp home,
        # show after, init again is harmless.
        r = run(env, "config")
        check(r.returncode == 0 and "threads" in r.stdout
              and "not created yet" in r.stdout,
              "config show (not created yet)", r.stdout[:200])
        r = run(env, "config", "init")
        cfg_path = os.path.join(store_home, "config.toml")
        check(r.returncode == 0 and os.path.isfile(cfg_path),
              "config init creates file in DIAMMANY_HOME", r.stdout + r.stderr)
        r = run(env, "config")
        check(r.returncode == 0 and "not created yet" not in r.stdout
              and "port" in r.stdout, "config show after init")
        r = run(env, "config", "init")
        check(r.returncode == 0, "config init again is harmless")

        # completions for every shell, plus a bad shell name
        for shell_name in ("bash", "zsh", "fish", "powershell"):
            r = run(env, "completions", shell_name)
            check(r.returncode == 0 and "diammany" in r.stdout
                  and "doctor" in r.stdout,
                  f"completions {shell_name}", r.stdout[:120])
        r = run(env, "completions", "tcsh")
        check(r.returncode != 0, "completions unknown shell fails cleanly")

        if not real:
            r = run(env, "list")
            check(r.returncode == 0 and "No models yet" in r.stdout, "list empty")
            r = run(env, "ls")
            check(r.returncode == 0 and "No models yet" in r.stdout, "ls alias")

        r = run(env, "pull", "no-such-model")
        check(r.returncode != 0 and "diammany models" in r.stderr,
              "pull unknown model helpful error")

        if not real:
            r = run(env, "chat", "smollm2-135m", inp="")
            check(r.returncode != 0 and "diammany pull" in r.stderr,
                  "chat not-downloaded suggests pull (non-TTY)", r.stderr[:200])
            r = run(env, "rm", "smollm2-135m")
            check(r.returncode != 0, "rm missing model fails cleanly")

        # rm must refuse files outside our model folders (path safety)
        outside = os.path.join(tmp, "outside.gguf")
        with open(outside, "wb") as f:
            f.write(b"not a model")
        r = run(env, "rm", outside, "--yes")
        check(r.returncode != 0 and os.path.isfile(outside),
              "rm refuses file outside model store", r.stdout + r.stderr)

        r = run(env, "bogus-command")
        check(r.returncode != 0 and "--help" in r.stderr, "unknown command helpful")
        r = run(env, "doctro")
        check(r.returncode != 0 and "Did you mean" in r.stderr
              and "doctor" in r.stderr,
              "did-you-mean suggestion", r.stderr[:200])

        if real:
            r = run(env, "list")
            check(real in r.stdout, f"list shows {real}", r.stdout[:300])
            r = run(env, "run", real, "What is the capital of France?",
                    "-n", "32", timeout=180)
            check(r.returncode == 0 and "Paris" in r.stdout,
                  "run one-shot answers Paris", r.stdout[-300:])
            r = run(env, "chat", real,
                    inp="/help\n/clear\nWhat is the capital of France?\n"
                        "/stats\n/exit\n",
                    timeout=180)
            check(r.returncode == 0 and "Paris" in r.stdout
                  and "tok/s" in r.stdout,
                  "interactive chat + /help + /clear + /stats + /exit",
                  r.stdout[-400:])
            r = run(env, "bench", real, timeout=180)
            check(r.returncode == 0 and "Real (measured)" in r.stdout
                  and "Predicted" in r.stdout,
                  "bench predicted vs real", r.stdout[-400:])
            r = run(env, "rm", real, "--yes")
            check(r.returncode == 0 and "Deleted" in r.stdout,
                  "rm --yes deletes the temp copy")
            check(os.path.isfile(real_source),
                  "original model file still exists after rm (copy only)")
            r = run(env, "list")
            check("No models yet" in r.stdout, "list empty after rm")

    print(f"\n{checks} CLI checks, {fails} failures")
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
