# Feature Matrix — best ideas from every engine, in OUR engine

Date: 2027-01-01. Owner instruction: go across all LLM inference engines, take
the advantages users get, implement the best ones, work on the disadvantages,
and be the best — for old computers first.

Status words (honest, no fake claims):
- **Done** = in our code today, with a test or a number as proof.
- **Doing now** = being built in the current step.
- **Planned** = not built yet. The phase is written next to it.
- **Won't do** = a disadvantage of other engines that we refuse to copy, and why.

## The big table

| Idea (who has it) | What the user gets | Our status |
|---|---|---|
| **Run a server, get a link, send requests** (vLLM, llama.cpp server, Ollama, LM Studio) | Start once, model stays loaded, any app talks to `http://127.0.0.1:8080` | **Done (v0.2.0)** — `diammany serve smollm2-135m --port 8080` (old `-m model.gguf` form still works), OpenAI-style API |
| OpenAI-style API (vLLM, SGLang, Ollama, LM Studio) | Simple Python/apps that speak "OpenAI" chat/completions work | **Done subset (v0.2.0)** — `/v1/chat/completions`, `/v1/completions`, `/v1/models`, `/health`, streaming; fields: messages/prompt, max_tokens, temperature, seed, stream. NOT supported (ignored today): `model`, `stop`, tools, `response_format`, `n`, penalties; no `/v1/embeddings`. Full list in README "API" |
| Streaming answers, word by word (all of them) | User reads while the AI writes | **Done** in CLI and over the API (SSE) |
| One-command model download (Ollama, LM Studio) | No hunting for files | **Done (v0.3.0)** — `diammany pull <model>`: progress bar, resume, sha256-verified, curated catalog |
| Simple one-click app, no account, offline (Ollama, LM Studio) | Normal people can use it | **Done (v0.3.0, polished v0.4.0)** — professional terminal tool: `doctor/models/pull/list/chat/run/serve/bench/rm/config/completions/version`, designed tables, guided first run, spinner, did-you-mean errors, man page; GUI app later |
| CPU-first, no GPU needed (llama.cpp) | Works on old laptops | **Done** — C++20, AVX2/FMA when present, scalar fallback, tested on 2 cores |
| Single-file quantized models, GGUF (llama.cpp) | Small download, fits in RAM | **Done** — own GGUF parser, mmap (CreateFileMapping on Windows), Q4_0/Q4_1/Q5_0/Q5_1/Q8_0/Q8_1/F16/BF16 kernels |
| K-quant models Q4_K_M (llama.cpp, ik_llama.cpp) | Best quality per byte, most models use it | **Planned Phase 1, item 1** — parser reads them, kernels refuse cleanly today |
| Sensitivity-based mixed precision (ExLlamaV2/V3) | Bits spent where they matter most | **Planned Phase 2** (part of the diamond) |
| KV cache (everybody) | Chat memory, no re-reading the prompt | **Done** — flat KV cache, zero allocation in decode |
| Paged KV blocks (vLLM PagedAttention) | No wasted memory, many users share memory | **Planned Phase 1** — today one flat cache, one user |
| KV cache quantization Q8/Q4 (llama.cpp, ik_llama.cpp) | Longer chats in less RAM | **Planned Phase 1** |
| Prefix caching / reuse old work (vLLM, SGLang RadixAttention) | Same document again = instant start | **Planned Phase 2** — persistent prefix cache on disk is diamond v1 |
| KV tiering RAM→disk (SGLang HiCache) | Memory bigger than RAM | **Planned Phase 2/3** with predictive tiered memory |
| Continuous / in-flight batching (vLLM, TensorRT-LLM, SGLang) | Many users, GPU never idle | **Planned Phase 2+ for API mode** — today requests queue one-by-one (honest: on 2 CPU cores, batching helps little; queueing is correct) |
| Chunked prefill (vLLM) | Long prompt does not freeze everything | **Planned Phase 1** |
| Speculative decoding (vLLM, TensorRT-LLM, MLX, llama.cpp) | Guess words, check them, go faster | **Planned Phase 1** — prompt-lookup (n-gram) first, it is nearly free on CPU |
| Hot/cold neuron placement (PowerInfer, LLM in a Flash) | Big model, small RAM, hot parts fast | **Planned Phase 3** — predictive tiered cache, our diamond core |
| Expert caching for MoE (MoE-Infinity, ik_llama.cpp, KTransformers) | MoE models on small machines | **Planned Phase 3** — MoE runtime itself comes after dense is fast |
| Trace/learned prediction (DejaVu, MoE-Infinity) | Bring next parts before they are needed | **Planned Phase 3** |
| Ternary / 1.58-bit models (BitNet) | Extremely fast + tiny on CPU | **Planned Phase 5** — when good ternary models exist to download |
| Unified-memory design, prompt-cache files (MLX) | No copies, saved prompts | **Partly done** — mmap zero-copy today; prompt-cache files = prefix cache, Phase 2 |
| Grammar / JSON-mode output (llama.cpp, ONNX Runtime GenAI, vLLM) | Answers always valid JSON | **Planned Phase 2** |
| Tool calling (vLLM, SGLang, Ollama) | AI can call functions | **Planned Phase 2** (needs chat templates + grammar first) |
| Embeddings endpoint (vLLM, Ollama) | Search / RAG apps | **Planned Phase 2** |
| Many model architectures (llama.cpp, ONNX, MLC) | Any model runs | **Partly done** — llama/qwen2 class today; more families Planned Phase 5, narrow-first on purpose |
| iGPU / Vulkan / Metal backends (MLC, llama.cpp, MLX) | Use the weak GPU too | **Planned Phase 5** — CPU first, that is our home ground |
| Auto-fit: check PC, choose model+settings, predict speed (nobody does this well — our diamond) | Guaranteed fit on below-minimum-spec PCs | **Partly done** — `diammany doctor` + `diammany models` fit verdicts today; full auto-fit compiler Planned Phase 1/2 |
| Adaptive quality governor (nobody — our diamond) | PC never freezes or swap-thrashes | **Planned Phase 2** |
| Honest speed prediction before download (nobody) | User knows tok/s before wasting data | **Done v1 (v0.3.0)** — memory micro-benchmark → approx tok/s range per model on YOUR PC; `diammany bench` shows predicted vs real. Full auto-fit compiler still Phase 1/2 |
| Curated, licence-checked model catalog (Ollama, LM Studio) | Safe, legal, one click | **Done (v0.3.0)** — 4 Apache-2.0 models (smollm2-135m, smollm2-135m-q8, smollm2-360m, qwen2.5-0.5b), each verified to run, size/RAM/speed shown before download |
| Installers (Ollama, LM Studio); signed binaries | Normal install, trusted download | **Installers done; signing planned** — Ubuntu/Debian ready (tarball, .deb, one-command install.sh, SHA-256 verified). Fedora `.rpm` + Arch `PKGBUILD` + AppImage script exist, untested on those distros. Windows port done + Wine-tested + CI zip, not published until real-Windows test. macOS platform code + CI tarball, untested on a real Mac. **No code signing/notarization anywhere yet** — SHA-256 checksums are the trust mechanism today. (Only the Windows build is statically linked; Linux binaries are not claimed static.) |

## Disadvantages we refuse to copy ("Won't do")

| Their disadvantage | Who | Our answer |
|---|---|---|
| Needs a big GPU / datacenter thinking | vLLM, SGLang, TensorRT-LLM, ExLlama | CPU-first from line one; 8GB RAM + 2 cores is the design target, not an afterthought |
| Python + PyTorch overhead eats the weak CPU | vLLM, SGLang, TGI, FlexGen, DeepSpeed | No Python in the runtime, ever. C++ engine; Python is only a client example / our internal tools |
| NVIDIA-only | TensorRT-LLM, ExLlama | Runs on any x86_64 Ubuntu; AVX2 optional, scalar fallback always works |
| Apple-only | MLX | Ubuntu first (owner's machine), portable C++20 |
| "70B on 4GB!" disk-streaming that is seconds per token | AirLLM-style claims | We never market model size without tok/s + RAM + disk + context. Physics first |
| Defaults that crash / swap-thrash an 8GB PC | llama.cpp defaults, Ollama on small RAM | Safe defaults: localhost bind, 2 threads, ctx cap, body/max-token caps, queue instead of overload |
| Developer-grade UX | llama.cpp CLI, most research code | Simple English everywhere, professional terminal tool (v0.3.0+), no source code in user package |
| Fork formats that break compatibility | ik_llama.cpp custom quants | Standard GGUF in; our own container only if it stays import-compatible |
| Huge batch / latency-first design | FlexGen | Single-user latency first; batching later only where it truly helps |

## What "best" means for us

Not "most features". Best = **the fastest, easiest, honest AI on the computers
everybody else calls below minimum spec**, with the features users actually
touch: one-command install, one-command download, a server link any app can
talk to, streaming answers, and (the diamond) auto-fit + predictive memory +
prefix reuse so it stays fast where others freeze.
