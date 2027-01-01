#pragma once
// Tensor kernels, written from scratch. Scalar reference paths are always
// available; AVX2+FMA paths are used only after a runtime CPU check and are
// tested against the scalar paths.
#include <cstddef>
#include <cstdint>

#include "engine/gguf.h"

namespace engine {

float f16_to_f32(uint16_t h);
uint16_t f32_to_f16(float f);
float bf16_to_f32(uint16_t h);

bool cpu_has_avx2_fma();

// True if dequantize/dot_row/gemv can handle this type today (K-quants and
// I-types are not yet). Model checks this at load time for every tensor.
bool dequant_supported(TensorType type);

// Dequantize n elements of the given type into out[0..n). Throws GgufError
// if n is not a multiple of the block size for quantized types, or for
// types we cannot dequantize yet. src may be unaligned.
void dequantize(TensorType type, const uint8_t* src, float* out, size_t n);

// Fused dequantize + dot product of one weight row with x[0..n).
float dot_row(TensorType type, const uint8_t* row, const float* x, size_t n);

// out[j] = dot(W row j, x) + (bias ? bias[j] : 0), for j in [0, rows).
// W rows are `cols` elements each, contiguous; bias (if given) has `rows`
// elements. Parallel over rows when threads > 1; result is identical for
// any thread count. Safe to call concurrently from multiple threads
// (parallel GEMVs are serialized internally; do not call gemv re-entrantly
// from inside a gemv). Throws GgufError on bad type/shape/overflow.
void gemv(TensorType type, const uint8_t* W, const float* x, const float* bias,
          float* out, size_t rows, size_t cols, int threads);

// Embedding lookup: dequantize row `token` of a [vocab, dim] table into out.
void embed_row(TensorType type, const uint8_t* table, size_t token, size_t dim, float* out);

void rms_norm(const float* x, const float* weight, float* out, size_t n, float eps);
// In place, numerically stable. All -inf/NaN input becomes uniform 1/n;
// +inf entries share the mass equally.
void softmax(float* x, size_t n);
float silu(float x);
// out[i] = silu(gate[i]) * up[i]
void swiglu(const float* gate, const float* up, float* out, size_t n);

// Rotary position embedding on one head vector of length head_dim (even;
// an odd trailing element is left untouched, invalid freq_base is a no-op).
// neox=false: adjacent pairs (0,1),(2,3)... (llama-arch GGUF layout)
// neox=true:  half-split pairs (i, i+head_dim/2) (qwen2/gpt-neox layout)
void rope(float* v, size_t head_dim, size_t pos, float freq_base, bool neox);

} // namespace engine
