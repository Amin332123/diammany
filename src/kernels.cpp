#include "engine/kernels.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

// AVX2/FMA kernels use GCC/Clang target attributes. MSVC and ARM64 use the
// scalar paths for now (correct, slower); MSVC SIMD + NEON are future work.
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <cpuid.h>
#include <immintrin.h>
#define ENGINE_X86 1
#else
#define ENGINE_X86 0
#endif

namespace engine {

float f16_to_f32(uint16_t h) {
    uint32_t sign = (h >> 15) & 1;
    int exp = static_cast<int>((h >> 10) & 0x1f); // signed: subnormals go below 0
    uint32_t frac = h & 0x3ff;
    uint32_t bits;
    if (exp == 0) {
        if (frac == 0) {
            bits = sign << 31;
        } else {
            // subnormal: normalize (exp ends in [-9, 0])
            exp = 1;
            while ((frac & 0x400) == 0) { frac <<= 1; --exp; }
            frac &= 0x3ff;
            bits = (sign << 31) |
                   (static_cast<uint32_t>(exp + 112) << 23) | (frac << 13);
        }
    } else if (exp == 31) {
        bits = (sign << 31) | (0xffu << 23) | (frac << 13); // inf/nan
    } else {
        bits = (sign << 31) |
               (static_cast<uint32_t>(exp + 112) << 23) | (frac << 13);
    }
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

uint16_t f32_to_f16(float f) {
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    uint32_t sign = (bits >> 16) & 0x8000;
    int exp = static_cast<int>((bits >> 23) & 0xff) - 112;
    uint32_t frac = bits & 0x7fffff;
    if (exp >= 31) return static_cast<uint16_t>(sign | 0x7c00 | (frac ? 0x200 : 0));
    if (exp <= 0) {
        if (exp < -10) return static_cast<uint16_t>(sign);
        frac |= 0x800000;
        uint32_t shift = static_cast<uint32_t>(14 - exp);
        uint32_t half = frac >> shift;
        // round to nearest even
        uint32_t rem = frac & ((1u << shift) - 1);
        uint32_t halfway = 1u << (shift - 1);
        if (rem > halfway || (rem == halfway && (half & 1))) ++half;
        return static_cast<uint16_t>(sign | half);
    }
    uint32_t half = sign | (static_cast<uint32_t>(exp) << 10) | (frac >> 13);
    uint32_t rem = frac & 0x1fff;
    if (rem > 0x1000 || (rem == 0x1000 && (half & 1))) ++half;
    return static_cast<uint16_t>(half);
}

float bf16_to_f32(uint16_t h) {
    uint32_t bits = static_cast<uint32_t>(h) << 16;
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

bool cpu_has_avx2_fma() {
#if ENGINE_X86
    // The AVX2 target functions also emit SSE3/SSSE3/SSE4.1 instructions
    // (hadd, cvtepi8_epi32, ...), so require those too, and explicitly
    // verify the OS saves YMM state (OSXSAVE + XCR0[2:1] == 11b) instead
    // of relying on __builtin_cpu_supports vintage.
    static const bool ok = [] {
        if (!__builtin_cpu_supports("avx2") || !__builtin_cpu_supports("fma") ||
            !__builtin_cpu_supports("sse4.1") || !__builtin_cpu_supports("ssse3") ||
            !__builtin_cpu_supports("sse3"))
            return false;
        unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
        if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx)) return false;
        if (!(ecx & bit_OSXSAVE) || !(ecx & bit_AVX)) return false;
        unsigned xcr0_lo = 0, xcr0_hi = 0;
        __asm__ volatile("xgetbv" : "=a"(xcr0_lo), "=d"(xcr0_hi) : "c"(0));
        return (xcr0_lo & 0x6u) == 0x6u; // XMM + YMM state enabled by OS
    }();
    return ok;
#else
    return false;
#endif
}

bool dequant_supported(TensorType type) {
    switch (type) {
        case TensorType::F32: case TensorType::F16: case TensorType::BF16:
        case TensorType::Q4_0: case TensorType::Q4_1: case TensorType::Q5_0:
        case TensorType::Q5_1: case TensorType::Q8_0: case TensorType::Q8_1:
            return true;
        default:
            return false;
    }
}

namespace {

// Persistent thread pool: spawning threads per GEMV costs more than the work
// on small layers. Workers sleep on a condition variable between jobs.
// The job is a plain function pointer + context (no std::function, so no
// allocation in the hot loop), concurrent run() calls are serialized with
// run_mu (two Models generating at once cannot race/lose jobs), and the pool
// grows on demand up to kMaxWorkers instead of a fixed 4-thread cap.
struct Pool {
    struct Job {
        void (*fn)(void*, size_t, size_t) = nullptr;
        void* ctx = nullptr;
    };
    static constexpr int kMaxWorkers = 31; // + main thread = 32 total
    std::vector<std::thread> workers;
    std::mutex mu;
    std::mutex run_mu; // serializes whole run() calls
    std::condition_variable cv_work, cv_done;
    Job job;
    size_t rows = 0, chunk = 0;
    int active = 0; // workers taking part in current job
    int finished = 0;
    uint64_t generation = 0;
    bool stop = false;
    std::exception_ptr error;

    Pool() = default;
    ~Pool() {
        {
            std::lock_guard<std::mutex> lk(mu);
            stop = true;
            ++generation;
        }
        cv_work.notify_all();
        for (auto& th : workers)
            if (th.joinable()) th.join();
    }
    // Grow to at least n workers. Caller holds run_mu. If thread creation
    // fails (weak machine), keep however many started -- run() adapts.
    // Never leaves joinable threads in a dying vector: workers_ is a member
    // of a fully-constructed Pool, and ~Pool joins whatever exists.
    void ensure_workers(int n) {
        n = std::min(n, kMaxWorkers);
        while (static_cast<int>(workers.size()) < n) {
            int index = static_cast<int>(workers.size()) + 1;
            uint64_t seen0;
            {
                std::lock_guard<std::mutex> lk(mu);
                seen0 = generation; // jobs published after this are ours to run
            }
            try {
                workers.emplace_back(
                    [this, index, seen0] { worker_loop(index, seen0); });
            } catch (...) {
                break; // fewer workers is fine; never terminate
            }
        }
    }
    void worker_loop(int index, uint64_t seen) {
        while (true) {
            Job job_copy;
            size_t begin = 0, end = 0;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv_work.wait(lk, [&] { return stop || generation != seen; });
                if (stop) return;
                seen = generation;
                if (index > active) continue;
                job_copy = job;
                begin = chunk * static_cast<size_t>(index);
                end = std::min(rows, begin + chunk);
            }
            if (begin < end && job_copy.fn) {
                try { job_copy.fn(job_copy.ctx, begin, end); }
                catch (...) {
                    std::lock_guard<std::mutex> lk(mu);
                    if (!error) error = std::current_exception();
                }
            }
            {
                std::lock_guard<std::mutex> lk(mu);
                if (++finished == active) cv_done.notify_one();
            }
        }
    }
    // Run job over [0, rows) split into `threads` chunks (main = chunk 0).
    void run(Job j, size_t rows_, int threads) {
        std::lock_guard<std::mutex> run_lk(run_mu);
        ensure_workers(threads - 1);
        int t = std::min<int>(threads, static_cast<int>(workers.size()) + 1);
        if (t <= 1) { j.fn(j.ctx, 0, rows_); return; }
        {
            std::lock_guard<std::mutex> lk(mu);
            job = j;
            rows = rows_;
            chunk = (rows_ + static_cast<size_t>(t) - 1) / static_cast<size_t>(t);
            active = t - 1;
            finished = 0;
            error = nullptr;
            ++generation;
        }
        cv_work.notify_all();
        std::exception_ptr main_error;
        try { j.fn(j.ctx, 0, std::min(rows_, chunk)); }
        catch (...) { main_error = std::current_exception(); }
        std::unique_lock<std::mutex> lk(mu);
        cv_done.wait(lk, [&] { return finished == active; });
        job = Job{};
        if (main_error) std::rethrow_exception(main_error);
        if (error) std::rethrow_exception(error);
    }
};

Pool& pool() {
    static Pool p;
    return p;
}

template <typename F>
void parallel_rows(F& job_fn, size_t rows, size_t cols, int threads) {
    // Checked work-size threshold (rows*cols can overflow size_t on 32-bit).
    bool big = cols != 0 && rows > 131072 / cols;
    if (threads <= 1 || rows < 2 || !big) {
        job_fn(0, rows);
        return;
    }
    Pool::Job job{[](void* ctx, size_t b, size_t e) {
                      (*static_cast<F*>(ctx))(b, e);
                  },
                  &job_fn};
    pool().run(job, rows, threads);
}

// Validate a kernel call once, in one place: supported type, block-size
// divisibility (scalar and AVX paths now agree), non-null pointers.
void check_kernel_args(TensorType type, const void* src, const void* x, size_t n) {
    if (!dequant_supported(type))
        throw GgufError(std::string("kernel not implemented yet for type ") +
                        tensor_type_name(type) + " (Phase 1)");
    uint64_t block = tensor_block_elems(type);
    if (block == 0 || n % static_cast<size_t>(block) != 0)
        throw GgufError(std::string("element count ") + std::to_string(n) +
                        " not divisible by block size " + std::to_string(block) +
                        " for type " + tensor_type_name(type));
    if (n > 0 && (!src || !x))
        throw GgufError("kernel called with null pointer");
}

// tensor_bytes() as size_t, rejecting truncation on 32-bit hosts.
size_t row_bytes_checked(TensorType type, size_t cols) {
    uint64_t bytes = tensor_bytes(type, static_cast<uint64_t>(cols));
    if (bytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
        throw GgufError("tensor row byte size does not fit in size_t");
    return static_cast<size_t>(bytes);
}

#if ENGINE_X86
// Unaligned vector loads via memcpy: tensor data may be misaligned when
// general.alignment is small, and reinterpret_cast to __m128i*/float* would
// be UB. The compiler folds these into plain unaligned loads.
__attribute__((target("avx2,fma")))
inline __m128i load128(const void* p) {
    __m128i v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
__attribute__((target("avx2,fma")))
inline __m256 load256_ps(const void* p) {
    __m256 v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}
#endif

void dequant_scalar(TensorType type, const uint8_t* src, float* out, size_t n) {
    switch (type) {
        case TensorType::F32:
            std::memcpy(out, src, n * 4);
            return;
        case TensorType::F16: {
            // memcpy loads: src may be misaligned (small general.alignment).
            for (size_t i = 0; i < n; ++i) {
                uint16_t h;
                std::memcpy(&h, src + i * 2, 2);
                out[i] = f16_to_f32(h);
            }
            return;
        }
        case TensorType::BF16: {
            for (size_t i = 0; i < n; ++i) {
                uint16_t h;
                std::memcpy(&h, src + i * 2, 2);
                out[i] = bf16_to_f32(h);
            }
            return;
        }
        case TensorType::Q8_0: {
            for (size_t b = 0; b < n / 32; ++b) {
                const uint8_t* blk = src + b * 34;
                float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
                const int8_t* q = reinterpret_cast<const int8_t*>(blk + 2);
                for (int i = 0; i < 32; ++i) out[b * 32 + i] = d * static_cast<float>(q[i]);
            }
            return;
        }
        case TensorType::Q4_0: {
            for (size_t b = 0; b < n / 32; ++b) {
                const uint8_t* blk = src + b * 18;
                float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
                for (int i = 0; i < 16; ++i) {
                    uint8_t byte = blk[2 + i];
                    out[b * 32 + i] = d * (static_cast<float>(byte & 0x0f) - 8.0f);
                    out[b * 32 + i + 16] = d * (static_cast<float>(byte >> 4) - 8.0f);
                }
            }
            return;
        }
        case TensorType::Q4_1: {
            for (size_t b = 0; b < n / 32; ++b) {
                const uint8_t* blk = src + b * 20;
                float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
                float m = f16_to_f32(static_cast<uint16_t>(blk[2] | (blk[3] << 8)));
                for (int i = 0; i < 16; ++i) {
                    uint8_t byte = blk[4 + i];
                    out[b * 32 + i] = d * static_cast<float>(byte & 0x0f) + m;
                    out[b * 32 + i + 16] = d * static_cast<float>(byte >> 4) + m;
                }
            }
            return;
        }
        case TensorType::Q5_0: {
            for (size_t b = 0; b < n / 32; ++b) {
                const uint8_t* blk = src + b * 22;
                float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
                uint32_t qh;
                std::memcpy(&qh, blk + 2, 4);
                for (int i = 0; i < 16; ++i) {
                    uint8_t byte = blk[6 + i];
                    int lo = (byte & 0x0f) | (static_cast<int>((qh >> i) & 1) << 4);
                    int hi = (byte >> 4) | (static_cast<int>((qh >> (i + 16)) & 1) << 4);
                    out[b * 32 + i] = d * (static_cast<float>(lo) - 16.0f);
                    out[b * 32 + i + 16] = d * (static_cast<float>(hi) - 16.0f);
                }
            }
            return;
        }
        case TensorType::Q5_1: {
            for (size_t b = 0; b < n / 32; ++b) {
                const uint8_t* blk = src + b * 24;
                float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
                float m = f16_to_f32(static_cast<uint16_t>(blk[2] | (blk[3] << 8)));
                uint32_t qh;
                std::memcpy(&qh, blk + 4, 4);
                for (int i = 0; i < 16; ++i) {
                    uint8_t byte = blk[8 + i];
                    int lo = (byte & 0x0f) | (static_cast<int>((qh >> i) & 1) << 4);
                    int hi = (byte >> 4) | (static_cast<int>((qh >> (i + 16)) & 1) << 4);
                    out[b * 32 + i] = d * static_cast<float>(lo) + m;
                    out[b * 32 + i + 16] = d * static_cast<float>(hi) + m;
                }
            }
            return;
        }
        case TensorType::Q8_1: {
            for (size_t b = 0; b < n / 32; ++b) {
                const uint8_t* blk = src + b * 36;
                float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
                const int8_t* q = reinterpret_cast<const int8_t*>(blk + 4);
                for (int i = 0; i < 32; ++i) out[b * 32 + i] = d * static_cast<float>(q[i]);
            }
            return;
        }
        default:
            throw GgufError(std::string("dequantize not implemented yet for type ") +
                            tensor_type_name(type) + " (Phase 1)");
    }
}

float dot_scalar(TensorType type, const uint8_t* row, const float* x, size_t n) {
    // Fused paths for the common quantized types; others dequantize in chunks.
    if (type == TensorType::Q8_0) {
        double acc = 0;
        for (size_t b = 0; b < n / 32; ++b) {
            const uint8_t* blk = row + b * 34;
            float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
            const int8_t* q = reinterpret_cast<const int8_t*>(blk + 2);
            float s = 0;
            for (int i = 0; i < 32; ++i) s += static_cast<float>(q[i]) * x[b * 32 + i];
            acc += static_cast<double>(d) * s;
        }
        return static_cast<float>(acc);
    }
    if (type == TensorType::Q4_0) {
        double acc = 0;
        for (size_t b = 0; b < n / 32; ++b) {
            const uint8_t* blk = row + b * 18;
            float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
            float s = 0;
            for (int i = 0; i < 16; ++i) {
                uint8_t byte = blk[2 + i];
                s += (static_cast<float>(byte & 0x0f) - 8.0f) * x[b * 32 + i];
                s += (static_cast<float>(byte >> 4) - 8.0f) * x[b * 32 + i + 16];
            }
            acc += static_cast<double>(d) * s;
        }
        return static_cast<float>(acc);
    }
    // Generic: dequantize in stack chunks.
    float buf[512];
    double acc = 0;
    size_t done = 0;
    uint64_t block = tensor_block_elems(type);
    if (block == 0) throw GgufError("dot_row: unknown tensor type");
    size_t row_bytes = static_cast<size_t>(tensor_bytes(type, n));
    (void)row_bytes;
    while (done < n) {
        size_t chunk = std::min<size_t>(512, n - done);
        chunk -= chunk % static_cast<size_t>(block);
        if (chunk == 0) chunk = static_cast<size_t>(block);
        size_t byte_off = static_cast<size_t>(tensor_bytes(type, done));
        dequant_scalar(type, row + byte_off, buf, chunk);
        for (size_t i = 0; i < chunk; ++i) acc += static_cast<double>(buf[i]) * x[done + i];
        done += chunk;
    }
    return static_cast<float>(acc);
}

#if ENGINE_X86
__attribute__((target("avx2,fma")))
float dot_f32_avx2(const uint8_t* w8, const float* x, size_t n) {
    __m256 acc0 = _mm256_setzero_ps(), acc1 = _mm256_setzero_ps();
    size_t i = 0;
    for (; i + 16 <= n; i += 16) {
        acc0 = _mm256_fmadd_ps(load256_ps(w8 + i * 4), load256_ps(x + i), acc0);
        acc1 = _mm256_fmadd_ps(load256_ps(w8 + (i + 8) * 4), load256_ps(x + i + 8), acc1);
    }
    for (; i + 8 <= n; i += 8)
        acc0 = _mm256_fmadd_ps(load256_ps(w8 + i * 4), load256_ps(x + i), acc0);
    __m256 acc = _mm256_add_ps(acc0, acc1);
    __m128 lo = _mm256_castps256_ps128(acc);
    __m128 hi = _mm256_extractf128_ps(acc, 1);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_hadd_ps(s, s);
    s = _mm_hadd_ps(s, s);
    float total = _mm_cvtss_f32(s);
    for (; i < n; ++i) {
        float wi;
        std::memcpy(&wi, w8 + i * 4, 4);
        total += wi * x[i];
    }
    return total;
}

__attribute__((target("avx2,fma")))
float dot_q8_0_avx2(const uint8_t* row, const float* x, size_t n) {
    __m256 acc = _mm256_setzero_ps();
    for (size_t b = 0; b < n / 32; ++b) {
        const uint8_t* blk = row + b * 34;
        float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
        __m256 dv = _mm256_set1_ps(d);
        const int8_t* q = reinterpret_cast<const int8_t*>(blk + 2);
        for (int k = 0; k < 4; ++k) {
            __m128i q8 = _mm_setzero_si128();
            std::memcpy(&q8, q + k * 8, 8); // low 8 bytes only
            __m256i q32 = _mm256_cvtepi8_epi32(q8);
            __m256 qf = _mm256_cvtepi32_ps(q32);
            __m256 w = _mm256_mul_ps(qf, dv);
            acc = _mm256_fmadd_ps(w, load256_ps(x + b * 32 + k * 8), acc);
        }
    }
    __m128 lo = _mm256_castps256_ps128(acc);
    __m128 hi = _mm256_extractf128_ps(acc, 1);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_hadd_ps(s, s);
    s = _mm_hadd_ps(s, s);
    return _mm_cvtss_f32(s);
}

__attribute__((target("avx2,fma")))
float dot_q4_0_avx2(const uint8_t* row, const float* x, size_t n) {
    __m256 acc = _mm256_setzero_ps();
    const __m128i mask = _mm_set1_epi8(0x0f);
    for (size_t b = 0; b < n / 32; ++b) {
        const uint8_t* blk = row + b * 18;
        float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
        __m256 dv = _mm256_set1_ps(d);
        __m128i bytes = load128(blk + 2);
        __m128i lo_nib = _mm_and_si128(bytes, mask);                 // elems 0..15
        __m128i hi_nib = _mm_and_si128(_mm_srli_epi16(bytes, 4), mask); // elems 16..31
        for (int half = 0; half < 2; ++half) {
            __m128i nib = half == 0 ? lo_nib : hi_nib;
            for (int k = 0; k < 2; ++k) {
                __m128i part = k == 0 ? nib : _mm_srli_si128(nib, 8);
                __m256i q32 = _mm256_cvtepu8_epi32(part);
                __m256 qf = _mm256_sub_ps(_mm256_cvtepi32_ps(q32), _mm256_set1_ps(8.0f));
                __m256 w = _mm256_mul_ps(qf, dv);
                acc = _mm256_fmadd_ps(
                    w, load256_ps(x + b * 32 + half * 16 + k * 8), acc);
            }
        }
    }
    __m128 lo = _mm256_castps256_ps128(acc);
    __m128 hi = _mm256_extractf128_ps(acc, 1);
    __m128 s = _mm_add_ps(lo, hi);
    s = _mm_hadd_ps(s, s);
    s = _mm_hadd_ps(s, s);
    return _mm_cvtss_f32(s);
}
#endif

// --- Integer-dot GEMV path -------------------------------------------------
// Quantize the activation vector x to int8 blocks ONCE per GEMV, then each
// weight row is a pure integer dot product. This is the classic fast CPU
// trick: no float dequantization in the inner loop. Small extra error from
// quantizing x (tested); weights themselves are exact.
struct QActBlock {
    float d;
    int8_t q[32];
};

std::vector<QActBlock> quantize_act(const float* x, size_t n) {
    std::vector<QActBlock> out(n / 32);
    for (size_t b = 0; b < n / 32; ++b) {
        // Non-finite activations (corrupt/overflowed weights) must not reach
        // lround/casts (UB). They quantize to 0; finite values are kept.
        float amax = 0;
        for (int i = 0; i < 32; ++i) {
            float v = x[b * 32 + i];
            if (std::isfinite(v)) amax = std::max(amax, std::fabs(v));
        }
        float d = amax / 127.0f;
        out[b].d = d;
        float inv = d == 0 ? 0 : 1.0f / d;
        for (int i = 0; i < 32; ++i) {
            float v = x[b * 32 + i];
            if (!std::isfinite(v) || inv == 0) { out[b].q[i] = 0; continue; }
            float scaled = std::max(-127.0f, std::min(127.0f, v * inv));
            int q = static_cast<int>(std::lround(scaled));
            out[b].q[i] = static_cast<int8_t>(std::max(-127, std::min(127, q)));
        }
    }
    return out;
}

#if ENGINE_X86
// Sum of pairwise int8 products via madd_epi16.
__attribute__((target("avx2,fma")))
inline int32_t dot_i8_32_avx2(const int8_t* a, const int8_t* b) {
    __m256i va0 = _mm256_cvtepi8_epi16(load128(a));
    __m256i vb0 = _mm256_cvtepi8_epi16(load128(b));
    __m256i va1 = _mm256_cvtepi8_epi16(load128(a + 16));
    __m256i vb1 = _mm256_cvtepi8_epi16(load128(b + 16));
    __m256i p = _mm256_add_epi32(_mm256_madd_epi16(va0, vb0), _mm256_madd_epi16(va1, vb1));
    __m128i lo = _mm256_castsi256_si128(p);
    __m128i hi = _mm256_extracti128_si256(p, 1);
    __m128i s = _mm_add_epi32(lo, hi);
    s = _mm_hadd_epi32(s, s);
    s = _mm_hadd_epi32(s, s);
    return _mm_cvtsi128_si32(s);
}

__attribute__((target("avx2,fma")))
float dot_q8_0_int_avx2(const uint8_t* row, const QActBlock* act, size_t n) {
    float acc = 0;
    for (size_t b = 0; b < n / 32; ++b) {
        const uint8_t* blk = row + b * 34;
        float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
        int32_t s = dot_i8_32_avx2(reinterpret_cast<const int8_t*>(blk + 2), act[b].q);
        acc += d * act[b].d * static_cast<float>(s);
    }
    return acc;
}

__attribute__((target("avx2,fma")))
float dot_q4_0_int_avx2(const uint8_t* row, const QActBlock* act, size_t n) {
    float acc = 0;
    const __m128i mask = _mm_set1_epi8(0x0f);
    const __m128i eight = _mm_set1_epi8(8);
    alignas(16) int8_t wq[32];
    for (size_t b = 0; b < n / 32; ++b) {
        const uint8_t* blk = row + b * 18;
        float d = f16_to_f32(static_cast<uint16_t>(blk[0] | (blk[1] << 8)));
        __m128i bytes = load128(blk + 2);
        __m128i lo = _mm_sub_epi8(_mm_and_si128(bytes, mask), eight);
        __m128i hi = _mm_sub_epi8(_mm_and_si128(_mm_srli_epi16(bytes, 4), mask), eight);
        _mm_store_si128(reinterpret_cast<__m128i*>(wq), lo);
        _mm_store_si128(reinterpret_cast<__m128i*>(wq + 16), hi);
        int32_t s = dot_i8_32_avx2(wq, act[b].q);
        acc += d * act[b].d * static_cast<float>(s);
    }
    return acc;
}
#endif

} // namespace

void dequantize(TensorType type, const uint8_t* src, float* out, size_t n) {
    check_kernel_args(type, src, out, n);
    dequant_scalar(type, src, out, n);
}

float dot_row(TensorType type, const uint8_t* row, const float* x, size_t n) {
    check_kernel_args(type, row, x, n);
#if ENGINE_X86
    if (cpu_has_avx2_fma()) {
        if (type == TensorType::F32)
            return dot_f32_avx2(row, x, n);
        if (type == TensorType::Q8_0) return dot_q8_0_avx2(row, x, n);
        if (type == TensorType::Q4_0) return dot_q4_0_avx2(row, x, n);
    }
#endif
    return dot_scalar(type, row, x, n);
}

void gemv(TensorType type, const uint8_t* W, const float* x, const float* bias,
          float* out, size_t rows, size_t cols, int threads) {
    check_kernel_args(type, W, x, cols);
    if (rows > 0 && !out) throw GgufError("gemv called with null output");
    size_t row_bytes = row_bytes_checked(type, cols);
    if (row_bytes != 0 && rows > std::numeric_limits<size_t>::max() / row_bytes)
        throw GgufError("gemv weight size overflow");
#if ENGINE_X86
    // Fast integer path for quantized weights (activation quantized once).
    if (cpu_has_avx2_fma() && cols % 32 == 0 &&
        (type == TensorType::Q8_0 || type == TensorType::Q4_0)) {
        std::vector<QActBlock> act = quantize_act(x, cols);
        auto run_int = [&](size_t begin, size_t end) {
            for (size_t j = begin; j < end; ++j) {
                float v = type == TensorType::Q8_0
                              ? dot_q8_0_int_avx2(W + j * row_bytes, act.data(), cols)
                              : dot_q4_0_int_avx2(W + j * row_bytes, act.data(), cols);
                out[j] = bias ? v + bias[j] : v;
            }
        };
        parallel_rows(run_int, rows, cols, threads);
        return;
    }
#endif
    auto run_range = [&](size_t begin, size_t end) {
        for (size_t j = begin; j < end; ++j) {
            float v = dot_row(type, W + j * row_bytes, x, cols);
            out[j] = bias ? v + bias[j] : v;
        }
    };
    parallel_rows(run_range, rows, cols, threads);
}

void embed_row(TensorType type, const uint8_t* table, size_t token, size_t dim, float* out) {
    check_kernel_args(type, table, out, dim);
    size_t row_bytes = row_bytes_checked(type, dim);
    if (row_bytes != 0 && token > std::numeric_limits<size_t>::max() / row_bytes)
        throw GgufError("embed_row offset overflow");
    dequantize(type, table + token * row_bytes, out, dim);
}

void rms_norm(const float* x, const float* weight, float* out, size_t n, float eps) {
    if (n == 0) return;
    if (!std::isfinite(eps) || eps < 0) eps = 0;
    double ss = 0;
    for (size_t i = 0; i < n; ++i) ss += static_cast<double>(x[i]) * x[i];
    float scale = static_cast<float>(1.0 / std::sqrt(ss / static_cast<double>(n) + eps));
    for (size_t i = 0; i < n; ++i) out[i] = x[i] * scale * weight[i];
}

void softmax(float* x, size_t n) {
    if (n == 0) return;
    float mx = x[0];
    for (size_t i = 1; i < n; ++i)
        if (x[i] > mx || std::isnan(mx)) mx = x[i];
    if (!std::isfinite(mx)) {
        if (mx == std::numeric_limits<float>::infinity()) {
            size_t cnt = 0;
            for (size_t i = 0; i < n; ++i) if (x[i] == mx) ++cnt;
            float share = static_cast<float>(1.0 / static_cast<double>(cnt));
            for (size_t i = 0; i < n; ++i) x[i] = (x[i] == mx) ? share : 0.0f;
        } else { // all -inf or NaN: uniform instead of NaN
            float share = static_cast<float>(1.0 / static_cast<double>(n));
            for (size_t i = 0; i < n; ++i) x[i] = share;
        }
        return;
    }
    double sum = 0;
    for (size_t i = 0; i < n; ++i) {
        x[i] = std::isnan(x[i]) ? 0.0f : std::exp(x[i] - mx);
        sum += x[i];
    }
    float inv = static_cast<float>(1.0 / sum);
    for (size_t i = 0; i < n; ++i) x[i] *= inv;
}

float silu(float x) {
    if (x < -88.0f) return x * std::exp(x); // exp(-x) would overflow to inf
    return x / (1.0f + std::exp(-x));
}

void swiglu(const float* gate, const float* up, float* out, size_t n) {
    for (size_t i = 0; i < n; ++i) out[i] = silu(gate[i]) * up[i];
}

void rope(float* v, size_t head_dim, size_t pos, float freq_base, bool neox) {
    if (head_dim < 2 || !std::isfinite(freq_base) || freq_base <= 0) return;
    size_t half = head_dim / 2; // odd trailing element (if any) untouched
    for (size_t i = 0; i < half; ++i) {
        double theta = static_cast<double>(pos) *
                       std::pow(static_cast<double>(freq_base),
                                -2.0 * static_cast<double>(i) / static_cast<double>(head_dim));
        float c = static_cast<float>(std::cos(theta));
        float s = static_cast<float>(std::sin(theta));
        size_t a = neox ? i : 2 * i;
        size_t b = neox ? i + half : 2 * i + 1;
        float va = v[a], vb = v[b];
        v[a] = va * c - vb * s;
        v[b] = va * s + vb * c;
    }
}

} // namespace engine
