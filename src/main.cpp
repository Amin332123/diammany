// Command-line interface. Simple on purpose: one model file, one prompt.
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#elif defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if !defined(_WIN32)
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
#endif

#include "engine/generate.h"
#include "engine/gguf.h"
#include "engine/json.h"
#include "engine/kernels.h"
#include "engine/model.h"
#include "engine/tokenizer.h"

#ifdef ENGINE_HAVE_DEMO_MODEL
#include "demo_model.h" // generated: kDemoModel bytes (tiny synthetic GGUF)
#endif

namespace {

void usage() {
    std::printf(
        "Diammany core - local AI for any computer\n"
        "\n"
        "Use:\n"
        "  engine --demo                  Run the built-in tiny demo (no internet)\n"
        "  engine -m MODEL.gguf -p \"Your question\" [options]\n"
        "  engine --info MODEL.gguf       Show what is inside a model file\n"
        "  engine serve -m MODEL.gguf     API server with a link (Rust shell; run via ./engine)\n"
        "\n"
        "Options:\n"
        "  -m, --model FILE    Model file (.gguf)\n"
        "  -p, --prompt TEXT   Your question / text\n"
        "  -n N                Max new tokens (default 64)\n"
        "  --ctx N             Context size in tokens (default 1024)\n"
        "  --threads N         CPU threads (default 2, good for old PCs)\n"
        "  --temp T            0 = always pick best word (default 0)\n"
        "  --seed N            Random seed when temp > 0 (default 42)\n"
        "  --ids \"1 2 3\"       Prompt as token ids instead of text\n"
        "  --chat              Wrap prompt in ChatML format (instruct models)\n"
        "  --stats             Print speed and memory numbers\n"
        "  --top-k N           Sample from the N best tokens (0 = off)\n"
        "  --top-p P           Nucleus sampling mass in (0,1] (1 = off)\n"
        "  --fingerprint       Show this computer: RAM, CPU cores, AVX2, disk\n");
}

double now_s() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}

// ---- strict CLI number parsing (atoi/atof on out-of-range input is UB) ----
[[noreturn]] void bad_value(const char* opt, const std::string& v,
                            const char* range) {
    std::fprintf(stderr, "Error: %s value '%s' is not valid (%s).\n", opt,
                 v.c_str(), range);
    std::exit(2);
}
int64_t parse_i64(const char* opt, const std::string& v, int64_t lo, int64_t hi) {
    errno = 0;
    char* end = nullptr;
    long long x = std::strtoll(v.c_str(), &end, 10);
    if (errno == ERANGE || end == v.c_str() || *end != '\0' || x < lo || x > hi)
        bad_value(opt, v, "integer out of range");
    return x;
}
uint64_t parse_u64(const char* opt, const std::string& v) {
    if (!v.empty() && v[0] == '-') bad_value(opt, v, "must be >= 0");
    errno = 0;
    char* end = nullptr;
    unsigned long long x = std::strtoull(v.c_str(), &end, 10);
    if (errno == ERANGE || end == v.c_str() || *end != '\0')
        bad_value(opt, v, "integer out of range");
    return x;
}
double parse_f64(const char* opt, const std::string& v, double lo, double hi,
                 bool lo_exclusive = false) {
    errno = 0;
    char* end = nullptr;
    double x = std::strtod(v.c_str(), &end);
    if (end == v.c_str() || *end != '\0' || !std::isfinite(x) ||
        x < lo || x > hi || (lo_exclusive && x == lo))
        bad_value(opt, v, "number out of range");
    return x;
}

// Sanitize untrusted strings (GGUF metadata/names) for the terminal: no
// ANSI/control escape injection, no invalid UTF-8, truncation on a
// character boundary.
std::string sanitize(const std::string& s, size_t max_len = 60) {
    std::string out;
    size_t i = 0;
    while (i < s.size() && out.size() < max_len) {
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) {
            out += (c >= 0x20 && c != 0x7f) ? static_cast<char>(c) : '.';
            ++i;
            continue;
        }
        size_t len = (c >= 0xc2 && c <= 0xdf) ? 2
                     : (c >= 0xe0 && c <= 0xef) ? 3
                     : (c >= 0xf0 && c <= 0xf4) ? 4 : 0;
        bool ok = len != 0 && i + len <= s.size();
        if (ok)
            for (size_t k = 1; k < len; ++k)
                if ((static_cast<uint8_t>(s[i + k]) & 0x80) == 0 ||
                    (static_cast<uint8_t>(s[i + k]) & 0xc0) != 0x80)
                    ok = false;
        if (!ok) { out += '.'; ++i; continue; }
        if (out.size() + len > max_len) break;
        out.append(s, i, len);
        i += len;
    }
    if (i < s.size()) out += "...";
    return out;
}

long peak_rss_kb() {
#if defined(__linux__)
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind("VmHWM:", 0) == 0) return std::strtol(line.c_str() + 6, nullptr, 10);
#endif
    return -1; // Windows/macOS: stats display only, shell reports RAM
}

int info(const std::string& path) {
    engine::GgufFile g(path);
    std::printf("File: %s (%.1f MB)\n", sanitize(path, 200).c_str(),
                g.file_size() / 1e6);
    std::printf("GGUF version: %u   alignment: %llu\n", g.version(),
                static_cast<unsigned long long>(g.alignment()));
    std::printf("Architecture: %s\n",
                sanitize(g.meta_string("general.architecture", "?")).c_str());
    std::printf("Name: %s\n", sanitize(g.meta_string("general.name", "?")).c_str());
    std::printf("Metadata keys: %zu   Tensors: %zu\n", g.metadata().size(),
                g.tensors().size());
    for (const auto& [k, v] : g.metadata()) {
        std::string key = sanitize(k);
        if (v.type == engine::MetaType::Array) {
            std::printf("  %s = [array of %zu]\n", key.c_str(), v.array.size());
        } else if (v.as_string()) {
            std::printf("  %s = \"%s\"\n", key.c_str(),
                        sanitize(*v.as_string()).c_str());
        } else {
            std::printf("  %s = %lld / %g\n", key.c_str(),
                        static_cast<long long>(v.as_i64(0)), v.as_f64(0));
        }
    }
    uint64_t total = 0; // saturating: overlapping tensors cannot wrap it
    for (const auto& t : g.tensors()) {
        if (t.byte_size > std::numeric_limits<uint64_t>::max() - total) {
            total = std::numeric_limits<uint64_t>::max();
            break;
        }
        total += t.byte_size;
    }
    std::printf("Tensor data total: %.1f MB\n", total / 1e6);
    size_t show = std::min<size_t>(g.tensors().size(), 12);
    for (size_t i = 0; i < show; ++i) {
        const auto& t = g.tensors()[i];
        std::printf("  %-40s %-6s", sanitize(t.name, 40).c_str(),
                    engine::tensor_type_name(t.type));
        for (uint64_t d : t.dims) std::printf(" %llu", static_cast<unsigned long long>(d));
        std::printf("\n");
    }
    if (g.tensors().size() > show) std::printf("  ... and %zu more\n", g.tensors().size() - show);
    return 0;
}

int fingerprint() {
    long ram_total_kb = -1, ram_free_kb = -1;
#if defined(__linux__)
    std::ifstream f("/proc/meminfo");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("MemTotal:", 0) == 0)
            ram_total_kb = std::strtol(line.c_str() + 9, nullptr, 10);
        if (line.rfind("MemAvailable:", 0) == 0)
            ram_free_kb = std::strtol(line.c_str() + 13, nullptr, 10);
    }
#elif defined(_WIN32)
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        ram_total_kb = static_cast<long>(ms.ullTotalPhys / 1024);
        ram_free_kb = static_cast<long>(ms.ullAvailPhys / 1024);
    }
#elif defined(__APPLE__)
    uint64_t mem = 0;
    size_t len = sizeof(mem);
    if (sysctlbyname("hw.memsize", &mem, &len, nullptr, 0) == 0)
        ram_total_kb = static_cast<long>(mem / 1024);
#endif
    unsigned cores = std::thread::hardware_concurrency();
    std::printf("This computer:\n");
    if (ram_total_kb > 0) {
        std::printf("  RAM total: %.1f GB", ram_total_kb / 1048576.0);
        if (ram_free_kb > 0)
            std::printf("   RAM available: %.1f GB", ram_free_kb / 1048576.0);
        std::printf("\n");
    } else {
        std::printf("  RAM total: unknown on this platform\n");
    }
    std::printf("  CPU cores (logical): %u\n", cores);
    std::printf("  AVX2+FMA fast math: %s\n",
                engine::cpu_has_avx2_fma() ? "yes" : "no (scalar fallback will be used)");
    {
        std::error_code ec;
        auto space = std::filesystem::space(".", ec);
        if (!ec)
            std::printf("  Disk free here: %.1f GB\n",
                        static_cast<double>(space.available) / 1e9);
    }
    // Simple auto-fit advice (Phase 0 stub of the auto-fit compiler).
    if (ram_total_kb > 0) {
        double ram_gb = ram_total_kb / 1048576.0;
        const char* advice =
            ram_gb >= 7 ? "a 1-3B Q4 model should run well; 7B Q4 will be slow"
            : ram_gb >= 3.5 ? "a 0.5-1.5B Q4 model is the sweet spot"
                            : "use a very small model (135M-360M Q4/Q8)";
        std::printf("  Auto-fit advice: %s.\n", advice);
    }
    std::printf("  Recommended threads: %u\n", cores >= 2 ? 2u : 1u);
    return 0;
}

struct Args {
    std::string model, prompt, ids;
    int n = 64, ctx = 1024, threads = 2;
    double temp = 0.0;
    uint64_t seed = 42;
    int top_k = 0;
    double top_p = 1.0;
    bool chat = false, stats = false, demo = false, worker_mode = false;
    bool n_set = false, stats_set = false;
};

int run(const Args& a) {
    double t0 = now_s();
    engine::GgufFile gguf(a.model);
    engine::Tokenizer tok(gguf);
    engine::Model model(gguf, a.ctx, a.threads);
    double t_load = now_s() - t0;

    std::vector<int32_t> prompt_ids;
    if (!a.ids.empty()) {
        const char* p = a.ids.c_str();
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == ',') ++p;
            if (!*p) break;
            errno = 0;
            char* end = nullptr;
            long long v = std::strtoll(p, &end, 10);
            if (errno == ERANGE || end == p ||
                v < std::numeric_limits<int32_t>::min() ||
                v > std::numeric_limits<int32_t>::max() ||
                (*end != '\0' && *end != ' ' && *end != '\t' && *end != ',')) {
                std::fprintf(stderr, "Error: --ids has an invalid token id near '%s'.\n", p);
                return 2;
            }
            prompt_ids.push_back(static_cast<int32_t>(v));
            if (prompt_ids.size() > 1000000) {
                std::fprintf(stderr, "Error: --ids has too many token ids.\n");
                return 2;
            }
            p = end;
        }
    } else {
        std::string text = a.prompt;
        if (a.chat) {
            prompt_ids = engine::build_chat_prompt(tok, {{"user", text}});
        } else {
            prompt_ids = tok.encode(text);
        }
    }
    if (prompt_ids.empty()) {
        std::fprintf(stderr, "Error: empty prompt.\n");
        return 2;
    }

    if (!a.chat && a.ids.empty()) { // echo only in plain prompt mode
        std::printf("%s", a.prompt.c_str());
        std::fflush(stdout);
    }
    engine::GenParams gp;
    gp.max_tokens = a.n; gp.temperature = a.temp; gp.seed = a.seed;
    gp.top_k = a.top_k; gp.top_p = a.top_p;
    engine::GenResult gr = engine::generate(model, tok, prompt_ids, gp,
        [](const std::string& piece) {
            std::printf("%s", piece.c_str());
            std::fflush(stdout);
            return true;
        });
    int generated = gr.completion_tokens;
    double t_prefill = gr.prefill_seconds;
    double t_decode = gr.decode_seconds;
    std::printf("\n");
    if (a.stats) {
        char peak_buf[32];
        if (peak_rss_kb() > 0)
            std::snprintf(peak_buf, sizeof(peak_buf), "%.1f MB",
                          peak_rss_kb() / 1024.0);
        else
            std::snprintf(peak_buf, sizeof(peak_buf), "unknown");
        std::printf(
            "[stats] load %.2fs | prompt %zu tokens, prefill %.1f tok/s | "
            "generated %d tokens, decode %.1f tok/s | KV cache %.1f MB | "
            "peak RAM %s | threads %d | AVX2 %s\n",
            t_load, prompt_ids.size(),
            t_prefill > 0 ? prompt_ids.size() / t_prefill : 0.0, generated,
            t_decode > 0 ? generated / t_decode : 0.0,
            model.kv_cache_bytes() / 1e6, peak_buf, a.threads,
            engine::cpu_has_avx2_fma() ? "yes" : "no (scalar)");
    }
    return 0;
}

// Worker mode: the persistent generation process behind the Rust server
// shell. Model loads ONCE and stays in RAM (like vLLM). Protocol is
// JSON lines on stdin/stdout:
//   -> {"messages":[{"role":"user","content":"hi"}],"max_tokens":64,"temperature":0}
//   -> {"prompt":"The capital of France is","max_tokens":64}
//   <- {"ready":true,"model":"..."}            (once, at startup)
//   <- {"token":" Paris"}                       (streamed pieces)
//   <- {"done":true,"prompt_tokens":N,"completion_tokens":M,"finish_reason":"stop"}
//   <- {"error":"..."}                          (bad request; worker stays alive)
// Bounded JSON-lines reader: a line longer than the JSON limit is discarded
// up to the next newline (resync) instead of being buffered unboundedly.
struct LineReader {
    static constexpr size_t kMaxLine = 1u << 20; // matches json_parse limit
    std::string buf;
    size_t pos = 0;
    bool eof = false;
    enum class Result { Line, TooLong, Eof };
    Result next(std::string& out) {
        out.clear();
        bool too_long = false;
        while (true) {
            if (pos >= buf.size()) {
                if (eof) {
                    if (too_long) return Result::TooLong;
                    return out.empty() ? Result::Eof : Result::Line;
                }
                // Raw read(), not fread(): fread on a pipe blocks until its
                // whole request is filled, deadlocking the line protocol.
                char chunk[16384];
#if defined(_WIN32)
                int got_i = ::_read(0, chunk, sizeof(chunk));
#else
                ssize_t got_i = ::read(0, chunk, sizeof(chunk));
#endif
                if (got_i <= 0) { eof = true; continue; }
                size_t got = static_cast<size_t>(got_i);
                buf.assign(chunk, got);
                pos = 0;
            }
            size_t nl = buf.find('\n', pos);
            size_t take_end = nl == std::string::npos ? buf.size() : nl;
            if (!too_long) {
                if (out.size() + (take_end - pos) > kMaxLine) {
                    too_long = true;
                    out.clear();
                } else {
                    out.append(buf, pos, take_end - pos);
                }
            }
            pos = take_end;
            if (nl != std::string::npos) {
                ++pos; // consume newline
                if (!out.empty() && out.back() == '\r') out.pop_back();
                return too_long ? Result::TooLong : Result::Line;
            }
        }
    }
};

bool write_line(const std::string& s) {
    if (std::fwrite(s.data(), 1, s.size(), stdout) != s.size()) return false;
    if (std::fputc('\n', stdout) == EOF) return false;
    return std::fflush(stdout) == 0;
}

int worker(const Args& a) {
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN); // shell closing stdout must not kill us mid-write
#endif
    engine::GgufFile gguf(a.model);
    engine::Tokenizer tok(gguf);
    engine::Model model(gguf, a.ctx, a.threads);
    {
        engine::Json ready = engine::Json::make_object();
        ready.set("ready", engine::Json::make_bool(true));
        ready.set("model", engine::Json::make_string(gguf.meta_string("general.name", a.model)));
        ready.set("arch", engine::Json::make_string(gguf.meta_string("general.architecture", "?")));
        ready.set("ctx", engine::Json::make_number(static_cast<double>(model.max_ctx())));
        if (!write_line(ready.dump())) return 0;
    }
    LineReader reader;
    std::string line;
    while (true) {
        LineReader::Result rr = reader.next(line);
        if (rr == LineReader::Result::Eof) break;
        auto send_error = [](const std::string& msg) {
            engine::Json e = engine::Json::make_object();
            e.set("error", engine::Json::make_string(msg));
            return write_line(e.dump());
        };
        if (rr == LineReader::Result::TooLong) {
            if (!send_error("request line too large (limit 1 MB)")) return 0;
            continue;
        }
        if (line.empty()) continue;
        engine::Json req;
        std::string err;
        if (!engine::json_parse(line, req, err)) {
            if (!send_error("bad JSON: " + err)) return 0;
            continue;
        }
        std::vector<int32_t> prompt_ids;
        try {
            if (const engine::Json* msgs = req.find("messages")) {
                if (!msgs->is_array() || msgs->array.empty() ||
                    msgs->array.size() > 1024) {
                    if (!send_error("messages must be a non-empty array (max 1024)")) return 0;
                    continue;
                }
                std::vector<std::pair<std::string, std::string>> pairs;
                bool bad = false;
                for (const auto& m : msgs->array) {
                    std::string role = m.get_string("role");
                    // Allowlist: a role with embedded newlines could inject
                    // fake ChatML structure into the prompt.
                    if (role != "system" && role != "user" &&
                        role != "assistant" && role != "tool" &&
                        role != "developer") { bad = true; break; }
                    const engine::Json* content = m.find("content");
                    std::string text;
                    if (content && content->is_string()) {
                        text = content->str;
                    } else if (content && content->is_array()) {
                        // OpenAI content-parts: concatenate text parts.
                        for (const auto& part : content->array) {
                            if (part.get_string("type") == "text" &&
                                part.find("text") && part.find("text")->is_string())
                                text += part.find("text")->str;
                        }
                    } else { bad = true; break; }
                    pairs.emplace_back(role, std::move(text));
                }
                if (bad) {
                    if (!send_error("each message needs a valid role and content")) return 0;
                    continue;
                }
                prompt_ids = engine::build_chat_prompt(tok, pairs);
            } else if (const engine::Json* prompt = req.find("prompt")) {
                if (!prompt->is_string() || prompt->str.empty()) {
                    if (!send_error("prompt must be a non-empty string")) return 0;
                    continue;
                }
                prompt_ids = tok.encode(prompt->str);
            } else {
                if (!send_error("request needs 'messages' or 'prompt'")) return 0;
                continue;
            }
            if (prompt_ids.empty()) {
                if (!send_error("empty prompt")) return 0;
                continue;
            }
            if (static_cast<int64_t>(prompt_ids.size()) >= model.max_ctx()) {
                if (!send_error("prompt too long for context (" +
                                std::to_string(prompt_ids.size()) + " tokens, ctx " +
                                std::to_string(model.max_ctx()) + ")")) return 0;
                continue;
            }
            // Validate numeric fields as doubles BEFORE any cast (casting
            // 1e20 / -1 to int/uint64 is UB, not a clamp).
            auto num_field = [&](const char* key, double dflt, bool& ok) {
                const engine::Json* v = req.find(key);
                if (!v) return dflt;
                if (!v->is_number() || !std::isfinite(v->number)) {
                    ok = false;
                    return dflt;
                }
                return v->number;
            };
            bool ok = true;
            double max_tokens_d = num_field("max_tokens", 64, ok);
            double temperature_d = num_field("temperature", 0.0, ok);
            double seed_d = num_field("seed", 42, ok);
            double top_k_d = num_field("top_k", 0, ok);
            double top_p_d = num_field("top_p", 1.0, ok);
            if (!ok) {
                if (!send_error("numeric fields must be finite numbers")) return 0;
                continue;
            }
            engine::GenParams gp;
            int64_t room = model.max_ctx() - static_cast<int64_t>(prompt_ids.size());
            double mt = std::max(1.0, std::min(max_tokens_d, static_cast<double>(room)));
            gp.max_tokens = static_cast<int>(mt);
            gp.temperature = std::max(0.0, std::min(2.0, temperature_d));
            if (seed_d < 0 || seed_d >= 18446744073709551616.0) {
                if (!send_error("seed out of range")) return 0;
                continue;
            }
            gp.seed = static_cast<uint64_t>(seed_d);
            gp.top_k = static_cast<int>(
                std::max(0.0, std::min(top_k_d, 1000000.0)));
            gp.top_p = std::max(0.0, std::min(1.0, top_p_d));
            if (gp.top_p == 0.0) gp.top_p = 1.0;
            bool pipe_ok = true;
            engine::GenResult gr = engine::generate(model, tok, prompt_ids, gp,
                [&](const std::string& piece) {
                    engine::Json t = engine::Json::make_object();
                    t.set("token", engine::Json::make_string(piece));
                    pipe_ok = write_line(t.dump());
                    return pipe_ok; // stop generating if the shell is gone
                });
            if (!pipe_ok) return 0;
            engine::Json done = engine::Json::make_object();
            done.set("done", engine::Json::make_bool(true));
            done.set("prompt_tokens", engine::Json::make_number(gr.prompt_tokens));
            done.set("completion_tokens", engine::Json::make_number(gr.completion_tokens));
            done.set("finish_reason", engine::Json::make_string(gr.finish_reason));
            done.set("prefill_seconds", engine::Json::make_number(gr.prefill_seconds));
            done.set("decode_seconds", engine::Json::make_number(gr.decode_seconds));
            if (!write_line(done.dump())) return 0;
        } catch (const std::exception& e) {
            if (!send_error(e.what())) return 0;
        }
    }
    return 0; // stdin closed: server shell is gone, exit cleanly
}

#ifdef ENGINE_HAVE_DEMO_MODEL
// Write the embedded demo model to a uniquely-named, exclusively-created
// temp file (no predictable path, no symlink following), checking writes.
std::string write_demo_model() {
    static_assert(sizeof(kDemoModel) > 24, "embedded demo model truncated");
#if defined(_WIN32)
    wchar_t dir[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, dir);
    if (n == 0 || n > MAX_PATH) throw std::runtime_error("cannot find temp dir");
    wchar_t path[MAX_PATH];
    if (GetTempFileNameW(dir, L"dmm", 0, path) == 0)
        throw std::runtime_error("cannot create temp file for demo model");
    HANDLE fh = CreateFileW(path, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fh == INVALID_HANDLE_VALUE)
        throw std::runtime_error("cannot open temp file for demo model");
    DWORD written = 0;
    BOOL ok = WriteFile(fh, kDemoModel, static_cast<DWORD>(sizeof(kDemoModel)),
                        &written, nullptr);
    CloseHandle(fh);
    if (!ok || written != sizeof(kDemoModel)) {
        DeleteFileW(path);
        throw std::runtime_error("failed writing demo model temp file");
    }
    int need = WideCharToMultiByte(CP_UTF8, 0, path, -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(need > 0 ? need - 1 : 0), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8.data(), need, nullptr, nullptr);
    return utf8;
#else
    const char* td = std::getenv("TMPDIR");
    std::string tmpl = std::string(td && *td ? td : "/tmp") +
                       "/diammany-demo-XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    int fd = ::mkstemp(buf.data()); // O_EXCL, mode 0600, unique name
    if (fd < 0) throw std::runtime_error("cannot create temp file for demo model");
    const uint8_t* p = kDemoModel;
    size_t left = sizeof(kDemoModel);
    while (left > 0) {
        ssize_t w = ::write(fd, p, left);
        if (w <= 0) {
            ::close(fd);
            ::unlink(buf.data());
            throw std::runtime_error("failed writing demo model temp file");
        }
        p += w;
        left -= static_cast<size_t>(w);
    }
    if (::close(fd) != 0) {
        ::unlink(buf.data());
        throw std::runtime_error("failed writing demo model temp file");
    }
    return std::string(buf.data());
#endif
}
#endif

} // namespace

int main(int argc, char** argv) {
    Args a;
    for (int i = 1; i < argc; ++i) {
        std::string s = argv[i];
        auto next_arg = [&]() -> std::string {
            if (i + 1 >= argc) { std::fprintf(stderr, "Missing value after %s\n", s.c_str()); std::exit(2); }
            return argv[++i];
        };
        if (s == "-h" || s == "--help") { usage(); return 0; }
        else if (s == "worker") a.worker_mode = true;
        else if (s == "--demo") a.demo = true;
        else if (s == "--info") { try { return info(next_arg()); } catch (const std::exception& e) { std::fprintf(stderr, "Error: %s\n", e.what()); return 1; } }
        else if (s == "-m" || s == "--model") a.model = next_arg();
        else if (s == "-p" || s == "--prompt") a.prompt = next_arg();
        else if (s == "-n") {
            a.n = static_cast<int>(parse_i64("-n", next_arg(), 0, 1000000));
            a.n_set = true;
        }
        else if (s == "--ctx")
            a.ctx = static_cast<int>(parse_i64("--ctx", next_arg(), 1, 1 << 24));
        else if (s == "--threads")
            a.threads = static_cast<int>(parse_i64("--threads", next_arg(), 1, 64));
        else if (s == "--temp") a.temp = parse_f64("--temp", next_arg(), 0.0, 2.0);
        else if (s == "--seed") a.seed = parse_u64("--seed", next_arg());
        else if (s == "--top-k")
            a.top_k = static_cast<int>(parse_i64("--top-k", next_arg(), 0, 1000000));
        else if (s == "--top-p")
            a.top_p = parse_f64("--top-p", next_arg(), 0.0, 1.0, true);
        else if (s == "--ids") a.ids = next_arg();
        else if (s == "--chat") a.chat = true;
        else if (s == "--stats") { a.stats = true; a.stats_set = true; }
        else if (s == "--fingerprint") return fingerprint();
        else { std::fprintf(stderr, "Unknown option: %s\n", s.c_str()); usage(); return 2; }
    }
    try {
        if (a.demo) {
#ifdef ENGINE_HAVE_DEMO_MODEL
            a.model = write_demo_model();
            if (a.prompt.empty()) a.prompt = "Hello";
            if (!a.n_set) a.n = 24;       // respect explicit user flags
            if (!a.stats_set) a.stats = true;
            std::printf("Demo mode: tiny built-in model (random weights, for testing "
                        "the engine only - download a real model for real answers).\n");
            int rc = run(a);
            std::remove(a.model.c_str());
            return rc;
#else
            std::fprintf(stderr, "Demo model not built in.\n");
            return 1;
#endif
        }
        if (a.model.empty()) { usage(); return 2; }
        if (a.worker_mode) return worker(a);
        if (a.prompt.empty() && a.ids.empty()) a.prompt = "Hello";
        return run(a);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "Error: %s\n", e.what());
        return 1;
    }
}
