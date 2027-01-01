#!/usr/bin/env python3
"""Talk to Diammany from Python. No installs needed (standard library only).

First download a model (one time) and start the server in another terminal:
    diammany pull smollm2-135m
    diammany serve smollm2-135m --port 8080

Then run this file:
    python3 examples/python_client.py

The server gives you a link (http://127.0.0.1:8080). Python sends questions
to that link, like it would send to OpenAI - but private and offline.
This is an OpenAI-style subset: messages, max_tokens, temperature, seed
and stream are supported (see README.md "API" for what is not).
"""
import json
import sys
import urllib.error
import urllib.request

LINK = "http://127.0.0.1:8080"  # the link the server printed
TIMEOUT = 120  # seconds; weak PCs can be slow, but never wait forever


def _post(body):
    request = urllib.request.Request(
        LINK + "/v1/chat/completions",
        data=json.dumps(body).encode(),
        headers={"Content-Type": "application/json"},
    )
    return urllib.request.urlopen(request, timeout=TIMEOUT)


def ask(question, max_tokens=128):
    """Send one question, get the full answer as text."""
    with _post({
        "messages": [{"role": "user", "content": question}],
        "max_tokens": max_tokens,   # max word-pieces to write
        "temperature": 0.7,         # 0 = always same answer, higher = more creative
    }) as response:
        data = json.load(response)
    return data["choices"][0]["message"]["content"]


def ask_streaming(question, max_tokens=128):
    """Send one question, print the answer word by word as it is written."""
    with _post({
        "messages": [{"role": "user", "content": question}],
        "max_tokens": max_tokens,
        "temperature": 0.7,
        "stream": True,             # <-- answer arrives piece by piece
    }) as response:
        for line in response:
            line = line.decode().strip()
            if not line.startswith("data:"):
                continue
            payload = line[len("data:"):].strip()
            if payload == "[DONE]":
                break
            try:
                chunk = json.loads(payload)
                piece = chunk["choices"][0]["delta"].get("content", "")
            except (ValueError, KeyError, IndexError, TypeError):
                print("\n[skipped a broken piece from the server]",
                      file=sys.stderr)
                continue
            print(piece, end="", flush=True)
    print()


if __name__ == "__main__":
    question = " ".join(sys.argv[1:]) or "What is the capital of France?"
    try:
        print("Question:", question)
        print("Answer (streaming): ", end="")
        ask_streaming(question)
        # The non-streaming form does the same in one piece:
        #   print(ask(question))
    except urllib.error.HTTPError as e:
        # The server IS running, but it refused the request. Show why.
        print(f"\nThe server answered with an error (HTTP {e.code}):")
        print(e.read().decode(errors="replace"))
        sys.exit(1)
    except (urllib.error.URLError, TimeoutError) as e:
        print("\nCannot reach the server at", LINK, f"({e})")
        print("Start it first:")
        print("  diammany pull smollm2-135m")
        print("  diammany serve smollm2-135m --port 8080")
        sys.exit(1)
