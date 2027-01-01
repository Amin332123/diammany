#pragma once
// Shared generation loop: used by the CLI and by the worker protocol that
// the Rust server shell talks to. One implementation, tested once.
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "engine/model.h"
#include "engine/tokenizer.h"

namespace engine {

struct GenParams {
    int max_tokens = 64;
    double temperature = 0.0; // 0 = greedy (always pick best token); clamped to [0,2]
    uint64_t seed = 42;
    int top_k = 0;      // 0 = off; otherwise sample only from the k best tokens
    double top_p = 1.0; // 1 = off; otherwise nucleus sampling mass in (0,1]
};

struct GenResult {
    int prompt_tokens = 0;
    int completion_tokens = 0;
    std::string finish_reason; // "stop" (EOS) or "length" (max_tokens / ctx full)
    double prefill_seconds = 0.0;
    double decode_seconds = 0.0;
};

// Generate from prompt token ids. on_piece receives clean UTF-8 text chunks
// as they are produced (streaming); return false from on_piece to stop early
// (finish_reason becomes "stop"). Model KV state is reset first, so one
// loaded model can serve request after request.
GenResult generate(Model& model, const Tokenizer& tok,
                   const std::vector<int32_t>& prompt_ids,
                   const GenParams& params,
                   const std::function<bool(const std::string&)>& on_piece);

// Build prompt ids for a chat conversation. Uses ChatML when the model has
// <|im_start|>/<|im_end|> tokens, else a plain "role: text" format.
// messages: (role, content) pairs, e.g. ("system", ...), ("user", ...).
std::vector<int32_t> build_chat_prompt(const Tokenizer& tok,
                                       const std::vector<std::pair<std::string, std::string>>& messages);

// Token id that ends an assistant turn besides EOS (<|im_end|>), or -1.
int32_t chat_end_id(const Tokenizer& tok);

} // namespace engine
