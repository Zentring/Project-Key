// The arithmetic of SentenceModel.cpp, its only user: halves and int8 weights widened, matrix products, GELU,
// layer norm and log-sum-exp, each in AVX2, AVX-512, NEON or plain C++ as the processor has it. In an anonymous
// namespace, so that the compiler inlines them into the model's loops as it does its own functions.
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

#if defined(__APPLE__) && !defined(PK_NO_ACCELERATE)
#define ACCELERATE_NEW_LAPACK
#include <Accelerate/Accelerate.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#define PK_USE_APPLE_ACCELERATE 1
#else
#define PK_USE_APPLE_ACCELERATE 0
#endif

#if (defined(__aarch64__) || defined(_M_ARM64)) && !PK_USE_APPLE_ACCELERATE
#define PK_ARM_NEON 1
#if defined(_MSC_VER)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#else
#define PK_ARM_NEON 0
#endif

#if (defined(__x86_64__) || defined(_M_X64)) && !PK_USE_APPLE_ACCELERATE
#define PK_X86_SIMD 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#if defined(__GNUC__) || defined(__clang__)
#define PK_TARGET_AVX2_FMA __attribute__((target("avx2,fma")))
#define PK_TARGET_F16C __attribute__((target("avx2,fma,f16c")))
#else
#define PK_TARGET_AVX2_FMA
#define PK_TARGET_F16C
#endif
#else
#define PK_X86_SIMD 0
#endif

namespace ProjectKey {

namespace {

#if !PK_USE_APPLE_ACCELERATE
constexpr int kMatMulKTile = 256;  // K-tile keeping 16-col FP16/INT8 weight strip inside 32 KiB L1D
#endif
constexpr float kLayerNormEps = 1e-5f;
constexpr float kGeluSqrt2OverPi = 0.7978845608f;
constexpr float kGeluCoeff = 0.044715f;

float HalfToFloat(uint16_t h) {
  uint32_t sign = (h & 0x8000u) << 16, exponent = (h >> 10) & 0x1f, mantissa = h & 0x3ff, bits;
  if (exponent == 0) {
    if (mantissa == 0) {
      bits = sign;
    } else {  // subnormal: normalize it
      exponent = 127 - 15 + 1;
      while (!(mantissa & 0x400)) {
        mantissa <<= 1;
        exponent--;
      }
      bits = sign | exponent << 23 | (mantissa & 0x3ff) << 13;
    }
  } else if (exponent == 31) {
    bits = sign | 0x7f800000u | mantissa << 13;
  } else {
    bits = sign | (exponent + 127 - 15) << 23 | mantissa << 13;
  }
  return std::bit_cast<float>(bits);
}

// The nearest half, ties to even as F16C and NEON round (Fabian Giesen's float_to_half_fast3_rtne).
uint16_t FloatToHalf(float f) {
  uint32_t bits = std::bit_cast<uint32_t>(f);
  const uint32_t sign = bits & 0x80000000u;
  bits ^= sign;
  uint16_t half;
  if (bits >= 0x47800000u) {  // 65536 and up: infinity, or NaN
    half = bits > 0x7f800000u ? 0x7e00 : 0x7c00;
  } else if (bits < 0x38800000u) {  // under 2^-14: adding 0.5 rounds it to a subnormal half
    bits = std::bit_cast<uint32_t>(std::bit_cast<float>(bits) + 0.5f);
    half = static_cast<uint16_t>(bits - 0x3f000000u);
  } else {
    const uint32_t odd = (bits >> 13) & 1;
    bits += 0xc8000fffu + odd;  // rebias the exponent from 127 to 15 and round
    half = static_cast<uint16_t>(bits >> 13);
  }
  return static_cast<uint16_t>(half | sign >> 16);
}

// HalfToFloat of every half, so the matrix products can widen the weights as they read them.
const float* Halves() {
  static const std::vector<float> table = [] {
    std::vector<float> values(1 << 16);
    for (size_t h = 0; h < values.size(); h++) values[h] = HalfToFloat(static_cast<uint16_t>(h));
    return values;
  }();
  return table.data();
}

#if defined(_MSC_VER)
#define PK_RESTRICT __restrict
#else
#define PK_RESTRICT __restrict__
#endif

#if PK_X86_SIMD
struct CpuFeatures {
  bool avx2Fma = false;
  bool f16c = false;
  bool avx512 = false;
  bool avx512dq = false;
};

const CpuFeatures& X86Features() {
  static const CpuFeatures features = [] {
    CpuFeatures f;
#if defined(_MSC_VER)
    int info0[4]{};
    __cpuid(info0, 0);
    if (info0[0] >= 7) {
      int info1[4]{}, info7[4]{};
      __cpuid(info1, 1);
      __cpuidex(info7, 7, 0);
      bool osxsave = (info1[2] & (1 << 27)) != 0 && (_xgetbv(0) & 0x6) == 0x6;
      bool fma = (info1[2] & (1 << 12)) != 0;
      bool f16c = (info1[2] & (1 << 29)) != 0;
      bool avx2 = (info7[1] & (1 << 5)) != 0;
      f.avx2Fma = osxsave && avx2 && fma;
      f.f16c = osxsave && f16c;
      f.avx512 = osxsave && (_xgetbv(0) & 0xe6) == 0xe6 && (info7[1] & (1 << 16));
    }
#elif defined(__GNUC__) || defined(__clang__)
    f.avx512 = __builtin_cpu_supports("avx512f");
    f.avx512dq = __builtin_cpu_supports("avx512dq");  // here only: called elsewhere too, GCC 11 fails to link with LTO
    f.avx2Fma = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    f.f16c = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("f16c");
#endif
    return f;
  }();
  return features;
}

PK_TARGET_AVX2_FMA inline float HorizontalSum256(__m256 v) {
  __m128 hi = _mm256_extractf128_ps(v, 1);
  __m128 lo = _mm256_castps256_ps128(v);
  __m128 sum4 = _mm_add_ps(lo, hi);
  __m128 sum2 = _mm_add_ps(sum4, _mm_movehdup_ps(sum4));
  __m128 sum1 = _mm_add_ss(sum2, _mm_movehl_ps(sum2, sum2));
  return _mm_cvtss_f32(sum1);
}

PK_TARGET_AVX2_FMA void AddScaledAvx2(float* PK_RESTRICT y, const float* PK_RESTRICT row, float a, int n) {
  __m256 va = _mm256_set1_ps(a);
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    __m256 y0 = _mm256_loadu_ps(y + i);
    __m256 y1 = _mm256_loadu_ps(y + i + 8);
    __m256 r0 = _mm256_loadu_ps(row + i);
    __m256 r1 = _mm256_loadu_ps(row + i + 8);
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, r0, y0));
    _mm256_storeu_ps(y + i + 8, _mm256_fmadd_ps(va, r1, y1));
  }
  for (; i + 8 <= n; i += 8) {
    __m256 vy = _mm256_loadu_ps(y + i);
    __m256 vr = _mm256_loadu_ps(row + i);
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, vr, vy));
  }
  for (; i < n; i++) y[i] += a * row[i];
}

PK_TARGET_AVX2_FMA float DotProductAvx2(const float* PK_RESTRICT a, const float* PK_RESTRICT b, int n) {
  __m256 acc0 = _mm256_setzero_ps();
  __m256 acc1 = _mm256_setzero_ps();
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), acc0);
    acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8), acc1);
  }
  for (; i + 8 <= n; i += 8) {
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), acc0);
  }
  float dot = HorizontalSum256(_mm256_add_ps(acc0, acc1));
  for (; i < n; i++) dot += a[i] * b[i];
  return dot;
}

PK_TARGET_F16C void WidenFp16RowF16c(const uint16_t* PK_RESTRICT src, float* PK_RESTRICT dst, int count,
                                     const float* PK_RESTRICT halves) {
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    __m128i h = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
    _mm256_storeu_ps(dst + i, _mm256_cvtph_ps(h));
  }
  for (; i < count; i++) dst[i] = halves[src[i]];
}

PK_TARGET_F16C void NarrowFp16RowF16c(const float* PK_RESTRICT src, uint16_t* PK_RESTRICT dst, int count) {
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm256_cvtps_ph(_mm256_loadu_ps(src + i), _MM_FROUND_TO_NEAREST_INT));
  }
  for (; i < count; i++) dst[i] = FloatToHalf(src[i]);
}

PK_TARGET_AVX2_FMA void DequantizeInt8RowAvx2(const int8_t* PK_RESTRICT src, float scale, float* PK_RESTRICT dst,
                                              int count) {
  __m256 vscale = _mm256_set1_ps(scale);
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    __m128i q8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + i));
    __m256i q32 = _mm256_cvtepi8_epi32(q8);
    _mm256_storeu_ps(dst + i, _mm256_mul_ps(_mm256_cvtepi32_ps(q32), vscale));
  }
  for (; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
}

PK_TARGET_F16C void AddScaledFp16Avx2(float* PK_RESTRICT y, const uint16_t* PK_RESTRICT row, float a, int n,
                                      const float* PK_RESTRICT halves) {
  __m256 va = _mm256_set1_ps(a);
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    __m256 y0 = _mm256_loadu_ps(y + i);
    __m256 y1 = _mm256_loadu_ps(y + i + 8);
    __m256 r0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i)));
    __m256 r1 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i + 8)));
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, r0, y0));
    _mm256_storeu_ps(y + i + 8, _mm256_fmadd_ps(va, r1, y1));
  }
  for (; i + 8 <= n; i += 8) {
    __m256 vy = _mm256_loadu_ps(y + i);
    __m256 vr = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i)));
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, vr, vy));
  }
  for (; i < n; i++) y[i] += a * halves[row[i]];
}

PK_TARGET_AVX2_FMA void LayerNormRowAvx2(const float* PK_RESTRICT xr, int n, const float* PK_RESTRICT w,
                                         const float* PK_RESTRICT b, float* PK_RESTRICT yr) {
  __m256 sumV = _mm256_setzero_ps();
  int i = 0;
  for (; i + 8 <= n; i += 8) sumV = _mm256_add_ps(sumV, _mm256_loadu_ps(xr + i));
  float mean = HorizontalSum256(sumV);
  for (; i < n; i++) mean += xr[i];
  mean /= static_cast<float>(n);

  __m256 vmean = _mm256_set1_ps(mean);
  __m256 varV = _mm256_setzero_ps();
  i = 0;
  for (; i + 8 <= n; i += 8) {
    __m256 d = _mm256_sub_ps(_mm256_loadu_ps(xr + i), vmean);
    varV = _mm256_fmadd_ps(d, d, varV);
  }
  float var = HorizontalSum256(varV);
  for (; i < n; i++) {
    float d = xr[i] - mean;
    var += d * d;
  }
  float scale = 1.0f / std::sqrt(var / static_cast<float>(n) + kLayerNormEps);
  __m256 vscale = _mm256_set1_ps(scale);
  i = 0;
  for (; i + 8 <= n; i += 8) {
    __m256 d = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xr + i), vmean), vscale);
    _mm256_storeu_ps(yr + i, _mm256_fmadd_ps(d, _mm256_loadu_ps(w + i), _mm256_loadu_ps(b + i)));
  }
  for (; i < n; i++) yr[i] = (xr[i] - mean) * scale * w[i] + b[i];
}

// Fast 8-wide exp(x) for x <= 0 (relative error < 1e-7 over [-87, 0]).
PK_TARGET_AVX2_FMA inline __m256 FastExpNegAvx2(__m256 x) {
  const __m256 vMin = _mm256_set1_ps(-87.3365f);
  const __m256 vLog2E = _mm256_set1_ps(1.4426950408889634f);
  const __m256 vLn2Hi = _mm256_set1_ps(0.693359375f);
  const __m256 vLn2Lo = _mm256_set1_ps(-2.12194440e-4f);
  const __m256 c1 = _mm256_set1_ps(1.0f);
  const __m256 c2 = _mm256_set1_ps(0.5f);
  const __m256 c3 = _mm256_set1_ps(0.16666667f);
  const __m256 c4 = _mm256_set1_ps(0.041666668f);
  const __m256 c5 = _mm256_set1_ps(0.008333334f);
  const __m256 c6 = _mm256_set1_ps(0.0013888889f);
  __m256 mask = _mm256_cmp_ps(x, vMin, _CMP_GE_OQ);
  __m256 xc = _mm256_max_ps(x, vMin);
  __m256 kf = _mm256_round_ps(_mm256_mul_ps(xc, vLog2E), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
  __m256 r = _mm256_fnmadd_ps(kf, vLn2Hi, xc);
  r = _mm256_fnmadd_ps(kf, vLn2Lo, r);
  __m256 p = _mm256_fmadd_ps(c6, r, c5);
  p = _mm256_fmadd_ps(p, r, c4);
  p = _mm256_fmadd_ps(p, r, c3);
  p = _mm256_fmadd_ps(p, r, c2);
  p = _mm256_fmadd_ps(p, r, c1);
  p = _mm256_fmadd_ps(p, r, c1);
  __m256i ki = _mm256_add_epi32(_mm256_cvtps_epi32(kf), _mm256_set1_epi32(127));
  __m256 pow2 = _mm256_castsi256_ps(_mm256_slli_epi32(ki, 23));
  return _mm256_and_ps(mask, _mm256_mul_ps(p, pow2));
}

PK_TARGET_AVX2_FMA double SumExpNegAvx2(const float* PK_RESTRICT logits, float most, int count) {
  __m256 vmost = _mm256_set1_ps(most);
  __m256 acc = _mm256_setzero_ps();
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    acc = _mm256_add_ps(acc, FastExpNegAvx2(_mm256_sub_ps(_mm256_loadu_ps(logits + i), vmost)));
  }
  double sum = static_cast<double>(HorizontalSum256(acc));
  for (; i < count; i++) sum += std::exp(static_cast<double>(logits[i] - most));
  return sum;
}

template <int R>
PK_TARGET_F16C void MatMulStrip16Fp16Avx2(const float* PK_RESTRICT x, int in, int out, const uint16_t* PK_RESTRICT w,
                                          const float* PK_RESTRICT bias, float* PK_RESTRICT y, int col, int r0,
                                          int k0, int kEnd) {
  __m256 c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = _mm256_loadu_ps(bias + col);
      c1[rr] = _mm256_loadu_ps(bias + col + 8);
    } else {
      c0[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    const uint16_t* wk = w + static_cast<size_t>(k) * out + col;
    __m256 w0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk)));
    __m256 w1 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 8)));
    for (int rr = 0; rr < R; rr++) {
      __m256 xv = _mm256_set1_ps(xr[rr][k]);
      c0[rr] = _mm256_fmadd_ps(xv, w0, c0[rr]);
      c1[rr] = _mm256_fmadd_ps(xv, w1, c1[rr]);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8, c1[rr]);
  }
}

PK_TARGET_F16C void MatMulBlockFp16Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                        const uint16_t* PK_RESTRICT w, const float* PK_RESTRICT bias,
                                        float* PK_RESTRICT y, int from, int to, const float* PK_RESTRICT halves) {
  int col = from;
  if (rows == 1) {
    for (; col + 32 <= to; col += 32) {
      __m256 c0 = _mm256_loadu_ps(bias + col);
      __m256 c1 = _mm256_loadu_ps(bias + col + 8);
      __m256 c2 = _mm256_loadu_ps(bias + col + 16);
      __m256 c3 = _mm256_loadu_ps(bias + col + 24);
      for (int k = 0; k < in; k++) {
        const uint16_t* wk = w + static_cast<size_t>(k) * out + col;
        __m256 xv = _mm256_set1_ps(x[k]);
        c0 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk))), c0);
        c1 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 8))), c1);
        c2 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 16))), c2);
        c3 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 24))), c3);
      }
      _mm256_storeu_ps(y + col, c0);
      _mm256_storeu_ps(y + col + 8, c1);
      _mm256_storeu_ps(y + col + 16, c2);
      _mm256_storeu_ps(y + col + 24, c3);
    }
  }
  for (; col + 16 <= to; col += 16) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip16Fp16Avx2<6>(x, in, out, w, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip16Fp16Avx2<4>(x, in, out, w, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip16Fp16Avx2<3>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip16Fp16Avx2<2>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip16Fp16Avx2<1>(x, in, out, w, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col + 8 <= to; col += 8) {
    __m256 b0 = _mm256_loadu_ps(bias + col);
    int r = 0;
    for (; r + 4 <= rows; r += 4) {
      __m256 c0 = b0, c1 = b0, c2 = b0, c3 = b0;
      const float* xr0 = x + static_cast<size_t>(r) * in;
      const float* xr1 = xr0 + in;
      const float* xr2 = xr1 + in;
      const float* xr3 = xr2 + in;
      for (int k = 0; k < in; k++) {
        __m256 w0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col)));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr0[k]), w0, c0);
        c1 = _mm256_fmadd_ps(_mm256_set1_ps(xr1[k]), w0, c1);
        c2 = _mm256_fmadd_ps(_mm256_set1_ps(xr2[k]), w0, c2);
        c3 = _mm256_fmadd_ps(_mm256_set1_ps(xr3[k]), w0, c3);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 1) * out + col, c1);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 2) * out + col, c2);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 3) * out + col, c3);
    }
    for (; r < rows; r++) {
      __m256 c0 = b0;
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) {
        __m256 w0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col)));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr[k]), w0, c0);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * halves[w[static_cast<size_t>(k) * out + col]];
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

#if defined(__GNUC__) || defined(__clang__)
#define PK_TARGET_512 __attribute__((target("avx512f")))
#define PK_UNROLL _Pragma("GCC unroll 12")
#else
#define PK_TARGET_512 __declspec(noinline)
#define PK_UNROLL
#endif
// Keep two vectors per prefix in the 32 ZMM registers. Share each widened weight
// across up to twelve prefixes, without quantizing activations or regrouping sums.
template <int R>
PK_TARGET_512 void Project32(const float* x, int in, int out, const int8_t* w, const float* bias, float* y) {
  __m512 lo[R], hi[R];
  PK_UNROLL
  for (int r = 0; r < R; ++r) {
    lo[r] = _mm512_loadu_ps(bias);
    hi[r] = _mm512_loadu_ps(bias + 16);
  }
  for (int k = 0; k < in; ++k) {
    const auto* q = reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out);
    const __m512 a = _mm512_cvtepi32_ps(_mm512_cvtepi8_epi32(_mm_loadu_si128(q)));
    const __m512 b = _mm512_cvtepi32_ps(_mm512_cvtepi8_epi32(_mm_loadu_si128(q + 1)));
    PK_UNROLL
    for (int r = 0; r < R; ++r) {
      const __m512 v = _mm512_set1_ps(x[r * in + k]);
      lo[r] = _mm512_fmadd_ps(v, a, lo[r]);
      hi[r] = _mm512_fmadd_ps(v, b, hi[r]);
    }
  }
  PK_UNROLL
  for (int r = 0; r < R; ++r) {
    _mm512_storeu_ps(y + r * out, lo[r]);
    _mm512_storeu_ps(y + r * out + 16, hi[r]);
  }
}

template <int R>
PK_TARGET_AVX2_FMA void MatMulStrip16Int8Avx2(const float* PK_RESTRICT x, int in, int out, const int8_t* PK_RESTRICT w,
                                              const float* PK_RESTRICT bias,
                                              float* PK_RESTRICT y, int col, int r0, int k0, int kEnd) {
  __m256 c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = _mm256_loadu_ps(bias + col);
      c1[rr] = _mm256_loadu_ps(bias + col + 8);
    } else {
      c0[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    __m128i q = _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col));
    __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q));
    __m256 w1 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_srli_si128(q, 8)));
    for (int rr = 0; rr < R; rr++) {
      __m256 xv = _mm256_set1_ps(xr[rr][k]);
      c0[rr] = _mm256_fmadd_ps(xv, w0, c0[rr]);
      c1[rr] = _mm256_fmadd_ps(xv, w1, c1[rr]);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8, c1[rr]);
  }
}

PK_TARGET_AVX2_FMA void MatMulBlockInt8Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                            const int8_t* PK_RESTRICT w,
                                            const float* PK_RESTRICT bias, float* PK_RESTRICT y, int from, int to) {
  int col = from;
  for (; col + 16 <= to; col += 16) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip16Int8Avx2<6>(x, in, out, w, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip16Int8Avx2<4>(x, in, out, w, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip16Int8Avx2<3>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip16Int8Avx2<2>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip16Int8Avx2<1>(x, in, out, w, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col + 8 <= to; col += 8) {
    __m256 b0 = _mm256_loadu_ps(bias + col);
    int r = 0;
    for (; r + 4 <= rows; r += 4) {
      __m256 c0 = b0, c1 = b0, c2 = b0, c3 = b0;
      const float* xr0 = x + static_cast<size_t>(r) * in;
      const float* xr1 = xr0 + in;
      const float* xr2 = xr1 + in;
      const float* xr3 = xr2 + in;
      for (int k = 0; k < in; k++) {
        __m128i q8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col));
        __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q8));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr0[k]), w0, c0);
        c1 = _mm256_fmadd_ps(_mm256_set1_ps(xr1[k]), w0, c1);
        c2 = _mm256_fmadd_ps(_mm256_set1_ps(xr2[k]), w0, c2);
        c3 = _mm256_fmadd_ps(_mm256_set1_ps(xr3[k]), w0, c3);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 1) * out + col, c1);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 2) * out + col, c2);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 3) * out + col, c3);
    }
    for (; r < rows; r++) {
      __m256 c0 = b0;
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) {
        __m128i q8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col));
        __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q8));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr[k]), w0, c0);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * static_cast<float>(w[static_cast<size_t>(k) * out + col]);
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

template <int R, int V>
PK_TARGET_F16C void MatMulTransposedTileFp16Avx2(const float* PK_RESTRICT x, int in, int out,
                                                 const uint16_t* PK_RESTRICT w, float* PK_RESTRICT y,
                                                 int b0, int v0, const float* PK_RESTRICT halves) {
  const float* xp[R];
  const uint16_t* wp[V];
  __m256 acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = _mm256_setzero_ps();
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    __m256 wv[V];
    for (int v = 0; v < V; v++) wv[v] = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wp[v] + k)));
    for (int r = 0; r < R; r++) {
      __m256 vx = _mm256_loadu_ps(xp[r] + k);
      for (int v = 0; v < V; v++) acc[r][v] = _mm256_fmadd_ps(vx, wv[v], acc[r][v]);
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = HorizontalSum256(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * halves[wp[v][kt]];
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d;
    }
  }
}

PK_TARGET_F16C void MatMulTransposedBlockFp16Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                                  const uint16_t* PK_RESTRICT w, float* PK_RESTRICT y, int from, int to,
                                                  const float* PK_RESTRICT halves) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 3 <= to; v += 3) MatMulTransposedTileFp16Avx2<4, 3>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<4, 1>(x, in, out, w, y, b, v, halves);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Avx2<3, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<3, 1>(x, in, out, w, y, b, v, halves);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Avx2<2, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<2, 1>(x, in, out, w, y, b, v, halves);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileFp16Avx2<1, 8>(x, in, out, w, y, b, v, halves);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Avx2<1, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<1, 1>(x, in, out, w, y, b, v, halves);
  }
}

template <int R, int V>
PK_TARGET_AVX2_FMA void MatMulTransposedTileInt8Avx2(const float* PK_RESTRICT x, int in, int out,
                                                     const int8_t* PK_RESTRICT w, const float* PK_RESTRICT scales,
                                                     float* PK_RESTRICT y, int b0, int v0) {
  const float* xp[R];
  const int8_t* wp[V];
  __m256 acc[R][V];
  PK_UNROLL
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  PK_UNROLL
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  PK_UNROLL
  for (int r = 0; r < R; r++) {
    PK_UNROLL
    for (int v = 0; v < V; v++) acc[r][v] = _mm256_setzero_ps();
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    __m256 wv[V];
    PK_UNROLL
    for (int v = 0; v < V; v++) {
      wv[v] = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(wp[v] + k))));
    }
    PK_UNROLL
    for (int r = 0; r < R; r++) {
      __m256 vx = _mm256_loadu_ps(xp[r] + k);
      PK_UNROLL
      for (int v = 0; v < V; v++) acc[r][v] = _mm256_fmadd_ps(vx, wv[v], acc[r][v]);
    }
  }
  PK_UNROLL
  for (int r = 0; r < R; r++) {
    PK_UNROLL
    for (int v = 0; v < V; v++) {
      float d = HorizontalSum256(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * static_cast<float>(wp[v][kt]);
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d * scales[v0 + v];
    }
  }
}

#if defined(__GNUC__) || defined(__clang__)
// Each half accumulates one prefix in the original order.
__attribute__((target("avx512f,avx512dq"))) void Vocab8x6(const float* x, int in, int out, const int8_t* w,
                                                      const float* scales, float* y) {
  __m512 acc[4][6]{};
  for (int k = 0; k < in; k += 8) {
    __m512 weights[6];
    PK_UNROLL
    for (int v = 0; v < 6; ++v) {
      __m256 a = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(w + v * in + k))));
      weights[v] = _mm512_insertf32x8(_mm512_castps256_ps512(a), a, 1);
    }
    PK_UNROLL
    for (int r = 0; r < 4; ++r) {
      const float* row = x + 2 * r * in + k;
      __m512 pair = _mm512_insertf32x8(_mm512_castps256_ps512(_mm256_loadu_ps(row)), _mm256_loadu_ps(row + in), 1);
      PK_UNROLL
      for (int v = 0; v < 6; ++v) acc[r][v] = _mm512_fmadd_ps(pair, weights[v], acc[r][v]);
    }
  }
  PK_UNROLL
  for (int r = 0; r < 4; ++r) {
    PK_UNROLL
    for (int v = 0; v < 6; ++v) {
      y[2 * r * out + v] = HorizontalSum256(_mm512_castps512_ps256(acc[r][v])) * scales[v];
      y[(2 * r + 1) * out + v] = HorizontalSum256(_mm512_extractf32x8_ps(acc[r][v], 1)) * scales[v];
    }
  }
}
#endif

PK_TARGET_AVX2_FMA void MatMulTransposedBlockInt8Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                                      const int8_t* PK_RESTRICT w, const float* PK_RESTRICT scales,
                                                      float* PK_RESTRICT y, int from, int to) {
  int b = 0;
#if defined(__GNUC__) || defined(__clang__)
  if (in % 8 == 0 && X86Features().avx512dq) {
    for (; b + 8 <= rows; b += 8) {
      int v = from;
      for (; v + 6 <= to; v += 6) Vocab8x6(x + b * in, in, out, w + v * in, scales + v, y + b * out + v);
      for (; v < to; ++v) MatMulTransposedTileInt8Avx2<8, 1>(x, in, out, w, scales, y, b, v);
    }
  }
#endif
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 3 <= to; v += 3) MatMulTransposedTileInt8Avx2<4, 3>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<4, 1>(x, in, out, w, scales, y, b, v);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Avx2<3, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<3, 1>(x, in, out, w, scales, y, b, v);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Avx2<2, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<2, 1>(x, in, out, w, scales, y, b, v);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileInt8Avx2<1, 8>(x, in, out, w, scales, y, b, v);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Avx2<1, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<1, 1>(x, in, out, w, scales, y, b, v);
  }
}

PK_TARGET_AVX2_FMA void GeluAvx2(float* PK_RESTRICT data, int n) {
  const __m256 vhalf = _mm256_set1_ps(0.5f);
  const __m256 vone = _mm256_set1_ps(1.0f);
  const __m256 vnegone = _mm256_set1_ps(-1.0f);
  const __m256 vsqrt2pi = _mm256_set1_ps(kGeluSqrt2OverPi);
  const __m256 vcoeff = _mm256_set1_ps(kGeluCoeff);
  const __m256 vboundHi = _mm256_set1_ps(4.85f);
  const __m256 vboundLo = _mm256_set1_ps(-4.85f);
  const __m256 c0 = _mm256_set1_ps(135135.0f);
  const __m256 c1 = _mm256_set1_ps(17325.0f);
  const __m256 c2 = _mm256_set1_ps(378.0f);
  const __m256 d1 = _mm256_set1_ps(62370.0f);
  const __m256 d2 = _mm256_set1_ps(3150.0f);
  const __m256 d3 = _mm256_set1_ps(28.0f);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    __m256 v = _mm256_loadu_ps(data + i);
    __m256 v2 = _mm256_mul_ps(v, v);
    __m256 inner = _mm256_mul_ps(vsqrt2pi, _mm256_fmadd_ps(_mm256_mul_ps(vcoeff, v2), v, v));
    __m256 z = _mm256_max_ps(vboundLo, _mm256_min_ps(vboundHi, inner));
    __m256 u = _mm256_mul_ps(z, z);
    __m256 polyN = _mm256_fmadd_ps(_mm256_fmadd_ps(_mm256_add_ps(c2, u), u, c1), u, c0);
    __m256 polyD = _mm256_fmadd_ps(_mm256_fmadd_ps(_mm256_fmadd_ps(d3, u, d2), u, d1), u, c0);
    __m256 t = _mm256_div_ps(_mm256_mul_ps(z, polyN), polyD);
    t = _mm256_max_ps(vnegone, _mm256_min_ps(vone, t));
    __m256 res = _mm256_mul_ps(_mm256_mul_ps(vhalf, v), _mm256_add_ps(vone, t));
    _mm256_storeu_ps(data + i, res);
  }
  for (; i < n; i++) {
    float v = data[i];
    data[i] = 0.5f * v * (1.0f + std::tanh(kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v)));
  }
}
#endif

#if PK_ARM_NEON
void AddScaledNeon(float* PK_RESTRICT y, const float* PK_RESTRICT row, float a, int n) {
  float32x4_t va = vdupq_n_f32(a);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vld1q_f32(row + i)));
    vst1q_f32(y + i + 4, vfmaq_f32(vld1q_f32(y + i + 4), va, vld1q_f32(row + i + 4)));
  }
  for (; i + 4 <= n; i += 4) vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vld1q_f32(row + i)));
  for (; i < n; i++) y[i] += a * row[i];
}

void AddScaledFp16Neon(float* PK_RESTRICT y, const uint16_t* PK_RESTRICT row, float a, int n,
                       const float* PK_RESTRICT halves) {
  float32x4_t va = vdupq_n_f32(a);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    float16x8_t half = vreinterpretq_f16_u16(vld1q_u16(row + i));
    vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vcvt_f32_f16(vget_low_f16(half))));
    vst1q_f32(y + i + 4, vfmaq_f32(vld1q_f32(y + i + 4), va, vcvt_f32_f16(vget_high_f16(half))));
  }
  for (; i + 4 <= n; i += 4) {
    float16x4_t half = vreinterpret_f16_u16(vld1_u16(row + i));
    vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vcvt_f32_f16(half)));
  }
  for (; i < n; i++) y[i] += a * halves[row[i]];
}

float DotProductNeon(const float* PK_RESTRICT a, const float* PK_RESTRICT b, int n) {
  float32x4_t acc0 = vdupq_n_f32(0.0f);
  float32x4_t acc1 = vdupq_n_f32(0.0f);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    acc0 = vfmaq_f32(acc0, vld1q_f32(a + i), vld1q_f32(b + i));
    acc1 = vfmaq_f32(acc1, vld1q_f32(a + i + 4), vld1q_f32(b + i + 4));
  }
  for (; i + 4 <= n; i += 4) acc0 = vfmaq_f32(acc0, vld1q_f32(a + i), vld1q_f32(b + i));
  float dot = vaddvq_f32(vaddq_f32(acc0, acc1));
  for (; i < n; i++) dot += a[i] * b[i];
  return dot;
}

inline float32x4_t FastExpNegNeon(float32x4_t x) {
  const float32x4_t vMin = vdupq_n_f32(-87.3365f);
  const float32x4_t vLog2E = vdupq_n_f32(1.4426950408889634f);
  const float32x4_t vLn2Hi = vdupq_n_f32(0.693359375f);
  const float32x4_t vLn2Lo = vdupq_n_f32(-2.12194440e-4f);
  const float32x4_t c1 = vdupq_n_f32(1.0f);
  const float32x4_t c2 = vdupq_n_f32(0.5f);
  const float32x4_t c3 = vdupq_n_f32(0.16666667f);
  const float32x4_t c4 = vdupq_n_f32(0.041666668f);
  const float32x4_t c5 = vdupq_n_f32(0.008333334f);
  const float32x4_t c6 = vdupq_n_f32(0.0013888889f);
  uint32x4_t mask = vcgeq_f32(x, vMin);
  float32x4_t xc = vmaxq_f32(x, vMin);
  float32x4_t kf = vrndnq_f32(vmulq_f32(xc, vLog2E));
  float32x4_t r = vfmsq_f32(xc, kf, vLn2Hi);
  r = vfmsq_f32(r, kf, vLn2Lo);
  float32x4_t p = vfmaq_f32(c5, c6, r);
  p = vfmaq_f32(c4, p, r);
  p = vfmaq_f32(c3, p, r);
  p = vfmaq_f32(c2, p, r);
  p = vfmaq_f32(c1, p, r);
  p = vfmaq_f32(c1, p, r);
  int32x4_t ki = vaddq_s32(vcvtq_s32_f32(kf), vdupq_n_s32(127));
  float32x4_t pow2 = vreinterpretq_f32_s32(vshlq_n_s32(ki, 23));
  return vreinterpretq_f32_u32(vandq_u32(mask, vreinterpretq_u32_f32(vmulq_f32(p, pow2))));
}

double SumExpNegNeon(const float* PK_RESTRICT logits, float most, int count) {
  float32x4_t vmost = vdupq_n_f32(most);
  float32x4_t acc = vdupq_n_f32(0.0f);
  int i = 0;
  for (; i + 4 <= count; i += 4) {
    acc = vaddq_f32(acc, FastExpNegNeon(vsubq_f32(vld1q_f32(logits + i), vmost)));
  }
  double sum = static_cast<double>(vaddvq_f32(acc));
  for (; i < count; i++) sum += std::exp(static_cast<double>(logits[i] - most));
  return sum;
}

void GeluNeon(float* PK_RESTRICT data, int n) {
  const float32x4_t vhalf = vdupq_n_f32(0.5f);
  const float32x4_t vone = vdupq_n_f32(1.0f);
  const float32x4_t vnegone = vdupq_n_f32(-1.0f);
  const float32x4_t vsqrt2pi = vdupq_n_f32(kGeluSqrt2OverPi);
  const float32x4_t vcoeff = vdupq_n_f32(kGeluCoeff);
  const float32x4_t vboundHi = vdupq_n_f32(4.85f);
  const float32x4_t vboundLo = vdupq_n_f32(-4.85f);
  const float32x4_t c0 = vdupq_n_f32(135135.0f);
  const float32x4_t c1 = vdupq_n_f32(17325.0f);
  const float32x4_t c2 = vdupq_n_f32(378.0f);
  const float32x4_t d1 = vdupq_n_f32(62370.0f);
  const float32x4_t d2 = vdupq_n_f32(3150.0f);
  const float32x4_t d3 = vdupq_n_f32(28.0f);
  int i = 0;
  for (; i + 4 <= n; i += 4) {
    float32x4_t v = vld1q_f32(data + i);
    float32x4_t v2 = vmulq_f32(v, v);
    float32x4_t inner = vmulq_f32(vsqrt2pi, vfmaq_f32(v, vmulq_f32(vcoeff, v2), v));
    float32x4_t z = vmaxq_f32(vboundLo, vminq_f32(vboundHi, inner));
    float32x4_t u = vmulq_f32(z, z);
    float32x4_t polyN = vfmaq_f32(c0, vfmaq_f32(c1, vaddq_f32(c2, u), u), u);
    float32x4_t polyD = vfmaq_f32(c0, vfmaq_f32(d1, vfmaq_f32(d2, d3, u), u), u);
    float32x4_t t = vdivq_f32(vmulq_f32(z, polyN), polyD);
    t = vmaxq_f32(vnegone, vminq_f32(vone, t));
    vst1q_f32(data + i, vmulq_f32(vmulq_f32(vhalf, v), vaddq_f32(vone, t)));
  }
  for (; i < n; i++) {
    float v = data[i];
    data[i] = 0.5f * v * (1.0f + std::tanh(kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v)));
  }
}

template <int R>
void MatMulStrip8Fp16Neon(const float* PK_RESTRICT x, int in, int out, const uint16_t* PK_RESTRICT w,
                          const float* PK_RESTRICT bias, float* PK_RESTRICT y, int col, int r0, int k0, int kEnd) {
  float32x4_t c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = vld1q_f32(bias + col);
      c1[rr] = vld1q_f32(bias + col + 4);
    } else {
      c0[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    float16x8_t half = vreinterpretq_f16_u16(vld1q_u16(w + static_cast<size_t>(k) * out + col));
    float32x4_t w0 = vcvt_f32_f16(vget_low_f16(half));
    float32x4_t w1 = vcvt_f32_f16(vget_high_f16(half));
    for (int rr = 0; rr < R; rr++) {
      float xv = xr[rr][k];
      c0[rr] = vfmaq_n_f32(c0[rr], w0, xv);
      c1[rr] = vfmaq_n_f32(c1[rr], w1, xv);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4, c1[rr]);
  }
}

void MatMulBlockFp16Neon(const float* PK_RESTRICT x, int rows, int in, int out, const uint16_t* PK_RESTRICT w,
                         const float* PK_RESTRICT bias, float* PK_RESTRICT y, int from, int to,
                         const float* PK_RESTRICT halves) {
  int col = from;
  for (; col + 8 <= to; col += 8) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip8Fp16Neon<6>(x, in, out, w, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip8Fp16Neon<4>(x, in, out, w, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip8Fp16Neon<3>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip8Fp16Neon<2>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip8Fp16Neon<1>(x, in, out, w, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * halves[w[static_cast<size_t>(k) * out + col]];
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

template <int R>
void MatMulStrip8Int8Neon(const float* PK_RESTRICT x, int in, int out, const int8_t* PK_RESTRICT w,
                          const float* PK_RESTRICT scales, const float* PK_RESTRICT bias, float* PK_RESTRICT y,
                          int col, int r0, int k0, int kEnd) {
  float32x4_t c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = vld1q_f32(bias + col);
      c1[rr] = vld1q_f32(bias + col + 4);
    } else {
      c0[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    int16x8_t q16 = vmovl_s8(vld1_s8(w + static_cast<size_t>(k) * out + col));
    float32x4_t w0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q16)));
    float32x4_t w1 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q16)));
    float sc = scales[k];
    for (int rr = 0; rr < R; rr++) {
      float xv = xr[rr][k] * sc;
      c0[rr] = vfmaq_n_f32(c0[rr], w0, xv);
      c1[rr] = vfmaq_n_f32(c1[rr], w1, xv);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4, c1[rr]);
  }
}

void MatMulBlockInt8Neon(const float* PK_RESTRICT x, int rows, int in, int out, const int8_t* PK_RESTRICT w,
                         const float* PK_RESTRICT scales, const float* PK_RESTRICT bias, float* PK_RESTRICT y,
                         int from, int to) {
  int col = from;
  for (; col + 8 <= to; col += 8) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip8Int8Neon<6>(x, in, out, w, scales, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip8Int8Neon<4>(x, in, out, w, scales, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip8Int8Neon<3>(x, in, out, w, scales, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip8Int8Neon<2>(x, in, out, w, scales, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip8Int8Neon<1>(x, in, out, w, scales, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * scales[k] * static_cast<float>(w[static_cast<size_t>(k) * out + col]);
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

template <int R, int V>
void MatMulTransposedTileFp16Neon(const float* PK_RESTRICT x, int in, int out, const uint16_t* PK_RESTRICT w,
                                  float* PK_RESTRICT y, int b0, int v0, const float* PK_RESTRICT halves) {
  const float* xp[R];
  const uint16_t* wp[V];
  float32x4_t acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = vdupq_n_f32(0.0f);
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    float32x4_t wLo[V], wHi[V];
    for (int v = 0; v < V; v++) {
      float16x8_t h = vreinterpretq_f16_u16(vld1q_u16(wp[v] + k));
      wLo[v] = vcvt_f32_f16(vget_low_f16(h));
      wHi[v] = vcvt_f32_f16(vget_high_f16(h));
    }
    for (int r = 0; r < R; r++) {
      float32x4_t xLo = vld1q_f32(xp[r] + k);
      float32x4_t xHi = vld1q_f32(xp[r] + k + 4);
      for (int v = 0; v < V; v++) {
        acc[r][v] = vfmaq_f32(acc[r][v], xLo, wLo[v]);
        acc[r][v] = vfmaq_f32(acc[r][v], xHi, wHi[v]);
      }
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = vaddvq_f32(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * halves[wp[v][kt]];
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d;
    }
  }
}

void MatMulTransposedBlockFp16Neon(const float* PK_RESTRICT x, int rows, int in, int out,
                                   const uint16_t* PK_RESTRICT w, float* PK_RESTRICT y, int from, int to,
                                   const float* PK_RESTRICT halves) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<4, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<4, 1>(x, in, out, w, y, b, v, halves);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<3, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<3, 1>(x, in, out, w, y, b, v, halves);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<2, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<2, 1>(x, in, out, w, y, b, v, halves);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileFp16Neon<1, 8>(x, in, out, w, y, b, v, halves);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<1, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<1, 1>(x, in, out, w, y, b, v, halves);
  }
}

template <int R, int V>
void MatMulTransposedTileInt8Neon(const float* PK_RESTRICT x, int in, int out, const int8_t* PK_RESTRICT w,
                                  const float* PK_RESTRICT scales, float* PK_RESTRICT y, int b0, int v0) {
  const float* xp[R];
  const int8_t* wp[V];
  float32x4_t acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = vdupq_n_f32(0.0f);
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    float32x4_t wLo[V], wHi[V];
    for (int v = 0; v < V; v++) {
      int16x8_t q16 = vmovl_s8(vld1_s8(wp[v] + k));
      wLo[v] = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q16)));
      wHi[v] = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q16)));
    }
    for (int r = 0; r < R; r++) {
      float32x4_t xLo = vld1q_f32(xp[r] + k);
      float32x4_t xHi = vld1q_f32(xp[r] + k + 4);
      for (int v = 0; v < V; v++) {
        acc[r][v] = vfmaq_f32(acc[r][v], xLo, wLo[v]);
        acc[r][v] = vfmaq_f32(acc[r][v], xHi, wHi[v]);
      }
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = vaddvq_f32(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * static_cast<float>(wp[v][kt]);
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d * scales[v0 + v];
    }
  }
}

void MatMulTransposedBlockInt8Neon(const float* PK_RESTRICT x, int rows, int in, int out,
                                   const int8_t* PK_RESTRICT w, const float* PK_RESTRICT scales,
                                   float* PK_RESTRICT y, int from, int to) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<4, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<4, 1>(x, in, out, w, scales, y, b, v);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<3, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<3, 1>(x, in, out, w, scales, y, b, v);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<2, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<2, 1>(x, in, out, w, scales, y, b, v);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileInt8Neon<1, 8>(x, in, out, w, scales, y, b, v);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<1, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<1, 1>(x, in, out, w, scales, y, b, v);
  }
}
#endif

// y[0..n) += a * row[0..n), the loop every portable matrix product spends its time in.
void AddScaled(float* PK_RESTRICT y, const float* PK_RESTRICT row, float a, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    AddScaledAvx2(y, row, a, n);
    return;
  }
#elif PK_ARM_NEON
  AddScaledNeon(y, row, a, n);
  return;
#endif
  for (int i = 0; i < n; i++) y[i] += a * row[i];
}

#if !PK_USE_APPLE_ACCELERATE
void AddScaledFp16(float* PK_RESTRICT y, const uint16_t* PK_RESTRICT row, float a, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma && X86Features().f16c) {
    AddScaledFp16Avx2(y, row, a, n, Halves());
    return;
  }
#elif PK_ARM_NEON
  AddScaledFp16Neon(y, row, a, n, Halves());
  return;
#endif
  const float* halves = Halves();
  for (int i = 0; i < n; i++) y[i] += a * halves[row[i]];
}
#endif

float DotProduct(const float* PK_RESTRICT a, const float* PK_RESTRICT b, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) return DotProductAvx2(a, b, n);
#elif PK_ARM_NEON
  return DotProductNeon(a, b, n);
#endif
  float dot = 0.0f;
  for (int i = 0; i < n; i++) dot += a[i] * b[i];
  return dot;
}

#if !PK_USE_APPLE_ACCELERATE
double SumExpNeg(const float* PK_RESTRICT logits, float most, int count) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) return SumExpNegAvx2(logits, most, count);
#elif PK_ARM_NEON
  return SumExpNegNeon(logits, most, count);
#endif
  double sum = 0.0;
  for (int v = 0; v < count; v++) sum += std::exp(static_cast<double>(logits[v] - most));
  return sum;
}

void GeluRange(float* PK_RESTRICT data, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    GeluAvx2(data, n);
    return;
  }
#elif PK_ARM_NEON
  GeluNeon(data, n);
  return;
#endif
  for (int i = 0; i < n; i++) {  // GPT-2's tanh approximation of GELU ("gelu_new")
    float v = data[i];
    data[i] = 0.5f * v * (1.0f + std::tanh(kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v)));
  }
}
#endif

void WidenFp16Row(const uint16_t* src, float* dst, int count) {
#if (PK_USE_APPLE_ACCELERATE && defined(__aarch64__)) || PK_ARM_NEON
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    uint16x8_t raw = vld1q_u16(src + i);
    float16x8_t half = vreinterpretq_f16_u16(raw);
    vst1q_f32(dst + i, vcvt_f32_f16(vget_low_f16(half)));
    vst1q_f32(dst + i + 4, vcvt_f32_f16(vget_high_f16(half)));
  }
  const float* halves = Halves();
  for (; i < count; i++) dst[i] = halves[src[i]];
#elif PK_X86_SIMD
  const float* halves = Halves();
  if (X86Features().f16c) {
    WidenFp16RowF16c(src, dst, count, halves);
    return;
  }
  for (int i = 0; i < count; i++) dst[i] = halves[src[i]];
#else
  const float* halves = Halves();
  for (int i = 0; i < count; i++) dst[i] = halves[src[i]];
#endif
}

void NarrowFp16Row(const float* src, uint16_t* dst, int count) {
#if (PK_USE_APPLE_ACCELERATE && defined(__aarch64__)) || PK_ARM_NEON
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    float16x8_t half = vcombine_f16(vcvt_f16_f32(vld1q_f32(src + i)), vcvt_f16_f32(vld1q_f32(src + i + 4)));
    vst1q_u16(dst + i, vreinterpretq_u16_f16(half));
  }
  for (; i < count; i++) dst[i] = FloatToHalf(src[i]);
#elif PK_X86_SIMD
  if (X86Features().f16c) {
    NarrowFp16RowF16c(src, dst, count);
    return;
  }
  for (int i = 0; i < count; i++) dst[i] = FloatToHalf(src[i]);
#else
  for (int i = 0; i < count; i++) dst[i] = FloatToHalf(src[i]);
#endif
}

void DequantizeInt8Row(const int8_t* src, float scale, float* dst, int count) {
#if (PK_USE_APPLE_ACCELERATE && defined(__aarch64__)) || PK_ARM_NEON
  int i = 0;
  float32x4_t vscale = vdupq_n_f32(scale);
  for (; i + 8 <= count; i += 8) {
    int8x8_t q8 = vld1_s8(src + i);
    int16x8_t q16 = vmovl_s8(q8);
    float32x4_t f0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q16)));
    float32x4_t f1 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q16)));
    vst1q_f32(dst + i, vmulq_f32(f0, vscale));
    vst1q_f32(dst + i + 4, vmulq_f32(f1, vscale));
  }
  for (; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
#elif PK_X86_SIMD
  if (X86Features().avx2Fma) {
    DequantizeInt8RowAvx2(src, scale, dst, count);
    return;
  }
  for (int i = 0; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
#else
  for (int i = 0; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
#endif
}

void LayerNormRow(const float* xr, int n, const float* w, const float* b, float* yr) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    LayerNormRowAvx2(xr, n, w, b, yr);
    return;
  }
#endif
  float mean = 0.0f, var = 0.0f;
  for (int i = 0; i < n; i++) mean += xr[i];
  mean /= static_cast<float>(n);
  for (int i = 0; i < n; i++) {
    float diff = xr[i] - mean;
    var += diff * diff;
  }
  float scale = 1.0f / std::sqrt(var / static_cast<float>(n) + kLayerNormEps);
  for (int i = 0; i < n; i++) yr[i] = (xr[i] - mean) * scale * w[i] + b[i];
}

#if PK_USE_APPLE_ACCELERATE
void LayerNorm(const float* x, int rows, int n, const std::vector<float>& w, const std::vector<float>& b, float* y) {
  for (int r = 0; r < rows; r++) {
    LayerNormRow(x + static_cast<size_t>(r) * n, n, w.data(), b.data(), y + static_cast<size_t>(r) * n);
  }
}
#endif

void MergeLogSumExp(double& rowMax, double& rowSum, double tileMax, double tileSum) {
  if (rowSum == 0.0) {
    rowMax = tileMax;
    rowSum = tileSum;
  } else if (tileMax > rowMax) {
    rowSum = rowSum * std::exp(rowMax - tileMax) + tileSum;
    rowMax = tileMax;
  } else {
    rowSum += tileSum * std::exp(tileMax - rowMax);
  }
}

}  // namespace

}  // namespace ProjectKey
