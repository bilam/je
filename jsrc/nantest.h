/**
 * Checks a contiguous array of `count` doubles for any NaN value
 */

#if (defined(__ARM_NEON) || defined(__ARM_NEON__)) && (defined(__aarch64__) || defined(_M_ARM64))

static inline int cblasnantest(const double *data, size_t count)
{
  size_t i = 0;

  // 1. Unrolled loop: process 8 doubles (64 bytes / 1 cache line) per iteration
  for (; i + 8 <= count; i += 8) {
    float64x2_t v0 = vld1q_f64(data + i);
    float64x2_t v1 = vld1q_f64(data + i + 2);
    float64x2_t v2 = vld1q_f64(data + i + 4);
    float64x2_t v3 = vld1q_f64(data + i + 6);

    // vceqq_f64 returns all 1s if v == v (not NaN), or all 0s if v is NaN
    uint64x2_t eq0 = vceqq_f64(v0, v0);
    uint64x2_t eq1 = vceqq_f64(v1, v1);
    uint64x2_t eq2 = vceqq_f64(v2, v2);
    uint64x2_t eq3 = vceqq_f64(v3, v3);

    // Bitwise AND all masks: any 0 lane (NaN) propagates as 0
    uint64x2_t all_valid = vandq_u64(vandq_u64(eq0, eq1),
                                     vandq_u64(eq2, eq3));

    // Reinterpret as uint32x4_t and find horizontal minimum across all 4x32-bit lanes.
    // If any double was NaN, its 64-bit mask is 0, making the minimum 0.
    if (vminvq_u32(vreinterpretq_u32_u64(all_valid)) == 0) {
      return 1;
    }
  }

  // 2. Process remaining pairs of 2 doubles
  for (; i + 2 <= count; i += 2) {
    float64x2_t v = vld1q_f64(data + i);
    uint64x2_t eq = vceqq_f64(v, v);
    if (vminvq_u32(vreinterpretq_u32_u64(eq)) == 0) {
      return 1;
    }
  }

  // 3. Scalar tail for single remaining element (if count is odd)
  if (i < count && _isnan(data[i])) {
    return 1;
  }

  return 0;
}

#elif defined(__wasm_simd128__)

#include <wasm_simd128.h>

// Double-precision (f64x2)
static inline int cblasnantest(const double *data, size_t count)
{
  size_t i = 0;

  for (; i + 8 <= count; i += 8) {
    v128_t v0 = wasm_v128_load(data + i);
    v128_t v1 = wasm_v128_load(data + i + 2);
    v128_t v2 = wasm_v128_load(data + i + 4);
    v128_t v3 = wasm_v128_load(data + i + 6);

    v128_t all_valid = wasm_v128_and(
                         wasm_v128_and(wasm_f64x2_eq(v0, v0), wasm_f64x2_eq(v1, v1)),
                         wasm_v128_and(wasm_f64x2_eq(v2, v2), wasm_f64x2_eq(v3, v3))
                       );

    // Use wasm_i64x2_bitmask (or !wasm_i64x2_all_true(all_valid))
    if (wasm_i64x2_bitmask(all_valid) != 0x3) {
      return 1;
    }
  }

  for (; i + 2 <= count; i += 2) {
    v128_t v = wasm_v128_load(data + i);
    if (wasm_i64x2_bitmask(wasm_f64x2_eq(v, v)) != 0x3) {
      return 1;
    }
  }

  for (; i < count; i++) {
    if (data[i] != data[i]) {
      return 1;
    }
  }
  return 0;
}

#elif C_AVX2 || EMU_AVX2

static inline int cblasnantest(const double *data, size_t count)
{
  size_t i = 0;

  // 1. Unrolled loop: process 16 doubles (128 bytes) per iteration
  for (; i + 16 <= count; i += 16) {
    __m256d v0 = _mm256_loadu_pd(data + i);
    __m256d v1 = _mm256_loadu_pd(data + i + 4);
    __m256d v2 = _mm256_loadu_pd(data + i + 8);
    __m256d v3 = _mm256_loadu_pd(data + i + 12);

    // _CMP_UNORD_Q returns all 1s in lanes where either operand is NaN
    __m256d m0 = _mm256_cmp_pd(v0, v0, _CMP_UNORD_Q);
    __m256d m1 = _mm256_cmp_pd(v1, v1, _CMP_UNORD_Q);
    __m256d m2 = _mm256_cmp_pd(v2, v2, _CMP_UNORD_Q);
    __m256d m3 = _mm256_cmp_pd(v3, v3, _CMP_UNORD_Q);

    // Combine masks with bitwise OR and extract sign bits
    __m256d combined = _mm256_or_pd(_mm256_or_pd(m0, m1),
                                    _mm256_or_pd(m2, m3));

    if (_mm256_movemask_pd(combined) != 0) {
      return 1;
    }
  }

  // 2. Process remaining chunks of 4 doubles
  for (; i + 4 <= count; i += 4) {
    __m256d v = _mm256_loadu_pd(data + i);
    __m256d m = _mm256_cmp_pd(v, v, _CMP_UNORD_Q);
    if (_mm256_movemask_pd(m) != 0) {
      return 1;
    }
  }

  // 3. Scalar tail for remaining 1-3 elements
  for (; i < count; i++) {
    if (_isnan(data[i])) {
      return 1;
    }
  }

  return 0;
}

#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)

static inline int cblasnantest(const double *data, size_t count)
{
  size_t i = 0;

  // 1. Unrolled loop: process 8 doubles (64 bytes / 1 cache line) per iteration
  for (; i + 8 <= count; i += 8) {
    __m128d v0 = _mm_loadu_pd(data + i);
    __m128d v1 = _mm_loadu_pd(data + i + 2);
    __m128d v2 = _mm_loadu_pd(data + i + 4);
    __m128d v3 = _mm_loadu_pd(data + i + 6);

    // _mm_cmpunord_pd sets all 1s in lanes where either operand is NaN
    __m128d m0 = _mm_cmpunord_pd(v0, v0);
    __m128d m1 = _mm_cmpunord_pd(v1, v1);
    __m128d m2 = _mm_cmpunord_pd(v2, v2);
    __m128d m3 = _mm_cmpunord_pd(v3, v3);

    // Combine masks with bitwise OR and extract sign bits
    __m128d combined = _mm_or_pd(_mm_or_pd(m0, m1),
                                 _mm_or_pd(m2, m3));

    if (_mm_movemask_pd(combined) != 0) {
      return 1;
    }
  }

  // 2. Process remaining pairs of 2 doubles
  for (; i + 2 <= count; i += 2) {
    __m128d v = _mm_loadu_pd(data + i);
    __m128d m = _mm_cmpunord_pd(v, v);
    if (_mm_movemask_pd(m) != 0) {
      return 1;
    }
  }

  // 3. Scalar tail for single remaining element (if count is odd)
  if (i < count && _isnan(data[i])) {
    return 1;
  }

  return 0;
}

#elif defined(__arm__) || defined(__aarch32__)

// Helper: 1 if x != 0, 0 if x == 0 (branchless on ARM using ASR/LSR)
#define NONZERO_BIT32(x) (((x) | -(x)) >> 31)

static inline int is_nan_vfp_int32(const double *p)
{
  uint32_t words[2];
  memcpy(words, p, sizeof(words)); // Little-endian: words[0] = low, words[1] = high
  uint32_t hi = words[1] & 0x7FFFFFFFu;
  uint32_t folded = hi | NONZERO_BIT32(words[0]);
  return folded > 0x7FF00000u;
}

static inline int cblasnantest(const double *data, size_t count)
{
  size_t i = 0;

  // 8-way unrolled loop: processes 8 doubles (64 bytes) using pure 32-bit ARM registers.
  // Zero VFP instructions, zero vmrs stalls, and safe under -ffast-math.
  for (; i + 8 <= count; i += 8) {
    uint32_t w[16];
    memcpy(w, data + i, sizeof(w)); // Compiles to LDM / LDRD on ARMv6/ARMv7

    uint32_t f0 = (w[1]  & 0x7FFFFFFFu) | NONZERO_BIT32(w[0]);
    uint32_t f1 = (w[3]  & 0x7FFFFFFFu) | NONZERO_BIT32(w[2]);
    uint32_t f2 = (w[5]  & 0x7FFFFFFFu) | NONZERO_BIT32(w[4]);
    uint32_t f3 = (w[7]  & 0x7FFFFFFFu) | NONZERO_BIT32(w[6]);
    uint32_t f4 = (w[9]  & 0x7FFFFFFFu) | NONZERO_BIT32(w[8]);
    uint32_t f5 = (w[11] & 0x7FFFFFFFu) | NONZERO_BIT32(w[10]);
    uint32_t f6 = (w[13] & 0x7FFFFFFFu) | NONZERO_BIT32(w[12]);
    uint32_t f7 = (w[15] & 0x7FFFFFFFu) | NONZERO_BIT32(w[14]);

    // Subtracting 0x7FF00001 sets the sign bit (bit 31) if and only if f > 0x7FF00000.
    // Bitwise OR across all 8 results checks all 8 doubles in a single sign-bit test!
    uint32_t any_nan =
      (0x7FF00000u - f0) |
      (0x7FF00000u - f1) |
      (0x7FF00000u - f2) |
      (0x7FF00000u - f3) |
      (0x7FF00000u - f4) |
      (0x7FF00000u - f5) |
      (0x7FF00000u - f6) |
      (0x7FF00000u - f7);

    if (any_nan & 0x80000000u) {
      return 1;
    }
  }

  // Scalar tail for remaining 0-7 elements
  for (; i < count; i++) {
    if (is_nan_vfp_int32(data + i)) {
      return 1;
    }
  }

  return 0;
}

#else

/* using pure standard C with an 8-way branchless unrolled loop. */

static inline int cblasnantest(const double *data, size_t count)
{
  size_t i = 0;

  // 1. 8-way unrolled branchless loop (64 bytes / 1 cache line per iteration)
  // Using bitwise `|` instead of logical `||` removes short-circuit branches,
  // allowing GCC/Clang/MSVC at -O3 to auto-vectorize into AVX2/SSE2/NEON.
  for (; i + 8 <= count; i += 8) {
    double d0 = data[i];
    double d1 = data[i + 1];
    double d2 = data[i + 2];
    double d3 = data[i + 3];
    double d4 = data[i + 4];
    double d5 = data[i + 5];
    double d6 = data[i + 6];
    double d7 = data[i + 7];

    unsigned int has_nan =
      (unsigned int)(d0 != d0) |
      (unsigned int)(d1 != d1) |
      (unsigned int)(d2 != d2) |
      (unsigned int)(d3 != d3) |
      (unsigned int)(d4 != d4) |
      (unsigned int)(d5 != d5) |
      (unsigned int)(d6 != d6) |
      (unsigned int)(d7 != d7);

    if (has_nan) {
      return 1;
    }
  }

  // 2. Scalar tail for remaining 0-7 elements
  for (; i < count; i++) {
    if (_isnan(data[i])) {
      return 1;
    }
  }

  return 0;
}

#endif

#if NO_NAN
#define nantest(data,count) cblasnantest(data,count)
#elif (defined(__ARM_NEON) || defined(__ARM_NEON__)) && (defined(__aarch64__) || defined(_M_ARM64))
#define nantest(data,count) 0
#else
#undef cblasnantest
#define cblasnantest(data,count) 0
#define nantest(data,count) 0
#endif
