#pragma once
// Tokenizer read from GGUF metadata, written from scratch.
// Supports byte-level BPE ("gpt2" model: Qwen, SmolLM2, GPT-2 family) and
// score-merge BPE ("llama" model: SentencePiece-style vocab with scores).
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "engine/gguf.h"

namespace engine {

class Tokenizer {
public:
    explicit Tokenizer(const GgufFile& gguf);

    bool ok() const { return !tokens_.empty(); }
    const std::string& model() const { return model_; }
    size_t vocab_size() const { return tokens_.size(); }
    int32_t bos_id() const { return bos_; }
    int32_t eos_id() const { return eos_; }
    int32_t unk_id() const { return unk_; }
    // O(1) exact-token lookup (special tokens etc.); -1 if absent.
    int32_t find_id(const std::string& text) const {
        auto it = token_to_id_.find(text);
        return it == token_to_id_.end() ? -1 : it->second;
    }
    bool add_bos() const { return add_bos_; }
    const std::string& token_text(int32_t id) const;

    // Encode text. Special tokens appearing literally in text are NOT parsed
    // (safe default); add_bos inserts BOS if the model metadata says so and
    // use_add_bos is true.
    std::vector<int32_t> encode(const std::string& text, bool use_add_bos = true) const;
    // Decode token ids to text (special/control tokens produce empty text
    // unless they are byte tokens; EOS decodes to empty).
    std::string decode(const std::vector<int32_t>& ids) const;
    std::string decode_one(int32_t id) const;

private:
    std::string model_;
    std::vector<std::string> tokens_;
    std::vector<float> scores_;
    std::vector<int32_t> token_types_; // 1 normal,2 unknown,3 control,4 user,6 byte
    std::unordered_map<std::string, int32_t> token_to_id_;
    std::unordered_map<std::string, int32_t> merge_rank_; // "a\x01 b" -> rank (gpt2)
    int32_t bos_ = -1, eos_ = -1, unk_ = -1;
    bool add_bos_ = false;
    bool add_dummy_prefix_ = true;       // llama/SentencePiece metadata
    bool remove_extra_whitespaces_ = false;
    // Small chunk->ids cache for repeated gpt2 chunks (chat templates etc.).
    mutable std::mutex cache_mu_;
    mutable std::unordered_map<std::string, std::vector<int32_t>> chunk_cache_;

    std::vector<int32_t> encode_gpt2(const std::string& text) const;
    std::vector<int32_t> encode_llama(const std::string& text) const;
};

} // namespace engine
