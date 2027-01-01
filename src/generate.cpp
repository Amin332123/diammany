#include "engine/generate.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <numeric>
#include <vector>

#include "engine/kernels.h"

namespace engine {
namespace {
double now_s() {
    using namespace std::chrono;
    return duration_cast<duration<double>>(steady_clock::now().time_since_epoch()).count();
}
int32_t find_token(const Tokenizer& tok, const std::string& text) {
    return tok.find_id(text); // O(1); was a full vocab scan per request
}
} // namespace

int32_t chat_end_id(const Tokenizer& tok) { return find_token(tok, "<|im_end|>"); }

std::vector<int32_t> build_chat_prompt(
    const Tokenizer& tok,
    const std::vector<std::pair<std::string, std::string>>& messages) {
    std::vector<int32_t> ids;
    int32_t ims = find_token(tok, "<|im_start|>");
    int32_t ime = find_token(tok, "<|im_end|>");
    auto add_text = [&](const std::string& s) {
        auto v = tok.encode(s, false);
        ids.insert(ids.end(), v.begin(), v.end());
    };
    if (tok.add_bos() && tok.bos_id() >= 0) ids.push_back(tok.bos_id());
    if (ims >= 0 && ime >= 0) {
        for (const auto& [role, content] : messages) {
            ids.push_back(ims);
            add_text(role + "\n" + content);
            ids.push_back(ime);
            add_text("\n");
        }
        ids.push_back(ims);
        add_text("assistant\n");
    } else {
        // Plain fallback for models without ChatML tokens.
        for (const auto& [role, content] : messages) add_text(role + ": " + content + "\n");
        add_text("assistant:");
    }
    return ids;
}

GenResult generate(Model& model, const Tokenizer& tok,
                   const std::vector<int32_t>& prompt_ids,
                   const GenParams& params,
                   const std::function<bool(const std::string&)>& on_piece) {
    GenResult result;
    result.prompt_tokens = static_cast<int>(prompt_ids.size());
    result.finish_reason = "length";
    if (prompt_ids.empty()) throw GgufError("empty prompt");
    if (static_cast<int64_t>(prompt_ids.size()) > model.max_ctx())
        throw GgufError("prompt too long for context (" +
                        std::to_string(prompt_ids.size()) + " tokens, ctx " +
                        std::to_string(model.max_ctx()) + ")");
    // Validate/clamp sampling params here so every caller (CLI, worker,
    // library) is safe: NaN/negative temperature means greedy, never a
    // NaN softmax that picks the last vocab id.
    GenParams par = params;
    if (par.max_tokens < 0) par.max_tokens = 0;
    if (!std::isfinite(par.temperature) || par.temperature < 0)
        par.temperature = 0.0;
    if (par.temperature > 2.0) par.temperature = 2.0;
    if (par.top_k < 0) par.top_k = 0;
    if (!std::isfinite(par.top_p) || par.top_p <= 0 || par.top_p > 1.0)
        par.top_p = 1.0;
    model.reset();

    double t0 = now_s();
    const float* logits = model.prefill(prompt_ids);
    result.prefill_seconds = now_s() - t0;

    uint64_t rng = par.seed ? par.seed : 1;
    auto next_rand = [&]() { // xorshift64*
        rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
        return (rng * 0x2545F4914F6CDD1Dull) / static_cast<double>(UINT64_MAX);
    };

    // Emit clean UTF-8: hold incomplete multi-byte sequences across tokens,
    // replace invalid bytes with '.'.
    std::string pending;
    auto emit = [&](const std::string& piece, bool flush) -> bool {
        pending += piece;
        size_t i = 0;
        std::string out;
        while (i < pending.size()) {
            uint8_t c = static_cast<uint8_t>(pending[i]);
            if (c < 0x80) { out += pending[i++]; continue; }
            // Strict UTF-8: reject overlong forms, surrogates, > U+10FFFF.
            int len = (c >= 0xc2 && c <= 0xdf) ? 2
                      : (c >= 0xe0 && c <= 0xef) ? 3
                      : (c >= 0xf0 && c <= 0xf4) ? 4 : 0;
            if (len == 0) { out += '.'; ++i; continue; }
            if (i + static_cast<size_t>(len) > pending.size()) {
                if (!flush) break; // wait for more bytes
                out += '.'; ++i; continue;
            }
            uint8_t c1 = static_cast<uint8_t>(pending[i + 1]);
            bool ok = (c1 & 0xc0) == 0x80;
            if (len == 3) {
                if (c == 0xe0 && c1 < 0xa0) ok = false; // overlong
                if (c == 0xed && c1 > 0x9f) ok = false; // surrogate
            }
            if (len == 4) {
                if (c == 0xf0 && c1 < 0x90) ok = false; // overlong
                if (c == 0xf4 && c1 > 0x8f) ok = false; // > U+10FFFF
            }
            for (int k = 2; k < len; ++k)
                if ((static_cast<uint8_t>(pending[i + k]) & 0xc0) != 0x80) ok = false;
            if (ok) { out += pending.substr(i, static_cast<size_t>(len)); i += static_cast<size_t>(len); }
            else { out += '.'; ++i; }
        }
        pending.erase(0, i);
        if (!out.empty() && on_piece) return on_piece(out);
        return true;
    };

    int32_t stop_id = chat_end_id(tok);
    std::vector<float> probs;
    std::vector<int32_t> order; // only used when top_k/top_p active
    double t1 = now_s();
    for (int i = 0; i < par.max_tokens; ++i) {
        int32_t next;
        size_t V = static_cast<size_t>(model.config().n_vocab);
        if (par.temperature <= 0.0) {
            next = argmax(logits, V);
            if (next < 0) next = 0; // all-NaN logits: deterministic fallback
        } else {
            // Subtract max before dividing so tiny temperatures cannot
            // overflow logits to inf/NaN in the softmax.
            float mx = logits[0];
            for (size_t j = 1; j < V; ++j)
                if (logits[j] > mx || std::isnan(mx)) mx = logits[j];
            probs.resize(V);
            for (size_t j = 0; j < V; ++j) {
                double v = (static_cast<double>(logits[j]) - mx) / par.temperature;
                if (std::isnan(v)) v = -100.0;
                probs[j] = static_cast<float>(std::max(-100.0, std::min(0.0, v)));
            }
            softmax(probs.data(), V);
            if (par.top_k > 0 || par.top_p < 1.0) {
                order.resize(V);
                std::iota(order.begin(), order.end(), 0);
                size_t keep = V;
                if (par.top_k > 0)
                    keep = std::min<size_t>(keep, static_cast<size_t>(par.top_k));
                std::partial_sort(order.begin(), order.begin() + keep, order.end(),
                                  [&](int32_t a, int32_t b) {
                                      return probs[static_cast<size_t>(a)] >
                                             probs[static_cast<size_t>(b)];
                                  });
                if (par.top_p < 1.0) {
                    // Nucleus over the (possibly top-k truncated) sorted list.
                    std::sort(order.begin(), order.begin() + keep,
                              [&](int32_t a, int32_t b) {
                                  return probs[static_cast<size_t>(a)] >
                                         probs[static_cast<size_t>(b)];
                              });
                    double acc_p = 0;
                    size_t nucleus = keep;
                    for (size_t j = 0; j < keep; ++j) {
                        acc_p += probs[static_cast<size_t>(order[j])];
                        if (acc_p >= par.top_p) { nucleus = j + 1; break; }
                    }
                    keep = nucleus;
                }
                double total = 0;
                for (size_t j = 0; j < keep; ++j)
                    total += probs[static_cast<size_t>(order[j])];
                double r = next_rand() * total, acc = 0;
                next = order[keep - 1];
                for (size_t j = 0; j < keep; ++j) {
                    acc += probs[static_cast<size_t>(order[j])];
                    if (r < acc) { next = order[j]; break; }
                }
            } else {
                double r = next_rand(), acc = 0;
                next = static_cast<int32_t>(V - 1);
                for (size_t j = 0; j < V; ++j) {
                    acc += probs[j];
                    if (r < acc) { next = static_cast<int32_t>(j); break; }
                }
            }
        }
        if (next == tok.eos_id() || next == stop_id) {
            result.finish_reason = "stop";
            break;
        }
        ++result.completion_tokens;
        if (!emit(tok.decode_one(next), false)) {
            result.finish_reason = "stop";
            break;
        }
        // No forward after the final token: its logits would be discarded.
        if (i + 1 >= par.max_tokens) break;
        if (model.pos() >= model.max_ctx()) break;
        logits = model.forward(next);
    }
    if (!emit("", true) && result.finish_reason == "length")
        result.finish_reason = "stop"; // flush callback asked to stop
    result.decode_seconds = now_s() - t1;
    return result;
}

} // namespace engine
