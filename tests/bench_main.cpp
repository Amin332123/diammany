// Micro-benchmarks: GEMV bandwidth by type.
//
// Honest-number caveats: the F32 working set here is 4096x2048x4 = 32 MB,
// so it measures a cache+RAM mix, not pure RAM bandwidth; quantized types
// read far fewer bytes and may sit partly in cache. Treat GB/s as a
// same-machine comparison between types/threads, not a hardware spec.
// We report best AND median of 7 runs, and validate the result against a
// naive dequantize+dot once before timing (a fast wrong answer is worth
// nothing). Threads 1/2 only: that is the design target (old PCs).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "engine/kernels.h"

using namespace engine;

static bool validate(TensorType type, size_t cols,
                     const std::vector<uint8_t>& W,
                     const std::vector<float>& x, const std::vector<float>& out) {
    // Naive reference for row 0: dequantize, then plain double dot.
    size_t row_bytes = static_cast<size_t>(tensor_bytes(type, cols));
    std::vector<float> row(cols);
    dequantize(type, W.data(), row.data(), cols);
    (void)row_bytes;
    double want = 0;
    for (size_t i = 0; i < cols; ++i) want += double(row[i]) * x[i];
    bool ok = std::isfinite(out[0]) &&
              std::fabs(out[0] - want) <= 0.03 * (std::fabs(want) + 1.0);
    if (!ok)
        std::printf("  VALIDATION FAILED %s: got %.6f want %.6f\n",
                    tensor_type_name(type), out[0], want);
    return ok;
}

static double bench_gemv(TensorType type, size_t rows, size_t cols, int threads,
                         const std::vector<uint8_t>& W, const std::vector<float>& x,
                         bool& ok) {
    std::vector<float> out(rows);
    gemv(type, W.data(), x.data(), nullptr, out.data(), rows, cols, threads); // warm
    ok = validate(type, cols, W, x, out) && ok;
    std::vector<double> times;
    for (int rep = 0; rep < 7; ++rep) {
        auto t0 = std::chrono::steady_clock::now();
        gemv(type, W.data(), x.data(), nullptr, out.data(), rows, cols, threads);
        auto t1 = std::chrono::steady_clock::now();
        times.push_back(std::chrono::duration<double>(t1 - t0).count());
    }
    std::sort(times.begin(), times.end());
    double best = times.front();
    double median = times[times.size() / 2];
    double bytes = static_cast<double>(tensor_bytes(type, rows * cols));
    double checksum = out[0] + out[rows - 1];
    if (!std::isfinite(checksum)) ok = false;
    std::printf("  %-5s rows=%5zu cols=%5zu threads=%d  best %8.2f ms (%6.2f GB/s)"
                "  median %8.2f ms (%6.2f GB/s)  (checksum %.3f)\n",
                tensor_type_name(type), rows, cols, threads,
                best * 1e3, bytes / best / 1e9,
                median * 1e3, bytes / median / 1e9, checksum);
    return bytes / median / 1e9;
}

int main() {
    std::mt19937 rng(7);
    std::printf("AVX2+FMA available: %s\n", cpu_has_avx2_fma() ? "yes" : "no");
    // Sizes like a 0.5B-class model layer stack: 4096x2048-ish GEMVs.
    const size_t rows = 4096, cols = 2048;
    std::vector<float> x(cols);
    for (auto& v : x) v = std::uniform_real_distribution<float>(-1, 1)(rng);
    bool ok = true;

    {
        std::vector<float> Wf(rows * cols);
        for (auto& v : Wf) v = std::uniform_real_distribution<float>(-0.1f, 0.1f)(rng);
        std::vector<uint8_t> W(Wf.size() * 4);
        std::memcpy(W.data(), Wf.data(), W.size());
        for (int t : {1, 2}) bench_gemv(TensorType::F32, rows, cols, t, W, x, ok);
    }
    for (TensorType type : {TensorType::Q8_0, TensorType::Q4_0}) {
        size_t bytes = static_cast<size_t>(tensor_bytes(type, rows * cols));
        std::vector<uint8_t> W(bytes);
        for (auto& b : W) b = static_cast<uint8_t>(rng());
        // make scales small/sane so checksum is finite
        size_t block_bytes = type == TensorType::Q8_0 ? 34 : 18;
        for (size_t off = 0; off + 1 < bytes; off += block_bytes) {
            uint16_t h = f32_to_f16(0.01f);
            W[off] = h & 0xff;
            W[off + 1] = h >> 8;
        }
        for (int t : {1, 2}) bench_gemv(type, rows, cols, t, W, x, ok);
    }
    if (!ok) std::printf("BENCH VALIDATION FAILED\n");
    return ok ? 0 : 1;
}
