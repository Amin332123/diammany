#!/usr/bin/env python3
"""Internal tool (Python is never shipped in the runtime).

Writes GGUF files from scratch (our own writer, for tests/demo) and a NumPy
reference implementation of the transformer to check the C++ engine against.

Outputs:
  tests/fixtures/tiny.gguf          tiny known-weights model (F32)
  tests/fixtures/tiny_expected.json reference logits + greedy tokens
  demo.gguf                         tiny demo model embedded in the binary

Usage:
  python3 tools/make_fixtures.py           regenerate the three outputs
  python3 tools/make_fixtures.py --check   verify committed outputs match
                                           what this script would write
                                           (writes nothing; exit 1 on drift)

Needs NumPy (internal tool only; pinning is loose because the outputs
are committed and --check catches drift). Known limits: the reference
forward recomputes the full sequence per greedy step, O(n^2) - fine at
this tiny size; bos=0/eos=255 in the byte vocab double as ordinary byte
tokens, so this fixture does not test add_bos/special-token handling
(the real-model round-trip in test_main.cpp covers that).
All outputs are built in memory first, then written via temp file +
rename, so an interrupted run cannot leave a half-updated fixture pair.
"""
import argparse
import json
import os
import struct
import sys

import numpy as np

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def gguf_string(s: str) -> bytes:
    b = s.encode("utf-8")
    return struct.pack("<Q", len(b)) + b


# metadata value types
U8, I8, U16, I16, U32, I32, F32, BOOL, STRING, ARRAY, U64, I64, F64 = range(13)


def meta_value(vtype, value) -> bytes:
    if vtype == U32:
        return struct.pack("<I", value)
    if vtype == I32:
        return struct.pack("<i", value)
    if vtype == F32:
        return struct.pack("<f", value)
    if vtype == BOOL:
        return struct.pack("<B", 1 if value else 0)
    if vtype == STRING:
        return gguf_string(value)
    if vtype == ARRAY:
        elem_type, items = value
        out = struct.pack("<IQ", elem_type, len(items))
        for it in items:
            out += meta_value(elem_type, it)
        return out
    raise ValueError(f"unsupported metadata value type {vtype} "
                     f"(supported: U32, I32, F32, BOOL, STRING, ARRAY)")


def gguf_bytes(metadata, tensors, alignment=32):
    """Build a GGUF file in memory. metadata: list of (key, vtype, value).
    tensors: list of (name, dims, f32 array); dims in GGUF order
    [cols, rows]; array shape must be (rows, cols) row-major, or 1-D
    with dims [n]. Shapes are validated: a mismatch is an error here,
    not a silently corrupt fixture."""
    if alignment <= 0 or alignment & (alignment - 1):
        raise ValueError(f"alignment must be a power of two, got {alignment}")
    header = b"GGUF" + struct.pack("<IQQ", 3, len(tensors), len(metadata))
    for key, vtype, value in metadata:
        header += gguf_string(key) + struct.pack("<I", vtype) + meta_value(vtype, value)
    offset = 0
    infos = b""
    blobs = []
    seen = set()
    for name, dims, arr in tensors:
        if name in seen:
            raise ValueError(f"duplicate tensor name {name!r}")
        seen.add(name)
        arr = np.asarray(arr, dtype=np.float32)
        want_shape = tuple(reversed(dims)) if len(dims) > 1 else tuple(dims)
        if arr.shape != want_shape:
            raise ValueError(
                f"tensor {name!r}: dims {dims} need array shape "
                f"{want_shape}, got {arr.shape}")
        if any(d <= 0 for d in dims):
            raise ValueError(f"tensor {name!r}: dims must be positive, got {dims}")
        data = np.ascontiguousarray(arr).tobytes()
        infos += gguf_string(name) + struct.pack("<I", len(dims))
        for d in dims:
            infos += struct.pack("<Q", d)
        infos += struct.pack("<IQ", 0, offset)  # type F32
        blobs.append(data)
        offset += len(data)
        pad = (-offset) % alignment
        if pad:
            blobs.append(b"\x00" * pad)
            offset += pad
    head = header + infos
    head += b"\x00" * ((-len(head)) % alignment)
    return head + b"".join(blobs)


def write_atomic(path, data: bytes):
    """Write via a temp file in the same folder, then rename, so readers
    never see a half-written file."""
    tmp = path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, path)


def write_gguf(path, metadata, tensors, alignment=32):
    write_atomic(path, gguf_bytes(metadata, tensors, alignment))


def byte_alphabet():
    printable = set(range(ord("!"), ord("~") + 1)) | set(range(0xA1, 0xAD)) | set(range(0xAE, 0x100))
    nxt = 256
    out = []
    for b in range(256):
        if b in printable:
            out.append(chr(b))
        else:
            out.append(chr(nxt))
            nxt += 1
    return out


class TinyModel:
    def __init__(self, seed=13):
        rng = np.random.default_rng(seed)
        self.emb, self.layers, self.ff = 64, 2, 128
        self.heads, self.kv_heads, self.vocab = 4, 2, 256
        self.head_dim = self.emb // self.heads
        s = 0.08
        w = lambda *shape: (rng.standard_normal(shape) * s).astype(np.float32)
        self.tok_embd = w(self.vocab, self.emb)
        self.output_norm = (1 + rng.standard_normal(self.emb) * 0.05).astype(np.float32)
        self.L = []
        for _ in range(self.layers):
            self.L.append(dict(
                attn_norm=(1 + rng.standard_normal(self.emb) * 0.05).astype(np.float32),
                wq=w(self.heads * self.head_dim, self.emb),
                wk=w(self.kv_heads * self.head_dim, self.emb),
                wv=w(self.kv_heads * self.head_dim, self.emb),
                wo=w(self.emb, self.heads * self.head_dim),
                ffn_norm=(1 + rng.standard_normal(self.emb) * 0.05).astype(np.float32),
                wgate=w(self.ff, self.emb),
                wup=w(self.ff, self.emb),
                wdown=w(self.emb, self.ff),
            ))

    def tensors(self):
        t = [("token_embd.weight", [self.emb, self.vocab], self.tok_embd)]
        for i, L in enumerate(self.L):
            b = f"blk.{i}."
            t += [
                (b + "attn_norm.weight", [self.emb], L["attn_norm"]),
                (b + "attn_q.weight", [self.emb, self.heads * self.head_dim], L["wq"]),
                (b + "attn_k.weight", [self.emb, self.kv_heads * self.head_dim], L["wk"]),
                (b + "attn_v.weight", [self.emb, self.kv_heads * self.head_dim], L["wv"]),
                (b + "attn_output.weight", [self.heads * self.head_dim, self.emb], L["wo"]),
                (b + "ffn_norm.weight", [self.emb], L["ffn_norm"]),
                (b + "ffn_gate.weight", [self.emb, self.ff], L["wgate"]),
                (b + "ffn_up.weight", [self.emb, self.ff], L["wup"]),
                (b + "ffn_down.weight", [self.ff, self.emb], L["wdown"]),
            ]
        t.append(("output_norm.weight", [self.emb], self.output_norm))
        # no output.weight: tied embeddings, tests that path
        return t

    def metadata(self, name):
        return [
            ("general.architecture", STRING, "llama"),
            ("general.name", STRING, name),
            ("general.alignment", U32, 32),
            ("llama.context_length", U32, 512),
            ("llama.embedding_length", U32, self.emb),
            ("llama.block_count", U32, self.layers),
            ("llama.feed_forward_length", U32, self.ff),
            ("llama.attention.head_count", U32, self.heads),
            ("llama.attention.head_count_kv", U32, self.kv_heads),
            ("llama.attention.layer_norm_rms_epsilon", F32, 1e-5),
            ("llama.rope.freq_base", F32, 10000.0),
            ("tokenizer.ggml.model", STRING, "gpt2"),
            ("tokenizer.ggml.tokens", ARRAY, (STRING, byte_alphabet())),
            ("tokenizer.ggml.merges", ARRAY, (STRING, [])),
            ("tokenizer.ggml.bos_token_id", U32, 0),
            ("tokenizer.ggml.eos_token_id", U32, 255),
            ("tokenizer.ggml.add_bos_token", BOOL, False),
        ]

    # ---- NumPy reference forward (mirrors the math, independent code) ----
    def forward_all(self, tokens):
        eps = 1e-5

        def rms(x, w):
            return x / np.sqrt(np.mean(x * x) + eps) * w

        def rope(v, pos):
            v = v.copy()
            hd = self.head_dim
            for i in range(hd // 2):
                theta = pos * 10000.0 ** (-2.0 * i / hd)
                c, s = np.cos(theta), np.sin(theta)
                a, b = v[2 * i], v[2 * i + 1]
                v[2 * i] = a * c - b * s
                v[2 * i + 1] = a * s + b * c
            return v

        caches = [(np.zeros((0, self.kv_heads, self.head_dim)),
                   np.zeros((0, self.kv_heads, self.head_dim))) for _ in range(self.layers)]
        logits = None
        for pos, tok in enumerate(tokens):
            x = self.tok_embd[tok].astype(np.float64)
            for li, L in enumerate(self.L):
                xn = rms(x, L["attn_norm"].astype(np.float64))
                q = (L["wq"].astype(np.float64) @ xn).reshape(self.heads, self.head_dim)
                k = (L["wk"].astype(np.float64) @ xn).reshape(self.kv_heads, self.head_dim)
                v = (L["wv"].astype(np.float64) @ xn).reshape(self.kv_heads, self.head_dim)
                q = np.stack([rope(q[h], pos) for h in range(self.heads)])
                k = np.stack([rope(k[h], pos) for h in range(self.kv_heads)])
                K, V = caches[li]
                K = np.concatenate([K, k[None]], axis=0)
                V = np.concatenate([V, v[None]], axis=0)
                caches[li] = (K, V)
                group = self.heads // self.kv_heads
                out = np.zeros((self.heads, self.head_dim))
                for h in range(self.heads):
                    kh = K[:, h // group]
                    vh = V[:, h // group]
                    scores = kh @ q[h] / np.sqrt(self.head_dim)
                    scores = np.exp(scores - scores.max())
                    scores /= scores.sum()
                    out[h] = scores @ vh
                x = x + L["wo"].astype(np.float64) @ out.reshape(-1)
                xn = rms(x, L["ffn_norm"].astype(np.float64))
                gate = L["wgate"].astype(np.float64) @ xn
                up = L["wup"].astype(np.float64) @ xn
                hidden = gate / (1 + np.exp(-gate)) * up
                x = x + L["wdown"].astype(np.float64) @ hidden
            xn = rms(x, self.output_norm.astype(np.float64))
            logits = self.tok_embd.astype(np.float64) @ xn
        return logits


def build_outputs():
    """Return {path: bytes} for all three outputs, built fully in memory
    before anything is written (no half-updated fixture pair)."""
    fixtures = os.path.join(ROOT, "tests", "fixtures")
    model = TinyModel()
    prompt = [72, 101, 108, 108, 111]  # "Hello" as byte-token ids
    logits = model.forward_all(prompt)
    greedy = []
    seq = list(prompt)
    for _ in range(20):
        lg = model.forward_all(seq)
        nxt = int(np.argmax(lg))
        greedy.append(nxt)
        seq.append(nxt)
    expected = json.dumps({"prompt": prompt,
                           "logits": [float(v) for v in logits],
                           "greedy20": greedy}).encode()
    demo = TinyModel(seed=7)
    return {
        os.path.join(fixtures, "tiny.gguf"):
            gguf_bytes(model.metadata("tiny-test"), model.tensors()),
        os.path.join(fixtures, "tiny_expected.json"): expected,
        os.path.join(ROOT, "demo.gguf"):
            gguf_bytes(demo.metadata("tiny-demo"), demo.tensors()),
    }, greedy


def main():
    ap = argparse.ArgumentParser(description="Generate tiny GGUF fixtures")
    ap.add_argument("--check", action="store_true",
                    help="verify committed outputs match; write nothing")
    args = ap.parse_args()
    print(f"numpy {np.__version__}")
    outputs, greedy = build_outputs()
    if args.check:
        drift = []
        for path, data in outputs.items():
            try:
                with open(path, "rb") as f:
                    current = f.read()
            except OSError:
                current = None
            if current != data:
                drift.append(os.path.relpath(path, ROOT))
        if drift:
            print("DRIFT: committed outputs differ from generator:",
                  ", ".join(drift))
            print("Regenerate with: python3 tools/make_fixtures.py")
            return 1
        print("check ok: tiny.gguf, tiny_expected.json, demo.gguf all match")
        return 0
    for path, data in outputs.items():
        os.makedirs(os.path.dirname(path), exist_ok=True)
        write_atomic(path, data)
    print("wrote tiny.gguf, tiny_expected.json, demo.gguf")
    print("greedy20:", greedy)
    return 0


if __name__ == "__main__":
    sys.exit(main())
