#pragma once
// Transformer runtime for llama/qwen2-class models, written from scratch.
// Design choices for old computers (see ENGINE_BLUEPRINT.md):
//  - weights stay memory-mapped in the GGUF file (no copy into RAM)
//  - KV cache is one flat allocation, reused; decode loop allocates nothing
//  - all scratch buffers allocated once at load
//  - fused dequantize+dot kernels; AVX2/FMA when the CPU has it, scalar else
#include <cstdint>
#include <string>
#include <vector>

#include "engine/gguf.h"

namespace engine {

struct ModelConfig {
    std::string arch;
    int64_t n_embd = 0;
    int64_t n_layer = 0;
    int64_t n_ff = 0;
    int64_t n_head = 0;
    int64_t n_head_kv = 0;
    int64_t n_ctx_train = 0;
    int64_t n_vocab = 0;
    int64_t head_dim = 0;   // attention.key_length (Q/K head dim)
    int64_t head_dim_v = 0; // attention.value_length (V head dim, = head_dim if absent)
    float rope_freq_base = 10000.0f;
    float rms_eps = 1e-5f;
    bool rope_neox = false;
};

// Threading/lifetime contract: Model borrows the GgufFile (weights stay in
// its mmap; the GgufFile must outlive the Model). One Model instance is
// single-threaded: forward() mutates KV cache/scratch/position, so concurrent
// requests need one Model each (the worker serves one request at a time).
class Model {
public:
    // max_ctx: KV cache capacity in tokens (capped by training context).
    Model(const GgufFile& gguf, int64_t max_ctx, int threads);
    const ModelConfig& config() const { return cfg_; }
    int64_t max_ctx() const { return max_ctx_; }
    int64_t pos() const { return pos_; }
    void reset() { pos_ = 0; }

    // Feed one token at the current position, return logits (vocab size).
    // The returned pointer is valid until the next call.
    const float* forward(int32_t token);
    // Feed a whole prompt; returns logits after the last token.
    const float* prefill(const std::vector<int32_t>& tokens);

    size_t kv_cache_bytes() const {
        return k_cache_.size() * 4 + v_cache_.size() * 4;
    }

private:
    struct Layer {
        const TensorInfo *attn_norm = nullptr, *wq = nullptr, *wk = nullptr,
                         *wv = nullptr, *wo = nullptr, *ffn_norm = nullptr,
                         *wgate = nullptr, *wup = nullptr, *wdown = nullptr;
        std::vector<float> bq, bk, bv; // dequantized biases, empty if none
        std::vector<float> attn_norm_w, ffn_norm_w; // dequantized norm weights
    };
    const GgufFile& gguf_;
    ModelConfig cfg_;
    int64_t max_ctx_ = 0;
    int64_t pos_ = 0;
    int threads_ = 1;
    const TensorInfo* tok_embd_ = nullptr;
    const TensorInfo* output_ = nullptr; // may equal tok_embd_ (tied)
    std::vector<float> output_norm_w_;
    std::vector<Layer> layers_;

    // KV cache: [layer][pos][n_head_kv * head_dim]
    std::vector<float> k_cache_, v_cache_;
    // Scratch (allocated once).
    std::vector<float> x_, xn_, q_, k_, v_, attn_out_, gate_, up_, hidden_, logits_, scores_;
    std::vector<float> rope_cos_, rope_sin_; // per-position rope table (head_dim/2)
};

// Index of the largest value (NaNs ignored); -1 if n == 0 or all NaN.
int32_t argmax(const float* v, size_t n);

} // namespace engine
