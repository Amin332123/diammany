// Unit + integration tests. Every kernel is checked against a naive
// reference written here, independently of the engine implementation.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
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

std::mt19937 rng(20270101);
float frand(float lo = -1.0f, float hi = 1.0f) {
    return std::uniform_real_distribution<float>(lo, hi)(rng);
}
std::vector<float> rand_vec(size_t n, float scale = 1.0f) {
    std::vector<float> v(n);
    for (auto& x : v) x = frand(-scale, scale);
    return v;
}

// Build a Q8_0 row from floats (quantize), return bytes + dequantized ref.
std::vector<uint8_t> quantize_q8_0(const std::vector<float>& w, std::vector<float>& ref) {
    size_t n = w.size();
    std::vector<uint8_t> bytes(n / 32 * 34);
    ref.resize(n);
    for (size_t b = 0; b < n / 32; ++b) {
        float amax = 0;
        for (int i = 0; i < 32; ++i) amax = std::max(amax, std::fabs(w[b * 32 + i]));
        float d = amax / 127.0f;
        uint16_t dh = f32_to_f16(d);
        float dref = f16_to_f32(dh);
        bytes[b * 34] = dh & 0xff;
        bytes[b * 34 + 1] = dh >> 8;
        for (int i = 0; i < 32; ++i) {
            int q = dref == 0 ? 0 : static_cast<int>(std::lround(w[b * 32 + i] / dref));
            q = std::max(-127, std::min(127, q));
            bytes[b * 34 + 2 + i] = static_cast<uint8_t>(static_cast<int8_t>(q));
            ref[b * 32 + i] = dref * static_cast<float>(q);
        }
    }
    return bytes;
}

std::vector<uint8_t> quantize_q4_0(const std::vector<float>& w, std::vector<float>& ref) {
    size_t n = w.size();
    std::vector<uint8_t> bytes(n / 32 * 18);
    ref.resize(n);
    for (size_t b = 0; b < n / 32; ++b) {
        float amax = 0;
        for (int i = 0; i < 32; ++i) amax = std::max(amax, std::fabs(w[b * 32 + i]));
        float d = amax / 8.0f;
        uint16_t dh = f32_to_f16(d);
        float dref = f16_to_f32(dh);
        bytes[b * 18] = dh & 0xff;
        bytes[b * 18 + 1] = dh >> 8;
        for (int i = 0; i < 16; ++i) {
            auto q = [&](float v) {
                int k = dref == 0 ? 8 : static_cast<int>(std::lround(v / dref)) + 8;
                return std::max(0, std::min(15, k));
            };
            int lo = q(w[b * 32 + i]);
            int hi = q(w[b * 32 + i + 16]);
            bytes[b * 18 + 2 + i] = static_cast<uint8_t>(lo | (hi << 4));
            ref[b * 32 + i] = dref * (lo - 8.0f);
            ref[b * 32 + i + 16] = dref * (hi - 8.0f);
        }
    }
    return bytes;
}

double naive_dot(const std::vector<float>& a, const std::vector<float>& b) {
    double s = 0;
    for (size_t i = 0; i < a.size(); ++i) s += static_cast<double>(a[i]) * b[i];
    return s;
}

// Unique temp directory per process: parallel test runs must not collide,
// and nothing is written to a fixed /tmp path (portable to Windows too).
std::filesystem::path& temp_dir() {
    static std::filesystem::path dir = [] {
        auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        std::random_device rd;
        auto d = std::filesystem::temp_directory_path() /
                 ("diammany-test-" + std::to_string(stamp) + "-" +
                  std::to_string(rd()));
        std::filesystem::create_directories(d);
        return d;
    }();
    return dir;
}

std::string write_temp(const std::string& name, const std::vector<uint8_t>& data) {
    auto path = temp_dir() / name;
    std::ofstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot write temp file: " + path.string());
    f.write(reinterpret_cast<const char*>(data.data()),
            static_cast<std::streamsize>(data.size()));
    f.close();
    if (!f) throw std::runtime_error("failed writing temp file: " + path.string());
    return path.string();
}

// Minimal GGUF builder for corrupt-metadata cases: one tensor, no metadata
// (alignment defaults to 32). Lets us corrupt single fields precisely.
std::vector<uint8_t> minimal_gguf(uint64_t dim, uint32_t type, uint64_t offset,
                                  size_t data_bytes) {
    std::vector<uint8_t> b;
    auto put = [&](const void* p, size_t n) {
        const auto* c = static_cast<const uint8_t*>(p);
        b.insert(b.end(), c, c + n);
    };
    auto u32 = [&](uint32_t v) { put(&v, 4); };
    auto u64 = [&](uint64_t v) { put(&v, 8); };
    put("GGUF", 4); u32(3); u64(1); u64(0);       // magic, version, 1 tensor, 0 kv
    u64(1); put("w", 1);                          // tensor name "w"
    u32(1); u64(dim);                             // 1 dim
    u32(type); u64(offset);
    while (b.size() % 32 != 0) b.push_back(0);    // align data start
    b.insert(b.end(), data_bytes, 0);
    return b;
}

bool throws_gguf(const std::string& path) {
    try {
        GgufFile g(path);
        return false;
    } catch (const GgufError&) {
        return true;
    }
}

std::vector<uint8_t> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f),
                                std::istreambuf_iterator<char>());
}

} // namespace

int main(int argc, char** argv) {
    std::string fixtures = argc > 1 ? argv[1] : "tests/fixtures";
    std::string real_model = argc > 2 ? argv[2] : "";

    BEGIN("f16 conversion");
    CHECK_NEAR(f16_to_f32(0x3c00), 1.0, 1e-7);
    CHECK_NEAR(f16_to_f32(0x0000), 0.0, 1e-9);
    CHECK_NEAR(f16_to_f32(0xbc00), -1.0, 1e-7);
    CHECK(std::isinf(f16_to_f32(0x7c00)));
    CHECK(f32_to_f16(1.0f) == 0x3c00);
    CHECK(f32_to_f16(-2.0f) == 0xc000);
    for (float v : {0.0f, 0.5f, -0.25f, 3.14159f, 100.0f, 0.001f, 65504.0f}) {
        float rt = f16_to_f32(f32_to_f16(v));
        CHECK_NEAR(rt, v, std::max(1e-3f, std::fabs(v) * 1e-3f));
    }
    CHECK_NEAR(bf16_to_f32(0x3f80), 1.0, 1e-7);

    BEGIN("dot_row F32 vs naive (odd sizes, zeros, large)");
    for (size_t n : {1, 3, 7, 8, 15, 16, 31, 63, 64, 100, 1023, 4096}) {
        auto w = rand_vec(n), x = rand_vec(n);
        double want = naive_dot(w, x);
        float got = dot_row(TensorType::F32,
                            reinterpret_cast<const uint8_t*>(w.data()), x.data(), n);
        CHECK_NEAR(got, want, 1e-3 + std::fabs(want) * 1e-5);
    }
    {
        auto w = rand_vec(64), x = std::vector<float>(64, 0.0f);
        CHECK_NEAR(dot_row(TensorType::F32,
                           reinterpret_cast<const uint8_t*>(w.data()), x.data(), 64),
                   0.0, 1e-9);
        auto big = rand_vec(256, 1000.0f), bx = rand_vec(256, 1000.0f);
        double want = naive_dot(big, bx);
        float got = dot_row(TensorType::F32,
                            reinterpret_cast<const uint8_t*>(big.data()), bx.data(), 256);
        CHECK_NEAR(got, want, std::fabs(want) * 1e-5 + 1e-2);
    }

    BEGIN("Q8_0 dequant + dot vs reference");
    for (size_t n : {32, 64, 320, 2048}) {
        auto w = rand_vec(n, 2.0f), x = rand_vec(n);
        std::vector<float> ref;
        auto bytes = quantize_q8_0(w, ref);
        std::vector<float> out(n);
        dequantize(TensorType::Q8_0, bytes.data(), out.data(), n);
        for (size_t i = 0; i < n; ++i) CHECK_NEAR(out[i], ref[i], 1e-6);
        double want = naive_dot(ref, x);
        float got = dot_row(TensorType::Q8_0, bytes.data(), x.data(), n);
        CHECK_NEAR(got, want, 1e-3 + std::fabs(want) * 1e-5);
    }
    { // all-zero block
        std::vector<float> w(32, 0.0f), ref, x = rand_vec(32);
        auto bytes = quantize_q8_0(w, ref);
        CHECK_NEAR(dot_row(TensorType::Q8_0, bytes.data(), x.data(), 32), 0.0, 1e-9);
    }

    BEGIN("Q4_0 dequant + dot vs reference");
    for (size_t n : {32, 64, 320, 2048}) {
        auto w = rand_vec(n, 2.0f), x = rand_vec(n);
        std::vector<float> ref;
        auto bytes = quantize_q4_0(w, ref);
        std::vector<float> out(n);
        dequantize(TensorType::Q4_0, bytes.data(), out.data(), n);
        for (size_t i = 0; i < n; ++i) CHECK_NEAR(out[i], ref[i], 1e-6);
        double want = naive_dot(ref, x);
        float got = dot_row(TensorType::Q4_0, bytes.data(), x.data(), n);
        CHECK_NEAR(got, want, 1e-3 + std::fabs(want) * 1e-5);
    }

    BEGIN("F16/BF16 dequant");
    {
        auto w = rand_vec(128);
        std::vector<uint16_t> h(128);
        for (int i = 0; i < 128; ++i) h[i] = f32_to_f16(w[i]);
        std::vector<float> out(128);
        dequantize(TensorType::F16, reinterpret_cast<const uint8_t*>(h.data()),
                   out.data(), 128);
        for (int i = 0; i < 128; ++i) CHECK_NEAR(out[i], f16_to_f32(h[i]), 1e-7);
        // BF16: bits are the top 16 bits of the F32. Reference computed by
        // zeroing the low 16 bits directly, not via bf16_to_f32().
        std::vector<uint16_t> bf(128);
        std::vector<float> want(128);
        for (int i = 0; i < 128; ++i) {
            uint32_t bits;
            std::memcpy(&bits, &w[i], 4);
            bf[i] = static_cast<uint16_t>(bits >> 16);
            uint32_t trunc = bits & 0xffff0000u;
            std::memcpy(&want[i], &trunc, 4);
        }
        dequantize(TensorType::BF16, reinterpret_cast<const uint8_t*>(bf.data()),
                   out.data(), 128);
        for (int i = 0; i < 128; ++i) CHECK_NEAR(out[i], want[i], 1e-7);
        auto x = rand_vec(128);
        CHECK_NEAR(dot_row(TensorType::BF16,
                           reinterpret_cast<const uint8_t*>(bf.data()), x.data(), 128),
                   naive_dot(want, x), 1e-4);
    }

    BEGIN("Q4_1/Q5_0/Q5_1/Q8_1 dequant + dot vs spec reference");
    {
        // Blocks built from known values; reference from the GGUF spec
        // formulas, written out here independently of kernels.cpp.
        const float d = 0.25f, m = -0.5f;
        uint16_t dh = f32_to_f16(d), mh = f32_to_f16(m);
        auto x = rand_vec(64);
        // q values 0..15 (Q4_1) / 0..31 (Q5_*) in a fixed pattern
        auto q4 = [](int i) { return (i * 7 + 3) % 16; };
        auto q5 = [](int i) { return (i * 11 + 5) % 32; };
        for (TensorType type : {TensorType::Q4_1, TensorType::Q5_0,
                                TensorType::Q5_1, TensorType::Q8_1}) {
            size_t block = type == TensorType::Q4_1 ? 20
                         : type == TensorType::Q5_0 ? 22
                         : type == TensorType::Q5_1 ? 24 : 36;
            std::vector<uint8_t> bytes(2 * block, 0);
            std::vector<float> ref(64);
            for (int blk = 0; blk < 2; ++blk) {
                uint8_t* p = bytes.data() + blk * block;
                auto set16 = [&](size_t at, uint16_t v) {
                    p[at] = v & 0xff; p[at + 1] = v >> 8;
                };
                set16(0, dh);
                if (type == TensorType::Q4_1 || type == TensorType::Q5_1) set16(2, mh);
                size_t nib = type == TensorType::Q4_1 ? 4
                           : type == TensorType::Q5_0 ? 6
                           : type == TensorType::Q5_1 ? 8 : 4;
                uint32_t qh = 0;
                for (int i = 0; i < 32; ++i) {
                    int idx = blk * 32 + i;
                    if (type == TensorType::Q8_1) {
                        int q = static_cast<int>(q5(i)) - 16;
                        p[4 + i] = static_cast<uint8_t>(static_cast<int8_t>(q));
                        ref[idx] = d * static_cast<float>(q);
                    } else if (type == TensorType::Q4_1) {
                        ref[idx] = d * static_cast<float>(q4(i)) + m;
                    } else if (type == TensorType::Q5_0) {
                        ref[idx] = d * (static_cast<float>(q5(i)) - 16.0f);
                        if (q5(i) & 16) qh |= (1u << i);
                    } else { // Q5_1
                        ref[idx] = d * static_cast<float>(q5(i)) + m;
                        if (q5(i) & 16) qh |= (1u << i);
                    }
                }
                if (type != TensorType::Q8_1) {
                    for (int i = 0; i < 16; ++i) {
                        int lo = type == TensorType::Q4_1 ? q4(i) : (q5(i) & 15);
                        int hi = type == TensorType::Q4_1 ? q4(i + 16) : (q5(i + 16) & 15);
                        p[nib + i] = static_cast<uint8_t>(lo | (hi << 4));
                    }
                    if (type == TensorType::Q5_0) std::memcpy(p + 2, &qh, 4);
                    if (type == TensorType::Q5_1) std::memcpy(p + 4, &qh, 4);
                }
            }
            std::vector<float> out(64);
            dequantize(type, bytes.data(), out.data(), 64);
            for (int i = 0; i < 64; ++i) CHECK_NEAR(out[i], ref[i], 1e-6);
            CHECK_NEAR(dot_row(type, bytes.data(), x.data(), 64),
                       naive_dot(ref, x), 1e-3);
        }
    }

    BEGIN("K-quant types are refused cleanly (Phase 1 promise)");
    for (TensorType type : {TensorType::Q2_K, TensorType::Q3_K, TensorType::Q4_K,
                            TensorType::Q5_K, TensorType::Q6_K, TensorType::Q8_K}) {
        std::vector<uint8_t> bytes(512, 0);
        std::vector<float> out(256), x(256, 0.5f);
        bool threw = false;
        std::string what;
        try { dequantize(type, bytes.data(), out.data(), 256); }
        catch (const GgufError& e) { threw = true; what = e.what(); }
        CHECK(threw);
        CHECK(what.find("not implemented") != std::string::npos);
        CHECK(what.find(tensor_type_name(type)) != std::string::npos);
        threw = false;
        try { (void)dot_row(type, bytes.data(), x.data(), 256); }
        catch (const GgufError&) { threw = true; }
        CHECK(threw);
    }

    BEGIN("gemv vs naive, thread determinism");
    {
        size_t rows = 130, cols = 96;
        auto W = rand_vec(rows * cols), x = rand_vec(cols), bias = rand_vec(rows);
        std::vector<float> out1(rows), out2(rows), out4(rows);
        gemv(TensorType::F32, reinterpret_cast<const uint8_t*>(W.data()), x.data(),
             bias.data(), out1.data(), rows, cols, 1);
        gemv(TensorType::F32, reinterpret_cast<const uint8_t*>(W.data()), x.data(),
             bias.data(), out2.data(), rows, cols, 2);
        gemv(TensorType::F32, reinterpret_cast<const uint8_t*>(W.data()), x.data(),
             nullptr, out4.data(), rows, cols, 4);
        for (size_t j = 0; j < rows; ++j) {
            double want = bias[j];
            for (size_t i = 0; i < cols; ++i) want += double(W[j * cols + i]) * x[i];
            CHECK_NEAR(out1[j], want, 1e-3);
            CHECK(out1[j] == out2[j]);            // identical for any threads
            CHECK_NEAR(out4[j], want - bias[j], 1e-3);
        }
    }

    BEGIN("gemv Q8_0/Q4_0 integer path accuracy");
    for (TensorType type : {TensorType::Q8_0, TensorType::Q4_0}) {
        size_t rows = 64, cols = 576;
        std::vector<uint8_t> W;
        std::vector<float> refW;
        for (size_t j = 0; j < rows; ++j) {
            auto w = rand_vec(cols, 0.5f);
            std::vector<float> ref;
            auto bytes = type == TensorType::Q8_0 ? quantize_q8_0(w, ref)
                                                  : quantize_q4_0(w, ref);
            W.insert(W.end(), bytes.begin(), bytes.end());
            refW.insert(refW.end(), ref.begin(), ref.end());
        }
        auto x = rand_vec(cols);
        std::vector<float> out(rows);
        gemv(type, W.data(), x.data(), nullptr, out.data(), rows, cols, 2);
        double worst_rel = 0;
        for (size_t j = 0; j < rows; ++j) {
            double want = 0;
            for (size_t i = 0; i < cols; ++i) want += double(refW[j * cols + i]) * x[i];
            worst_rel = std::max(worst_rel,
                                 std::fabs(out[j] - want) / (std::fabs(want) + 1.0));
            CHECK_NEAR(out[j], want, 0.03 * (std::fabs(want) + 1.0));
        }
        std::printf("  %s worst relative error %.4f\n", tensor_type_name(type), worst_rel);
    }

    BEGIN("rms_norm / softmax / silu / swiglu");
    {
        auto x = rand_vec(64, 3.0f), w = rand_vec(64);
        std::vector<float> out(64);
        rms_norm(x.data(), w.data(), out.data(), 64, 1e-5f);
        double ss = 0;
        for (float v : x) ss += double(v) * v;
        double scale = 1.0 / std::sqrt(ss / 64 + 1e-5);
        for (int i = 0; i < 64; ++i) CHECK_NEAR(out[i], x[i] * scale * w[i], 1e-5);
        std::vector<float> z(8, 0.0f), zo(8);
        rms_norm(z.data(), w.data(), zo.data(), 8, 1e-5f);
        for (float v : zo) CHECK(v == 0.0f);
    }
    {
        std::vector<float> s = {1000.0f, 1001.0f, 999.0f}; // large: stability
        softmax(s.data(), 3);
        double sum = s[0] + s[1] + s[2];
        CHECK_NEAR(sum, 1.0, 1e-6);
        CHECK(s[1] > s[0] && s[0] > s[2]);
        std::vector<float> one = {42.0f};
        softmax(one.data(), 1);
        CHECK_NEAR(one[0], 1.0, 1e-7);
        // Exact values vs exp() reference (incl. negatives, unequal gaps):
        // a wrong-but-monotonic softmax must fail here.
        std::vector<float> v = {-2.0f, 0.5f, 3.0f, 0.5f, -10.0f};
        std::vector<double> want(5);
        double denom = 0;
        for (int i = 0; i < 5; ++i) { want[i] = std::exp(double(v[i]) - 3.0); denom += want[i]; }
        softmax(v.data(), 5);
        for (int i = 0; i < 5; ++i) CHECK_NEAR(v[i], want[i] / denom, 1e-6);
    }
    CHECK_NEAR(silu(0.0f), 0.0, 1e-9);
    CHECK_NEAR(silu(1.0f), 1.0 / (1.0 + std::exp(-1.0)), 1e-6);
    {
        auto g = rand_vec(50), u = rand_vec(50);
        std::vector<float> out(50);
        swiglu(g.data(), u.data(), out.data(), 50);
        for (int i = 0; i < 50; ++i)
            CHECK_NEAR(out[i], g[i] / (1 + std::exp(-double(g[i]))) * u[i], 1e-5);
    }

    BEGIN("rope preserves norm, pos0 identity, both styles");
    for (bool neox : {false, true}) {
        auto v = rand_vec(64);
        auto orig = v;
        rope(v.data(), 64, 0, 10000.0f, neox);
        for (int i = 0; i < 64; ++i) CHECK_NEAR(v[i], orig[i], 1e-6);
        rope(v.data(), 64, 17, 10000.0f, neox);
        double n0 = 0, n1 = 0;
        for (int i = 0; i < 64; ++i) { n0 += double(orig[i]) * orig[i]; n1 += double(v[i]) * v[i]; }
        CHECK_NEAR(std::sqrt(n1), std::sqrt(n0), 1e-4);
        // Exact rotation vs formula: wrong angle, sign, or pairing fails.
        const size_t hd = 8, pos = 3;
        auto w = rand_vec(hd);
        auto orig2 = w;
        rope(w.data(), hd, pos, 10000.0f, neox);
        for (size_t i = 0; i < hd / 2; ++i) {
            double theta = double(pos) *
                           std::pow(10000.0, -2.0 * double(i) / double(hd));
            double c = std::cos(theta), s = std::sin(theta);
            size_t a = neox ? i : 2 * i;
            size_t b = neox ? i + hd / 2 : 2 * i + 1;
            CHECK_NEAR(w[a], orig2[a] * c - orig2[b] * s, 1e-6);
            CHECK_NEAR(w[b], orig2[a] * s + orig2[b] * c, 1e-6);
        }
    }

    BEGIN("gguf parser: tiny fixture");
    std::string tiny_path = fixtures + "/tiny.gguf";
    {
        GgufFile g(tiny_path);
        CHECK(g.version() == 3);
        CHECK(g.meta_string("general.architecture") == "llama");
        CHECK(g.meta_i64("llama.embedding_length", 0) == 64);
        CHECK(g.meta_i64("llama.block_count", 0) == 2);
        CHECK(g.tensors().size() == 20);
        const TensorInfo* emb = g.find_tensor("token_embd.weight");
        ASSERT(emb != nullptr); // next line dereferences it
        CHECK(emb->dims.size() == 2 && emb->dims[0] == 64 && emb->dims[1] == 256);
        CHECK(g.find_tensor("nope.weight") == nullptr);
        const MetaValue* toks = g.meta("tokenizer.ggml.tokens");
        CHECK(toks && toks->array.size() == 256);
    }

    BEGIN("gguf parser: corrupt files fail cleanly");
    {
        auto good = read_file(tiny_path);
        CHECK(!good.empty());
        // bad magic
        auto bad = good; bad[0] = 'X';
        CHECK(throws_gguf(write_temp("bad-magic.gguf", bad)));
        // empty / tiny
        CHECK(throws_gguf(write_temp("empty.gguf", {})));
        CHECK(throws_gguf(write_temp("tiny-file.gguf", {'G', 'G', 'U'})));
        // Truncations MUST throw. The tiny fixture's last tensor ends
        // exactly at end-of-file (no trailing padding), so every cut
        // removes header, metadata, tensor info, or tensor data the
        // parser needs. A parser that silently accepts truncated data
        // fails this test. (If the fixture is ever regenerated WITH
        // trailing padding, cuts inside that padding only may parse.)
        for (size_t cut : {size_t(10), size_t(24), size_t(40), size_t(100),
                           good.size() / 3, good.size() / 2,
                           good.size() - 10, good.size() - 1}) {
            std::vector<uint8_t> part(good.begin(),
                                      good.begin() + static_cast<long>(cut));
            CHECK(throws_gguf(write_temp("trunc.gguf", part)));
        }
        // Bad general.alignment (0 and non-power-of-two) must throw.
        {
            const std::string key = "general.alignment";
            auto it = std::search(good.begin(), good.end(), key.begin(), key.end());
            ASSERT(it != good.end());
            size_t val_at = static_cast<size_t>(it - good.begin()) + key.size() + 4;
            for (uint32_t bad_align : {0u, 3u, 8192u}) {
                auto corrupt = good;
                std::memcpy(corrupt.data() + val_at, &bad_align, 4);
                CHECK(throws_gguf(write_temp("bad-align.gguf", corrupt)));
            }
        }
        // Corrupt tensor info via minimal files: huge offset, dims far
        // bigger than the file, and unknown tensor type all throw.
        CHECK(throws_gguf(write_temp("huge-offset.gguf",
                                     minimal_gguf(32, 0, 1ull << 40, 128))));
        CHECK(throws_gguf(write_temp("huge-dim.gguf",
                                     minimal_gguf(1ull << 30, 0, 0, 128))));
        CHECK(throws_gguf(write_temp("unknown-type.gguf",
                                     minimal_gguf(32, 999, 0, 128))));
        CHECK(throws_gguf(write_temp("zero-dim.gguf",
                                     minimal_gguf(0, 0, 0, 128))));
        // ...and the same minimal file, uncorrupted, parses.
        CHECK(!throws_gguf(write_temp("minimal-ok.gguf",
                                      minimal_gguf(32, 0, 0, 128))));
        // huge tensor count in header
        auto huge = good;
        uint64_t big = 999999999ull;
        std::memcpy(huge.data() + 8, &big, 8);
        CHECK(throws_gguf(write_temp("huge-count.gguf", huge)));
        // missing file
        CHECK(throws_gguf((temp_dir() / "does-not-exist.gguf").string()));
    }

    BEGIN("tokenizer: tiny byte vocab round-trip");
    {
        GgufFile g(tiny_path);
        Tokenizer tok(g);
        CHECK(tok.ok());
        CHECK(tok.vocab_size() == 256);
        auto ids = tok.encode("Hello, world!", false);
        CHECK(tok.decode(ids) == "Hello, world!");
        auto ids2 = tok.encode("Numbers 123 and symbols #$% and\nnewline", false);
        CHECK(tok.decode(ids2) == "Numbers 123 and symbols #$% and\nnewline");
        // Multi-byte UTF-8 survives the byte vocab round-trip.
        const std::string uni = "caf\xc3\xa9 \xe2\x98\x80 \xf0\x9f\x98\x80";
        CHECK(tok.decode(tok.encode(uni, false)) == uni);
        // Chat prompt (plain format: tiny vocab has no <|im_start|>) keeps
        // role + content, in order, and ends ready for the assistant.
        auto chat_ids = build_chat_prompt(
            tok, {{"system", "Be brief."}, {"user", "Hi there"}});
        std::string chat_text = tok.decode(chat_ids);
        CHECK(chat_text.find("Be brief.") != std::string::npos);
        CHECK(chat_text.find("Hi there") != std::string::npos);
        CHECK(chat_text.find("Be brief.") < chat_text.find("Hi there"));
    }

    BEGIN("sampling: greedy + seeded temperature are reproducible");
    {
        GgufFile g(tiny_path);
        Tokenizer tok(g);
        auto prompt = tok.encode("Hello", false);
        auto run_gen = [&](double temp, uint64_t seed) {
            Model model(g, 512, 1);
            GenParams p;
            p.max_tokens = 16;
            p.temperature = temp;
            p.seed = seed;
            std::string out;
            GenResult r = generate(model, tok, prompt, p,
                                   [&](const std::string& piece) {
                                       out += piece;
                                       return true;
                                   });
            CHECK(r.completion_tokens <= 16);
            CHECK(r.finish_reason == "stop" || r.finish_reason == "length");
            return out;
        };
        CHECK(run_gen(0.0, 42) == run_gen(0.0, 999)); // greedy ignores seed
        CHECK(run_gen(0.8, 7) == run_gen(0.8, 7));    // same seed, same text
        CHECK(run_gen(2.0, 7) == run_gen(2.0, 7));    // high temp still seeded
    }

    BEGIN("transformer vs Python reference (tiny model)");
    {
        // Parse expected JSON minimally (numbers only).
        std::ifstream f(fixtures + "/tiny_expected.json");
        std::string json((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
        CHECK(!json.empty());
        auto parse_array = [&](const std::string& key) {
            std::vector<double> vals;
            size_t a = json.find(key);
            if (a == std::string::npos) return vals; // size CHECK below fails
            a = json.find('[', a);
            if (a == std::string::npos) return vals;
            size_t b = json.find(']', a);
            if (b == std::string::npos || b <= a) return vals;
            std::string inside = json.substr(a + 1, b - a - 1);
            const char* p = inside.c_str();
            while (*p) {
                char* end = nullptr;
                double v = std::strtod(p, &end);
                if (end == p) break;
                vals.push_back(v);
                p = end;
                while (*p == ',' || *p == ' ') ++p;
            }
            return vals;
        };
        auto want_logits = parse_array("\"logits\"");
        auto want_greedy = parse_array("\"greedy20\"");
        ASSERT(want_logits.size() == 256); // indexed below
        ASSERT(want_greedy.size() == 20);

        GgufFile g(tiny_path);
        Model model(g, 512, 1);
        std::vector<int32_t> prompt = {72, 101, 108, 108, 111};
        const float* logits = model.prefill(prompt);
        double max_diff = 0;
        for (size_t i = 0; i < 256; ++i) {
            CHECK(std::isfinite(logits[i]));
            max_diff = std::max(max_diff, std::fabs(double(logits[i]) - want_logits[i]));
        }
        std::printf("  max |logit diff| vs Python reference: %.3g\n", max_diff);
        CHECK(max_diff < 1e-3);
        CHECK(argmax(logits, 256) == static_cast<int32_t>(want_greedy[0]));

        // greedy 20 steps must match reference exactly; also 2 threads same
        for (int threads : {1, 2}) {
            Model m(g, 512, threads);
            const float* lg = m.prefill(prompt);
            for (int step = 0; step < 20; ++step) {
                int32_t nxt = argmax(lg, 256);
                CHECK(nxt == static_cast<int32_t>(want_greedy[step]));
                lg = m.forward(nxt);
            }
        }
        // determinism: same run twice
        Model m1(g, 512, 2), m2(g, 512, 2);
        const float* l1 = m1.prefill(prompt);
        std::vector<float> copy1(l1, l1 + 256);
        const float* l2 = m2.prefill(prompt);
        for (int i = 0; i < 256; ++i) CHECK(copy1[i] == l2[i]);
        // context overflow is a clean error
        Model small(g, 6, 1);
        small.prefill(prompt);
        small.forward(65);
        bool threw = false;
        try { small.forward(66); } catch (const GgufError&) { threw = true; }
        CHECK(threw);
        // bad token id is a clean error
        threw = false;
        try { Model m(g, 512, 1); m.forward(9999); } catch (const GgufError&) { threw = true; }
        CHECK(threw);
    }

    if (!real_model.empty()) {
        BEGIN("real model: parse + tokenizer + generate");
        GgufFile g(real_model);
        std::printf("  arch=%s name=%s tensors=%zu file=%.1fMB\n",
                    g.meta_string("general.architecture").c_str(),
                    g.meta_string("general.name").c_str(), g.tensors().size(),
                    g.file_size() / 1e6);
        Tokenizer tok(g);
        CHECK(tok.ok());
        std::printf("  tokenizer model=%s vocab=%zu bos=%d eos=%d add_bos=%d\n",
                    tok.model().c_str(), tok.vocab_size(), tok.bos_id(),
                    tok.eos_id(), tok.add_bos() ? 1 : 0);
        for (const char* s : {"Hello, world!", "The capital of France is Paris.",
                              "Numbers: 12345 and 3.14", "Don't stop believing",
                              "  leading and  double  spaces\nnew line"}) {
            auto ids = tok.encode(s, false);
            std::string back = tok.decode(ids);
            if (back != s)
                std::printf("  round-trip mismatch: '%s' -> '%s'\n", s, back.c_str());
            CHECK(back == s);
        }
        Model model(g, 512, 2);
        auto prompt = tok.encode("The capital of France is", false);
        const float* logits = model.prefill(prompt);
        std::string gen;
        for (int i = 0; i < 24; ++i) {
            int32_t nxt = argmax(logits, static_cast<size_t>(model.config().n_vocab));
            if (nxt == tok.eos_id()) break;
            gen += tok.decode_one(nxt);
            logits = model.forward(nxt);
        }
        std::printf("  greedy continuation: '%s'\n", gen.c_str());
        CHECK(!gen.empty());
    }

    {
        BEGIN("json parser/writer");
        Json j; std::string err;
        CHECK(json_parse(R"({"model":"x","messages":[{"role":"user","content":"hi \"there\"\nline2"}],"max_tokens":64,"temperature":0.7,"stream":true,"nothing":null})", j, err));
        CHECK(j.get_string("model") == "x");
        CHECK(j.get_number("max_tokens", 0) == 64);
        CHECK(j.get_bool("stream", false));
        CHECK(j.find("nothing") && j.find("nothing")->is_null());
        const Json* msgs = j.find("messages");
        ASSERT(msgs && msgs->is_array() && msgs->array.size() == 1);
        CHECK(msgs->array[0].get_string("content") == "hi \"there\"\nline2");
        // round-trip
        Json j2; CHECK(json_parse(j.dump(), j2, err));
        CHECK(j2.dump() == j.dump());
        // unicode escapes incl. surrogate pair (emoji) + \u00e9
        Json u; CHECK(json_parse(R"("caf\u00e9 \ud83d\ude00")", u, err));
        CHECK(u.str == "caf\xc3\xa9 \xf0\x9f\x98\x80");
        CHECK(json_parse(u.dump(), j2, err) && j2.str == u.str);
        // numbers
        Json n; CHECK(json_parse("[0,-1,3.14,1e3,-2.5E-2,123456789]", n, err));
        CHECK(n.array[2].number == 3.14);
        CHECK(n.array[3].number == 1000.0);
        CHECK(Json::make_number(64).dump() == "64");
        // building + escaping
        Json o = Json::make_object();
        o.set("a", Json::make_string("x\"y\\z\x01"));
        o.set("n", Json::make_number(3));
        CHECK(json_parse(o.dump(), j2, err));
        CHECK(j2.get_string("a") == "x\"y\\z\x01");
        // malformed inputs fail cleanly
        for (const char* bad : {"", "{", "[1,]", "{\"a\":}", "{\"a\":1}x", "\"unterminated",
                                "[01]", "tru", "{\"a\" 1}", "\"bad\\q\"", "\"\\ud800\"",
                                "\"\\udc00\"", "[1e999]", "{'a':1}", "[1 2]", "nul"}) {
            Json b; std::string e;
            CHECK(!json_parse(bad, b, e));
            CHECK(!e.empty());
        }
        // depth + size limits
        std::string deep(200, '[');
        Json b; CHECK(!json_parse(deep, b, err));
        CHECK(!json_parse(std::string(100, ' '), b, err, 10));
        // empty containers / whitespace
        CHECK(json_parse("  { } ", j2, err) && j2.is_object());
        CHECK(json_parse("\n[ ]\t", j2, err) && j2.is_array());
    }

    std::error_code ec;
    std::filesystem::remove_all(temp_dir(), ec); // best-effort cleanup
    return test::summary();
}
