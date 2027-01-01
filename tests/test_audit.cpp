// Regression tests for the C++ audit fixes (see /tmp/audit-cpp.md findings).
// Crafted GGUF files are built byte-by-byte here; every case must produce a
// clean GgufError (or a correct result), never UB / OOB / a hang.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "engine/generate.h"
#include "engine/gguf.h"
#include "engine/json.h"
#include "engine/kernels.h"
#include "engine/model.h"
#include "engine/tokenizer.h"
#include "test_harness.h"

using namespace engine;

namespace {

// ---------- tiny GGUF writer for crafted files ----------
struct Buf {
    std::vector<uint8_t> b;
    void u32(uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((v >> (8 * i)) & 0xff); }
    void u64(uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back((v >> (8 * i)) & 0xff); }
    void i64(int64_t v) { u64(static_cast<uint64_t>(v)); }
    void f32(float v) { uint32_t x; std::memcpy(&x, &v, 4); u32(x); }
    void f64(double v) { uint64_t x; std::memcpy(&x, &v, 8); u64(x); }
    void str(const std::string& s) { u64(s.size()); b.insert(b.end(), s.begin(), s.end()); }
    void raw(const std::vector<uint8_t>& v) { b.insert(b.end(), v.begin(), v.end()); }
};

struct MetaEntry { std::string key; std::vector<uint8_t> encoded; }; // type+value
MetaEntry meta_str(const std::string& k, const std::string& v) {
    Buf b; b.u32(8); b.str(v); return {k, b.b};
}
MetaEntry meta_u32(const std::string& k, uint32_t v) {
    Buf b; b.u32(4); b.u32(v); return {k, b.b};
}
MetaEntry meta_i64(const std::string& k, int64_t v) {
    Buf b; b.u32(11); b.i64(v); return {k, b.b};
}
MetaEntry meta_f32(const std::string& k, float v) {
    Buf b; b.u32(6); b.f32(v); return {k, b.b};
}
MetaEntry meta_bool_raw(const std::string& k, uint8_t v) {
    Buf b; b.u32(7); b.b.push_back(v); return {k, b.b};
}
MetaEntry meta_str_array(const std::string& k, const std::vector<std::string>& v) {
    Buf b; b.u32(9); b.u32(8); b.u64(v.size());
    for (auto& s : v) b.str(s);
    return {k, b.b};
}
MetaEntry meta_f32_array(const std::string& k, const std::vector<float>& v) {
    Buf b; b.u32(9); b.u32(6); b.u64(v.size());
    for (float x : v) b.f32(x);
    return {k, b.b};
}
MetaEntry meta_i32_array(const std::string& k, const std::vector<int32_t>& v) {
    Buf b; b.u32(9); b.u32(5); b.u64(v.size());
    for (int32_t x : v) b.u32(static_cast<uint32_t>(x));
    return {k, b.b};
}

struct TensorEntry {
    std::string name;
    std::vector<uint64_t> dims;
    uint32_t type = 0; // F32
    std::vector<uint8_t> data;
    int64_t offset_override = -1;
};
TensorEntry f32_tensor(const std::string& name, std::vector<uint64_t> dims,
                       float fill = 0.0f) {
    uint64_t n = 1;
    for (uint64_t d : dims) n *= d;
    TensorEntry t;
    t.name = name; t.dims = std::move(dims); t.type = 0;
    t.data.resize(static_cast<size_t>(n) * 4);
    for (uint64_t i = 0; i < n; ++i) std::memcpy(t.data.data() + i * 4, &fill, 4);
    return t;
}

std::string write_temp(const std::vector<uint8_t>& bytes) {
    static int counter = 0;
    auto path = std::filesystem::temp_directory_path() /
                ("diammany-audit-" + std::to_string(++counter) + "-" +
                 std::to_string(std::chrono::steady_clock::now()
                                    .time_since_epoch().count()) + ".gguf");
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    f.close();
    return path.string();
}

std::vector<uint8_t> build_gguf(const std::vector<MetaEntry>& meta,
                                std::vector<TensorEntry> tensors,
                                uint32_t alignment = 32) {
    Buf head;
    head.u32(0x46554747u); head.u32(3);
    head.u64(tensors.size()); head.u64(meta.size());
    for (auto& m : meta) { head.str(m.key); head.raw(m.encoded); }
    // Assign aligned offsets sequentially (unless overridden).
    uint64_t off = 0;
    std::vector<uint64_t> offsets;
    for (auto& t : tensors) {
        uint64_t o = t.offset_override >= 0
                         ? static_cast<uint64_t>(t.offset_override) : off;
        offsets.push_back(o);
        uint64_t end = o + t.data.size();
        off = (end + alignment - 1) / alignment * alignment;
    }
    for (size_t i = 0; i < tensors.size(); ++i) {
        head.str(tensors[i].name);
        head.u32(static_cast<uint32_t>(tensors[i].dims.size()));
        for (uint64_t d : tensors[i].dims) head.u64(d);
        head.u32(tensors[i].type);
        head.u64(offsets[i]);
    }
    while (head.b.size() % alignment) head.b.push_back(0);
    size_t data_start = head.b.size();
    size_t total = data_start;
    for (size_t i = 0; i < tensors.size(); ++i)
        total = std::max(total, data_start + static_cast<size_t>(offsets[i]) +
                                    tensors[i].data.size());
    head.b.resize(total, 0);
    for (size_t i = 0; i < tensors.size(); ++i)
        std::memcpy(head.b.data() + data_start + offsets[i],
                    tensors[i].data.data(), tensors[i].data.size());
    return head.b;
}

// A valid tiny llama model: embd 32, 1 layer, ff 64, heads 4, kv 2, hd 8.
struct ModelOpts {
    uint32_t embd = 32, ctx = 128, value_length = 0; // 0 = absent
    int norm_elems = 32;
    int bias_elems = -1; // -1 = no bias tensor
    bool rope_scaling = false, sliding = false, kquant_wq = false;
    float rope_base = 10000.0f, eps = 1e-5f;
};
std::string write_model(const ModelOpts& o) {
    std::vector<MetaEntry> meta = {
        meta_str("general.architecture", "llama"),
        meta_u32("llama.embedding_length", o.embd),
        meta_u32("llama.block_count", 1),
        meta_u32("llama.feed_forward_length", 64),
        meta_u32("llama.attention.head_count", 4),
        meta_u32("llama.attention.head_count_kv", 2),
        meta_u32("llama.context_length", o.ctx),
        meta_u32("llama.attention.key_length", 8),
        meta_f32("llama.rope.freq_base", o.rope_base),
        meta_f32("llama.attention.layer_norm_rms_epsilon", o.eps),
        meta_str("tokenizer.ggml.model", "gpt2"),
    };
    if (o.value_length)
        meta.push_back(meta_u32("llama.attention.value_length", o.value_length));
    if (o.rope_scaling)
        meta.push_back(meta_str("llama.rope.scaling.type", "yarn"));
    if (o.sliding)
        meta.push_back(meta_u32("llama.attention.sliding_window", 4096));
    std::vector<std::string> toks;
    for (int i = 0; i < 64; ++i) toks.push_back("t" + std::to_string(i));
    meta.push_back(meta_str_array("tokenizer.ggml.tokens", toks));
    meta.push_back(meta_i64("tokenizer.ggml.bos_token_id",
                            (int64_t{1} << 32) + 5)); // must not truncate to 5
    meta.push_back(meta_i64("tokenizer.ggml.eos_token_id", 3));

    uint64_t hdv = o.value_length ? o.value_length : 8;
    std::vector<TensorEntry> ts;
    ts.push_back(f32_tensor("token_embd.weight", {32, 64}, 0.01f));
    ts.push_back(f32_tensor("output_norm.weight", {32}, 1.0f));
    ts.push_back(f32_tensor("blk.0.attn_norm.weight",
                            {static_cast<uint64_t>(o.norm_elems)}, 1.0f));
    if (o.kquant_wq) {
        TensorEntry t;
        t.name = "blk.0.attn_q.weight"; t.dims = {32, 32}; t.type = 12; // Q4_K
        t.data.assign(576, 0);
        ts.push_back(t);
    } else {
        ts.push_back(f32_tensor("blk.0.attn_q.weight", {32, 32}, 0.01f));
    }
    ts.push_back(f32_tensor("blk.0.attn_k.weight", {32, 16}, 0.01f));
    ts.push_back(f32_tensor("blk.0.attn_v.weight", {32, 2 * hdv}, 0.01f));
    ts.push_back(f32_tensor("blk.0.attn_output.weight", {4 * hdv, 32}, 0.01f));
    ts.push_back(f32_tensor("blk.0.ffn_norm.weight", {32}, 1.0f));
    ts.push_back(f32_tensor("blk.0.ffn_gate.weight", {32, 64}, 0.01f));
    ts.push_back(f32_tensor("blk.0.ffn_up.weight", {32, 64}, 0.01f));
    ts.push_back(f32_tensor("blk.0.ffn_down.weight", {64, 32}, 0.01f));
    if (o.bias_elems >= 0)
        ts.push_back(f32_tensor("blk.0.attn_q.bias",
                                {static_cast<uint64_t>(o.bias_elems)}, 0.0f));
    return write_temp(build_gguf(meta, std::move(ts)));
}

template <typename F>
bool throws_gguf(F&& f) {
    try { f(); } catch (const GgufError&) { return true; } catch (...) {}
    return false;
}

} // namespace

int main(int argc, char** argv) {
    std::string fixtures = argc > 1 ? argv[1] : "tests/fixtures";

    BEGIN("audit: MetaValue double->int casts are not UB");
    {
        MetaValue v;
        v.scalar = std::numeric_limits<double>::quiet_NaN();
        CHECK(v.as_i64(7) == 7);
        CHECK(v.as_u64(9) == 9);
        v.scalar = 1e30;
        CHECK(v.as_i64(7) == 7);
        CHECK(v.as_u64(9) == 9);
        v.scalar = -1e30;
        CHECK(v.as_i64(7) == 7);
        v.scalar = -3.0;
        CHECK(v.as_u64(9) == 9);
        v.scalar = 42.9;
        CHECK(v.as_i64(7) == 42);
        CHECK(v.as_u64(9) == 42);
    }

    BEGIN("audit: tensor_bytes overflow throws (portable checked math)");
    CHECK(throws_gguf([] { tensor_bytes(TensorType::F32, UINT64_MAX / 4 + 1); }));
    CHECK(tensor_bytes(TensorType::Q8_0, 64) == 68);

    BEGIN("audit: kernel argument validation");
    {
        std::vector<uint8_t> row(34 * 2, 0);
        std::vector<float> x(64, 1.0f), out(64, 0.0f);
        CHECK(throws_gguf([&] { dequantize(TensorType::Q8_0, row.data(), out.data(), 33); }));
        CHECK(throws_gguf([&] { dot_row(TensorType::Q4_0, row.data(), x.data(), 31); }));
        CHECK(throws_gguf([&] { dequantize(TensorType::Q4_K, row.data(), out.data(), 256); }));
        CHECK(throws_gguf([&] {
            gemv(TensorType::Q8_0, row.data(), x.data(), nullptr, out.data(), 1, 33, 1);
        }));
        CHECK(throws_gguf([&] {
            embed_row(TensorType::F32, row.data(),
                      std::numeric_limits<size_t>::max() / 2, 32, out.data());
        }));
        CHECK(!dequant_supported(TensorType::Q6_K));
        CHECK(dequant_supported(TensorType::Q8_0));
    }

    BEGIN("audit: quantize_act NaN/Inf activations stay finite (AVX2 path)");
    if (cpu_has_avx2_fma()) {
        for (TensorType type : {TensorType::Q8_0, TensorType::Q4_0}) {
            size_t row_bytes = type == TensorType::Q8_0 ? 34 : 18;
            std::vector<uint8_t> W(row_bytes * 4, 0);
            for (size_t r = 0; r < 4; ++r) {
                uint16_t d = f32_to_f16(0.5f);
                W[r * row_bytes] = d & 0xff;
                W[r * row_bytes + 1] = d >> 8;
                for (size_t i = 2; i < row_bytes; ++i) W[r * row_bytes + i] = 0x11;
            }
            std::vector<float> x(32, 1.0f), out(4, 0.0f);
            x[0] = std::numeric_limits<float>::quiet_NaN();
            x[1] = std::numeric_limits<float>::infinity();
            x[2] = -std::numeric_limits<float>::infinity();
            gemv(type, W.data(), x.data(), nullptr, out.data(), 4, 32, 1);
            for (float v : out) CHECK(std::isfinite(v));
        }
    }

    BEGIN("audit: rms_norm/softmax/rope/argmax numeric edges");
    {
        float dummy = 1.0f;
        rms_norm(&dummy, &dummy, &dummy, 0, -1.0f); // no div-by-zero
        std::vector<float> s = {-std::numeric_limits<float>::infinity(),
                                -std::numeric_limits<float>::infinity()};
        softmax(s.data(), s.size());
        CHECK_NEAR(s[0], 0.5, 1e-6);
        std::vector<float> s2 = {std::numeric_limits<float>::infinity(), 0.0f,
                                 std::numeric_limits<float>::infinity()};
        softmax(s2.data(), s2.size());
        CHECK_NEAR(s2[0], 0.5, 1e-6);
        CHECK_NEAR(s2[1], 0.0, 1e-6);
        std::vector<float> v = {1, 2, 3};
        rope(v.data(), 3, 5, -100.0f, false); // invalid base: no-op
        CHECK(v[0] == 1 && v[1] == 2 && v[2] == 3);
        std::vector<float> nanv = {std::numeric_limits<float>::quiet_NaN(), 1.0f};
        CHECK(argmax(nanv.data(), 2) == 1);
        CHECK(argmax(nanv.data(), 0) == -1);
        CHECK(std::isfinite(silu(-1000.0f)));
    }

    BEGIN("audit: concurrent gemv calls are safe");
    {
        const size_t rows = 256, cols = 256;
        std::vector<float> W(rows * cols), x1(cols, 0.5f), x2(cols, -0.25f);
        for (size_t i = 0; i < W.size(); ++i) W[i] = static_cast<float>(i % 7) * 0.1f;
        std::vector<float> o1(rows), o2(rows), ref1(rows), ref2(rows);
        auto run = [&](const std::vector<float>& x, std::vector<float>& o, int th) {
            gemv(TensorType::F32, reinterpret_cast<const uint8_t*>(W.data()),
                 x.data(), nullptr, o.data(), rows, cols, th);
        };
        run(x1, ref1, 1);
        run(x2, ref2, 1);
        for (int iter = 0; iter < 20; ++iter) {
            std::thread a([&] { run(x1, o1, 4); });
            std::thread b([&] { run(x2, o2, 4); });
            a.join(); b.join();
            CHECK(o1 == ref1);
            CHECK(o2 == ref2);
        }
    }

    BEGIN("audit: JSON duplicate keys, UTF-8, numbers, stale members");
    {
        Json j; std::string err;
        CHECK(json_parse(R"({"a":1,"b":2,"a":3})", j, err));
        CHECK(j.object.size() == 2);
        CHECK(j.object[0].first == "a" && j.object[0].second.number == 3);
        // 50k keys: must not be quadratic (generous bound; O(n^2) took >>10s).
        std::string big = "{";
        for (int i = 0; i < 50000; ++i) {
            if (i) big += ",";
            big += "\"k" + std::to_string(i) + "\":" + std::to_string(i);
        }
        big += "}";
        auto t0 = std::chrono::steady_clock::now();
        Json bj;
        CHECK(json_parse(big, bj, err, 4u << 20));
        double secs = std::chrono::duration<double>(
                          std::chrono::steady_clock::now() - t0).count();
        CHECK(bj.object.size() == 50000);
        CHECK(secs < 2.0);
        // Invalid UTF-8 in a string is rejected; dump escapes it.
        std::string bad = "\"\xff\"";
        Json tmp;
        CHECK(!json_parse(bad, tmp, err));
        CHECK(json_escape(std::string("\xff")) == "\\ufffd");
        CHECK(!json_parse("[1e-999]", tmp, err)); // underflow not silent 0
        CHECK(Json::make_number(0.1).dump() == "0.1");
        Json s = Json::make_string("hello");
        s.set("a", Json::make_number(1));
        CHECK(s.is_object() && s.str.empty() && s.array.empty());
        Json a2 = Json::make_object();
        a2.push(Json::make_number(1));
        CHECK(a2.is_array() && a2.object.empty());
        // Deep programmatically-built value: dump must terminate.
        Json deep = Json::make_number(1);
        for (int i = 0; i < 500; ++i) {
            Json wrap = Json::make_array();
            wrap.push(std::move(deep));
            deep = std::move(wrap);
        }
        CHECK(!deep.dump().empty());
    }

    BEGIN("audit: crafted GGUF structural rejection");
    {
        // Duplicate metadata key.
        std::string p = write_temp(build_gguf(
            {meta_str("general.architecture", "llama"),
             meta_str("general.architecture", "llama")}, {}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Duplicate tensor name.
        p = write_temp(build_gguf({}, {f32_tensor("w", {4}), f32_tensor("w", {4})}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Overlapping tensor data (partial).
        auto t1 = f32_tensor("a", {64});
        auto t2 = f32_tensor("b", {64});
        t2.offset_override = 32;
        p = write_temp(build_gguf({}, {t1, t2}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Exact alias is allowed (tied embeddings written twice).
        auto t3 = f32_tensor("b", {64});
        t3.offset_override = 0;
        p = write_temp(build_gguf({}, {t1, t3}));
        CHECK(!throws_gguf([&] { GgufFile g(p); }));
        // Misaligned offset.
        auto t4 = f32_tensor("a", {64});
        t4.offset_override = 4;
        p = write_temp(build_gguf({}, {t4}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Wrong-typed alignment.
        p = write_temp(build_gguf({meta_str("general.alignment", "32")}, {}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Invalid bool byte.
        p = write_temp(build_gguf({meta_bool_raw("x", 2)}, {}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Header claiming 1M tensors in a 24-byte file.
        Buf h; h.u32(0x46554747u); h.u32(3); h.u64(1000000); h.u64(0);
        p = write_temp(h.b);
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Metadata array count far beyond remaining file.
        Buf m; m.u32(9); m.u32(0); m.u64(10000000); // array of U8, no data
        p = write_temp(build_gguf({{"x", m.b}}, {}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
        // Metadata array within file size but over the element budget:
        // 5M U8s in a ~5MB file must not expand into ~500MB of MetaValues.
        Buf big; big.u32(9); big.u32(0); big.u64(5ull * 1024 * 1024);
        big.b.resize(big.b.size() + 5ull * 1024 * 1024, 1);
        p = write_temp(build_gguf({{"x", big.b}}, {}));
        CHECK(throws_gguf([&] { GgufFile g(p); }));
    }

    BEGIN("audit: model load validation (critical norm/bias OOB etc.)");
    {
        std::string ok_path = write_model(ModelOpts{});
        {
            GgufFile g(ok_path);
            Tokenizer tok(g);
            CHECK(tok.bos_id() == -1); // 2^32+5 not truncated to 5
            CHECK(tok.eos_id() == 3);
            Model model(g, 64, 1);
            const float* logits = model.forward(1);
            CHECK(std::isfinite(logits[0]));
        }
        ModelOpts o;
        o.norm_elems = 1; // the critical heap-OOB case
        std::string p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.bias_elems = 1;
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.bias_elems = 32; // correct bias size loads
        p = write_model(o);
        CHECK(!throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.embd = 0xffffffffu; // config overflow / cap
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.ctx = 0xffffffffu; // KV multiplication / cap
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 1 << 24, 1); }));
        o = ModelOpts{}; o.rope_base = std::numeric_limits<float>::quiet_NaN();
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.eps = -1.0f;
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.rope_scaling = true;
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.sliding = true;
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.kquant_wq = true; // unsupported type found at load
        p = write_model(o);
        CHECK(throws_gguf([&] { GgufFile g(p); Model m(g, 64, 1); }));
        o = ModelOpts{}; o.value_length = 4; // V head dim != K head dim works
        p = write_model(o);
        CHECK(!throws_gguf([&] {
            GgufFile g(p); Model m(g, 64, 1);
            const float* l = m.forward(1);
            if (!std::isfinite(l[0])) throw GgufError("non-finite");
        }));
    }

    BEGIN("audit: tokenizer decode edges + long-input BPE is not quadratic");
    {
        std::vector<MetaEntry> meta = {
            meta_str("tokenizer.ggml.model", "llama"),
            meta_str_array("tokenizer.ggml.tokens",
                           {"<unk>", "EOS", "<0x41>", "<0x100>", "a", "aa",
                            "\xe2\x96\x81", "\xe2\x96\x81" "a"}),
            meta_f32_array("tokenizer.ggml.scores",
                           {0, 0, 0, 0, -1, 10, -1, 5}),
            meta_i32_array("tokenizer.ggml.token_type",
                           {2, 1, 6, 6, 1, 1, 1, 1}),
            meta_i64("tokenizer.ggml.eos_token_id", 1),
            meta_i64("tokenizer.ggml.unknown_token_id", 0),
        };
        std::string p = write_temp(build_gguf(meta, {}));
        GgufFile g(p);
        Tokenizer tok(g);
        CHECK(tok.decode_one(1).empty());      // EOS text suppressed
        CHECK(tok.decode_one(2) == "A");       // strict byte token
        CHECK(tok.decode_one(3).empty());      // <0x100> rejected
        CHECK(tok.encode("", false).empty());  // no dummy prefix for empty
        auto t0 = std::chrono::steady_clock::now();
        auto ids = tok.encode(std::string(50000, 'a'), false);
        double secs = std::chrono::duration<double>(
                          std::chrono::steady_clock::now() - t0).count();
        CHECK(secs < 2.0);
        CHECK(ids.size() < 26000); // "aa" merges actually happened
    }
    {
        GgufFile g(fixtures + "/tiny.gguf");
        Tokenizer tok(g);
        auto t0 = std::chrono::steady_clock::now();
        auto ids = tok.encode(std::string(100000, 'a'), false);
        double secs = std::chrono::duration<double>(
                          std::chrono::steady_clock::now() - t0).count();
        CHECK(secs < 2.0);
        CHECK(!ids.empty());
    }

    BEGIN("audit: generate params validation / top-k / no wasted forward");
    {
        GgufFile g(fixtures + "/tiny.gguf");
        Tokenizer tok(g);
        Model model(g, 256, 1);
        auto prompt = tok.encode("Hello", false);
        auto run_gen = [&](GenParams par) {
            std::string out;
            GenResult r = generate(model, tok, prompt, par,
                                   [&](const std::string& s) { out += s; return true; });
            return std::pair<std::string, GenResult>(out, r);
        };
        GenParams greedy; greedy.max_tokens = 8; greedy.temperature = 0;
        auto [g_out, g_res] = run_gen(greedy);
        GenParams nan_temp = greedy;
        nan_temp.temperature = std::numeric_limits<double>::quiet_NaN();
        auto [n_out, n_res] = run_gen(nan_temp);
        CHECK(n_out == g_out); // NaN temp == greedy, not last-token sampling
        GenParams top1 = greedy; top1.temperature = 1.0; top1.top_k = 1;
        auto [k_out, k_res] = run_gen(top1);
        CHECK(k_out == g_out);
        // No forward after the final token: pos = prompt + (tokens-1).
        CHECK(model.pos() == static_cast<int64_t>(prompt.size()) +
                                 g_res.completion_tokens - 1);
        std::vector<int32_t> too_long(300, 1);
        CHECK(throws_gguf([&] {
            generate(model, tok, too_long, greedy,
                     [](const std::string&) { return true; });
        }));
        (void)n_res; (void)k_res;
    }

    return test::summary();
}
