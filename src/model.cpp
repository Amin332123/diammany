#include "engine/model.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

#include "engine/kernels.h"

namespace engine {
namespace {

const TensorInfo* need(const GgufFile& g, const std::string& name) {
    const TensorInfo* t = g.find_tensor(name);
    if (!t) throw GgufError("model is missing required tensor: " + name);
    return t;
}

std::vector<float> dequant_all(const TensorInfo& t) {
    if (t.n_elems > (1ull << 26))
        throw GgufError("tensor " + t.name + " too large to dequantize");
    std::vector<float> out(static_cast<size_t>(t.n_elems));
    dequantize(t.type, t.data, out.data(), out.size());
    return out;
}

// Exact 1-D size check BEFORE dequantizing (norms/biases): a short tensor
// must never reach rms_norm/gemv, which read the full expected length.
void check_vec(const TensorInfo& t, uint64_t n, const char* what) {
    if (t.dims.size() != 1 || t.dims[0] != n || t.n_elems != n)
        throw GgufError(std::string("tensor ") + t.name + " (" + what +
                        ") has unexpected size (expected " + std::to_string(n) +
                        " elements)");
}

void check_supported(const TensorInfo& t) {
    if (!dequant_supported(t.type))
        throw GgufError("tensor " + t.name + " has type " +
                        tensor_type_name(t.type) +
                        " which this engine cannot run yet (Phase 1)");
}

uint64_t checked_mul(uint64_t a, uint64_t b, const char* what) {
    if (a != 0 && b > UINT64_MAX / a)
        throw GgufError(std::string("model dimension overflow in ") + what);
    return a * b;
}

void check_dim(int64_t v, int64_t cap, const char* name) {
    if (v <= 0 || v > cap)
        throw GgufError(std::string("model metadata ") + name + "=" +
                        std::to_string(v) + " is outside the supported range (1.." +
                        std::to_string(cap) + ")");
}

void check_shape(const TensorInfo& t, uint64_t cols, uint64_t rows, const char* what) {
    if (t.dims.size() != 2 || t.dims[0] != cols || t.dims[1] != rows)
        throw GgufError(std::string("tensor ") + t.name + " (" + what +
                        ") has unexpected shape");
}

} // namespace

Model::Model(const GgufFile& gguf, int64_t max_ctx, int threads)
    : gguf_(gguf), threads_(std::max(1, std::min(threads, 64))) {
    cfg_.arch = gguf.meta_string("general.architecture", "");
    if (cfg_.arch != "llama" && cfg_.arch != "qwen2")
        throw GgufError("unsupported architecture '" + cfg_.arch +
                        "' (Phase 0 supports llama and qwen2 class models)");
    const std::string p = cfg_.arch + ".";
    cfg_.n_embd = gguf.meta_i64(p + "embedding_length", 0);
    cfg_.n_layer = gguf.meta_i64(p + "block_count", 0);
    cfg_.n_ff = gguf.meta_i64(p + "feed_forward_length", 0);
    cfg_.n_head = gguf.meta_i64(p + "attention.head_count", 0);
    cfg_.n_head_kv = gguf.meta_i64(p + "attention.head_count_kv", cfg_.n_head);
    cfg_.n_ctx_train = gguf.meta_i64(p + "context_length", 2048);
    cfg_.rope_freq_base =
        static_cast<float>(gguf.meta_f64(p + "rope.freq_base", 10000.0));
    cfg_.rms_eps = static_cast<float>(
        gguf.meta_f64(p + "attention.layer_norm_rms_epsilon", 1e-5));
    cfg_.rope_neox = (cfg_.arch == "qwen2");
    // Sanity caps (generous vs real models) so crafted metadata cannot
    // overflow size arithmetic or force absurd allocations.
    check_dim(cfg_.n_embd, 1 << 20, "embedding_length");
    check_dim(cfg_.n_layer, 512, "block_count");
    check_dim(cfg_.n_ff, 1 << 20, "feed_forward_length");
    check_dim(cfg_.n_head, 4096, "attention.head_count");
    check_dim(cfg_.n_head_kv, 4096, "attention.head_count_kv");
    check_dim(cfg_.n_ctx_train, 1 << 24, "context_length");
    if (!std::isfinite(cfg_.rope_freq_base) || cfg_.rope_freq_base <= 0 ||
        cfg_.rope_freq_base > 1e9f)
        throw GgufError("invalid rope.freq_base in model metadata");
    if (!std::isfinite(cfg_.rms_eps) || cfg_.rms_eps <= 0 || cfg_.rms_eps > 1.0f)
        throw GgufError("invalid attention.layer_norm_rms_epsilon in model metadata");
    // Features we do not implement must fail loudly at load, not silently
    // produce wrong output.
    if (const MetaValue* sw = gguf.meta(p + "attention.sliding_window")) {
        if (sw->as_i64(0) > 0)
            throw GgufError("sliding-window attention models are not supported yet");
    }
    {
        std::string scaling = gguf.meta_string(p + "rope.scaling.type", "");
        if (!scaling.empty() && scaling != "none")
            throw GgufError("rope scaling type '" + scaling +
                            "' is not supported yet");
        if (const MetaValue* fs = gguf.meta(p + "rope.freq_scale")) {
            double v = fs->as_f64(1.0);
            if (!std::isfinite(v) || v != 1.0)
                throw GgufError("rope.freq_scale != 1 is not supported yet");
        }
    }
    if (cfg_.n_embd % cfg_.n_head != 0)
        throw GgufError("embedding_length not divisible by head_count");
    cfg_.head_dim = gguf.meta_i64(p + "attention.key_length", cfg_.n_embd / cfg_.n_head);
    cfg_.head_dim_v =
        gguf.meta_i64(p + "attention.value_length", cfg_.head_dim);
    check_dim(cfg_.head_dim, 4096, "attention.key_length");
    check_dim(cfg_.head_dim_v, 4096, "attention.value_length");
    if (cfg_.head_dim % 2 != 0)
        throw GgufError("invalid head dimension (key_length must be even)");
    if (cfg_.n_head % cfg_.n_head_kv != 0)
        throw GgufError("head_count not divisible by head_count_kv");

    tok_embd_ = need(gguf, "token_embd.weight");
    if (tok_embd_->dims.size() != 2 || tok_embd_->dims[0] != static_cast<uint64_t>(cfg_.n_embd))
        throw GgufError("token_embd.weight has unexpected shape");
    if (tok_embd_->dims[1] == 0 || tok_embd_->dims[1] > (1ull << 22))
        throw GgufError("vocab size in token_embd.weight is outside the supported range");
    cfg_.n_vocab = static_cast<int64_t>(tok_embd_->dims[1]);
    check_supported(*tok_embd_);
    output_ = gguf.find_tensor("output.weight");
    if (!output_) output_ = tok_embd_; // tied embeddings
    check_shape(*output_, static_cast<uint64_t>(cfg_.n_embd),
                static_cast<uint64_t>(cfg_.n_vocab), "output");
    check_supported(*output_);
    {
        const TensorInfo& on = *need(gguf, "output_norm.weight");
        check_vec(on, static_cast<uint64_t>(cfg_.n_embd), "output_norm");
        check_supported(on);
        output_norm_w_ = dequant_all(on);
    }

    const uint64_t E = static_cast<uint64_t>(cfg_.n_embd);
    const uint64_t Q = checked_mul(static_cast<uint64_t>(cfg_.n_head),
                                   static_cast<uint64_t>(cfg_.head_dim), "Q size");
    const uint64_t KV = checked_mul(static_cast<uint64_t>(cfg_.n_head_kv),
                                    static_cast<uint64_t>(cfg_.head_dim), "KV size");
    const uint64_t KVv = checked_mul(static_cast<uint64_t>(cfg_.n_head_kv),
                                     static_cast<uint64_t>(cfg_.head_dim_v), "V size");
    const uint64_t Qv = checked_mul(static_cast<uint64_t>(cfg_.n_head),
                                    static_cast<uint64_t>(cfg_.head_dim_v), "attn out size");
    const uint64_t F = static_cast<uint64_t>(cfg_.n_ff);
    if (Q > (1ull << 22) || KV > (1ull << 22) || KVv > (1ull << 22) ||
        Qv > (1ull << 22))
        throw GgufError("attention dimensions are unreasonably large");
    layers_.resize(static_cast<size_t>(cfg_.n_layer));
    for (int64_t i = 0; i < cfg_.n_layer; ++i) {
        Layer& L = layers_[static_cast<size_t>(i)];
        std::string b = "blk." + std::to_string(i) + ".";
        L.attn_norm = need(gguf, b + "attn_norm.weight");
        L.wq = need(gguf, b + "attn_q.weight");
        L.wk = need(gguf, b + "attn_k.weight");
        L.wv = need(gguf, b + "attn_v.weight");
        L.wo = need(gguf, b + "attn_output.weight");
        L.ffn_norm = need(gguf, b + "ffn_norm.weight");
        L.wgate = need(gguf, b + "ffn_gate.weight");
        L.wup = need(gguf, b + "ffn_up.weight");
        L.wdown = need(gguf, b + "ffn_down.weight");
        check_shape(*L.wq, E, Q, "attn_q");
        check_shape(*L.wk, E, KV, "attn_k");
        check_shape(*L.wv, E, KVv, "attn_v");
        check_shape(*L.wo, Qv, E, "attn_output");
        check_shape(*L.wgate, E, F, "ffn_gate");
        check_shape(*L.wup, E, F, "ffn_up");
        check_shape(*L.wdown, F, E, "ffn_down");
        check_vec(*L.attn_norm, E, "attn_norm");
        check_vec(*L.ffn_norm, E, "ffn_norm");
        for (const TensorInfo* w : {L.wq, L.wk, L.wv, L.wo, L.wgate, L.wup,
                                    L.wdown, L.attn_norm, L.ffn_norm})
            check_supported(*w);
        L.attn_norm_w = dequant_all(*L.attn_norm);
        L.ffn_norm_w = dequant_all(*L.ffn_norm);
        if (const TensorInfo* t = gguf.find_tensor(b + "attn_q.bias")) {
            check_vec(*t, Q, "attn_q.bias"); check_supported(*t);
            L.bq = dequant_all(*t);
        }
        if (const TensorInfo* t = gguf.find_tensor(b + "attn_k.bias")) {
            check_vec(*t, KV, "attn_k.bias"); check_supported(*t);
            L.bk = dequant_all(*t);
        }
        if (const TensorInfo* t = gguf.find_tensor(b + "attn_v.bias")) {
            check_vec(*t, KVv, "attn_v.bias"); check_supported(*t);
            L.bv = dequant_all(*t);
        }
    }

    max_ctx_ = std::min<int64_t>(max_ctx, cfg_.n_ctx_train);
    if (max_ctx_ <= 0) throw GgufError("max context must be positive");
    // Checked KV sizing with a hard byte budget: crafted context_length /
    // dims must not wrap to a small cache or OOM-kill a low-end machine.
    uint64_t kv_elems = checked_mul(
        checked_mul(static_cast<uint64_t>(cfg_.n_layer),
                    static_cast<uint64_t>(max_ctx_), "KV cache"),
        KV, "KV cache");
    uint64_t vv_elems = checked_mul(
        checked_mul(static_cast<uint64_t>(cfg_.n_layer),
                    static_cast<uint64_t>(max_ctx_), "V cache"),
        KVv, "V cache");
    constexpr uint64_t kMaxKvBytes = 16ull << 30; // 16 GiB, generous for target PCs
    if (kv_elems > kMaxKvBytes / 4 || vv_elems > kMaxKvBytes / 4 ||
        kv_elems + vv_elems > kMaxKvBytes / 4)
        throw GgufError("KV cache for ctx " + std::to_string(max_ctx_) +
                        " would exceed the memory budget; lower --ctx");
    try {
        k_cache_.assign(static_cast<size_t>(kv_elems), 0.0f);
        v_cache_.assign(static_cast<size_t>(vv_elems), 0.0f);
        x_.resize(static_cast<size_t>(cfg_.n_embd));
        xn_.resize(static_cast<size_t>(cfg_.n_embd));
        q_.resize(static_cast<size_t>(Q));
        k_.resize(static_cast<size_t>(KV));
        v_.resize(static_cast<size_t>(KVv));
        attn_out_.resize(static_cast<size_t>(Qv));
        gate_.resize(static_cast<size_t>(F));
        up_.resize(static_cast<size_t>(F));
        hidden_.resize(static_cast<size_t>(F));
        logits_.resize(static_cast<size_t>(cfg_.n_vocab));
        scores_.resize(static_cast<size_t>(max_ctx_));
        rope_cos_.resize(static_cast<size_t>(cfg_.head_dim) / 2);
        rope_sin_.resize(static_cast<size_t>(cfg_.head_dim) / 2);
    } catch (const std::bad_alloc&) {
        throw GgufError("not enough RAM to allocate KV cache/scratch for this "
                        "model and context; lower --ctx or use a smaller model");
    }
}

const float* Model::forward(int32_t token) {
    if (token < 0 || token >= cfg_.n_vocab)
        throw GgufError("token id out of range: " + std::to_string(token));
    if (pos_ >= max_ctx_)
        throw GgufError("context full (" + std::to_string(max_ctx_) +
                        " tokens); start a new conversation or raise --ctx");
    const size_t E = static_cast<size_t>(cfg_.n_embd);
    const size_t HD = static_cast<size_t>(cfg_.head_dim);
    const size_t HDv = static_cast<size_t>(cfg_.head_dim_v);
    const size_t KV = static_cast<size_t>(cfg_.n_head_kv) * HD;
    const size_t KVv = static_cast<size_t>(cfg_.n_head_kv) * HDv;
    const size_t group = static_cast<size_t>(cfg_.n_head / cfg_.n_head_kv);
    const float attn_scale = 1.0f / std::sqrt(static_cast<float>(HD));

    // Rope table for this position, computed once (same math as kernels'
    // rope()) instead of pow/cos/sin per head per layer.
    for (size_t i = 0; i < HD / 2; ++i) {
        double theta = static_cast<double>(pos_) *
                       std::pow(static_cast<double>(cfg_.rope_freq_base),
                                -2.0 * static_cast<double>(i) /
                                    static_cast<double>(HD));
        rope_cos_[i] = static_cast<float>(std::cos(theta));
        rope_sin_[i] = static_cast<float>(std::sin(theta));
    }
    auto apply_rope = [&](float* v) {
        size_t half = HD / 2;
        for (size_t i = 0; i < half; ++i) {
            size_t a = cfg_.rope_neox ? i : 2 * i;
            size_t b = cfg_.rope_neox ? i + half : 2 * i + 1;
            float va = v[a], vb = v[b];
            v[a] = va * rope_cos_[i] - vb * rope_sin_[i];
            v[b] = va * rope_sin_[i] + vb * rope_cos_[i];
        }
    };

    embed_row(tok_embd_->type, tok_embd_->data, static_cast<size_t>(token), E, x_.data());

    for (int64_t li = 0; li < cfg_.n_layer; ++li) {
        const Layer& L = layers_[static_cast<size_t>(li)];
        rms_norm(x_.data(), L.attn_norm_w.data(), xn_.data(), E, cfg_.rms_eps);
        gemv(L.wq->type, L.wq->data, xn_.data(), L.bq.empty() ? nullptr : L.bq.data(),
             q_.data(), static_cast<size_t>(cfg_.n_head) * HD, E, threads_);
        gemv(L.wk->type, L.wk->data, xn_.data(), L.bk.empty() ? nullptr : L.bk.data(),
             k_.data(), KV, E, threads_);
        gemv(L.wv->type, L.wv->data, xn_.data(), L.bv.empty() ? nullptr : L.bv.data(),
             v_.data(), KVv, E, threads_);
        for (int64_t h = 0; h < cfg_.n_head; ++h)
            apply_rope(q_.data() + static_cast<size_t>(h) * HD);
        for (int64_t h = 0; h < cfg_.n_head_kv; ++h)
            apply_rope(k_.data() + static_cast<size_t>(h) * HD);

        size_t layer_off = static_cast<size_t>(li) * static_cast<size_t>(max_ctx_);
        std::memcpy(k_cache_.data() + (layer_off + static_cast<size_t>(pos_)) * KV,
                    k_.data(), KV * 4);
        std::memcpy(v_cache_.data() + (layer_off + static_cast<size_t>(pos_)) * KVv,
                    v_.data(), KVv * 4);

        // Grouped-query attention over positions 0..pos_ (causal by construction).
        // Double accumulation kept (identical results); base pointers hoisted.
        const float* k_layer = k_cache_.data() + layer_off * KV;
        const float* v_layer = v_cache_.data() + layer_off * KVv;
        for (int64_t h = 0; h < cfg_.n_head; ++h) {
            size_t kv_head = static_cast<size_t>(h) / group;
            const float* qh = q_.data() + static_cast<size_t>(h) * HD;
            const float* kh = k_layer + kv_head * HD;
            for (int64_t t = 0; t <= pos_; ++t, kh += KV) {
                double s = 0;
                for (size_t d = 0; d < HD; ++d) s += static_cast<double>(qh[d]) * kh[d];
                scores_[static_cast<size_t>(t)] = static_cast<float>(s) * attn_scale;
            }
            softmax(scores_.data(), static_cast<size_t>(pos_) + 1);
            float* oh = attn_out_.data() + static_cast<size_t>(h) * HDv;
            std::memset(oh, 0, HDv * 4);
            const float* vh = v_layer + kv_head * HDv;
            for (int64_t t = 0; t <= pos_; ++t, vh += KVv) {
                float w = scores_[static_cast<size_t>(t)];
                for (size_t d = 0; d < HDv; ++d) oh[d] += w * vh[d];
            }
        }
        gemv(L.wo->type, L.wo->data, attn_out_.data(), nullptr, xn_.data(), E,
             static_cast<size_t>(cfg_.n_head) * HDv, threads_);
        for (size_t i = 0; i < E; ++i) x_[i] += xn_[i];

        rms_norm(x_.data(), L.ffn_norm_w.data(), xn_.data(), E, cfg_.rms_eps);
        gemv(L.wgate->type, L.wgate->data, xn_.data(), nullptr, gate_.data(),
             static_cast<size_t>(cfg_.n_ff), E, threads_);
        gemv(L.wup->type, L.wup->data, xn_.data(), nullptr, up_.data(),
             static_cast<size_t>(cfg_.n_ff), E, threads_);
        swiglu(gate_.data(), up_.data(), hidden_.data(), static_cast<size_t>(cfg_.n_ff));
        gemv(L.wdown->type, L.wdown->data, hidden_.data(), nullptr, xn_.data(), E,
             static_cast<size_t>(cfg_.n_ff), threads_);
        for (size_t i = 0; i < E; ++i) x_[i] += xn_[i];
    }

    rms_norm(x_.data(), output_norm_w_.data(), xn_.data(), E, cfg_.rms_eps);
    gemv(output_->type, output_->data, xn_.data(), nullptr, logits_.data(),
         static_cast<size_t>(cfg_.n_vocab), E, threads_);
    ++pos_;
    return logits_.data();
}

const float* Model::prefill(const std::vector<int32_t>& tokens) {
    if (tokens.empty()) throw GgufError("empty prompt");
    const float* logits = nullptr;
    for (int32_t t : tokens) logits = forward(t);
    return logits;
}

int32_t argmax(const float* v, size_t n) {
    size_t best = n; // sentinel: none yet (all NaN / empty)
    for (size_t i = 0; i < n; ++i) {
        if (std::isnan(v[i])) continue;
        if (best == n || v[i] > v[best]) best = i;
    }
    return best == n ? -1 : static_cast<int32_t>(best);
}

} // namespace engine
