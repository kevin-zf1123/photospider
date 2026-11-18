// Copyright 2026 Photospider Authors
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <immintrin.h>
#endif

#if defined(__x86_64__) && defined(__clang__) && __has_include(<cpuid.h>)
#include <cpuid.h>
#endif

namespace ps::plugin_internal::transform {
// Eight-output packets with identical alternating unit and weighted phases.
struct AreaRun {
  std::uint64_t x, groups;
  std::int64_t source;
  std::size_t weights;
  bool unit_first, unit_right;
};

#if defined(__aarch64__) || defined(__SSE2__)
// Four output pairs share the same source step. Load the two phases' shared
// neighbours once and apply the actual precomputed double weights.
using LinearDouble4 = double __attribute__((vector_size(32)));
struct LinearPhases {
  LinearDouble4 even, odd;
};
struct LinearWeights {
  LinearDouble4 a, b, c, d;
};

template <class T, unsigned Step, unsigned Odd, bool ExactProducts = false>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
__attribute__((always_inline)) inline LinearPhases reconstruct_phases(
    const unsigned char* input, const LinearWeights& weights) {
  using D = LinearDouble4;
  using F = float __attribute__((vector_size(16)));
  using V = std::conditional_t<sizeof(T) == 4, F, D>;
  V a, b, c;
  if constexpr (Step == 1) {
    std::memcpy(&a, input, sizeof(V));
    std::memcpy(&b, input + sizeof(T), sizeof(V));
    if constexpr (Odd)
      std::memcpy(&c, input + 2 * sizeof(T), sizeof(V));
  } else {
#if defined(__aarch64__)
    if constexpr (sizeof(T) == 4) {
      const auto v = vld3q_f32(reinterpret_cast<const float*>(input));
      a = v.val[0];
      b = v.val[1];
      c = v.val[2];
    } else {
      const auto lo = vld3q_f64(reinterpret_cast<const double*>(input));
      const auto hi = vld3q_f64(reinterpret_cast<const double*>(input) + 6);
      a = __builtin_shufflevector(lo.val[0], hi.val[0], 0, 1, 2, 3);
      b = __builtin_shufflevector(lo.val[1], hi.val[1], 0, 1, 2, 3);
      c = __builtin_shufflevector(lo.val[2], hi.val[2], 0, 1, 2, 3);
    }
#else
    V x, y, z;
    std::memcpy(&x, input, sizeof(V));
    std::memcpy(&y, input + sizeof(V), sizeof(V));
    std::memcpy(&z, input + 2 * sizeof(V), sizeof(V));
    const V aa = __builtin_shufflevector(x, y, 0, 3, 6, 6);
    const V bb = __builtin_shufflevector(x, y, 1, 4, 7, 7);
    const V cc = __builtin_shufflevector(x, y, 2, 5, 5, 5);
    a = __builtin_shufflevector(aa, z, 0, 1, 2, 5);
    b = __builtin_shufflevector(bb, z, 0, 1, 2, 6);
    c = __builtin_shufflevector(cc, z, 0, 1, 4, 7);
#endif
  }
  const D da = __builtin_convertvector(a, D),
          db = __builtin_convertvector(b, D);
  D second_left, second_right;
  if constexpr (Odd == 0) {
    second_left = da;
    second_right = db;
  } else if constexpr (Odd == 1) {
    second_left = db;
    second_right = __builtin_convertvector(c, D);
  } else {
    T tail;
    std::memcpy(&tail, input + 12 * sizeof(T), sizeof(T));
    V last{tail};
    second_left = __builtin_convertvector(c, D);
    second_right = __builtin_convertvector(
        __builtin_shufflevector(a, last, 1, 2, 3, 4), D);
  }
#if defined(__aarch64__)
  if constexpr (ExactProducts && sizeof(T) == 4) {
    // A binary32 sample and a right weight with at most 29 significant
    // bits multiply exactly in binary64. Fusing this exact product with the
    // already rounded left term preserves the separate multiply/add result.
    const auto sum = [](D a, D b, D x, D w) {
      const auto lo = vfmaq_f64(__builtin_shufflevector(a, a, 0, 1) *
                                    __builtin_shufflevector(b, b, 0, 1),
                                __builtin_shufflevector(x, x, 0, 1),
                                __builtin_shufflevector(w, w, 0, 1));
      const auto hi = vfmaq_f64(__builtin_shufflevector(a, a, 2, 3) *
                                    __builtin_shufflevector(b, b, 2, 3),
                                __builtin_shufflevector(x, x, 2, 3),
                                __builtin_shufflevector(w, w, 2, 3));
      return __builtin_shufflevector(lo, hi, 0, 1, 2, 3);
    };
    return {sum(da, weights.a, db, weights.b),
            sum(second_left, weights.c, second_right, weights.d)};
  }
#endif
  return {da * weights.a + db * weights.b,
          second_left * weights.c + second_right * weights.d};
}
template <class T, unsigned Step, unsigned Odd>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
void interpolate_run(const unsigned char* input, const double* weights,
                     std::uint64_t groups, double* out) {
#if defined(__aarch64__)
  using Float4 = float __attribute__((vector_size(16)));
  LinearDouble4 left{};
  if constexpr (std::is_same_v<T, float> && Step == 1) {
    if (groups) {
      Float4 samples;
      std::memcpy(&samples, input, sizeof(samples));
      left = __builtin_convertvector(samples, LinearDouble4);
    }
  }
#endif
  for (std::uint64_t g = 0; g < groups; ++g) {
    LinearWeights q;
    std::memcpy(&q, weights + 16 * g, sizeof(q));
    const auto* source = input + 4 * g * Step * sizeof(T);
#if defined(__aarch64__)
    const auto v = [&] {
      if constexpr (std::is_same_v<T, float> && Step == 1) {
        // The next four inputs supply the current packet's right neighbours
        // and the following packet's left values. Only one or two more
        // source elements belong to the final packet.
        Float4 samples{};
        if (g + 1 < groups)
          std::memcpy(&samples, source + sizeof(samples), sizeof(samples));
        else
          std::memcpy(&samples, source + sizeof(samples),
                      (1 + Odd) * sizeof(T));
        const auto next = __builtin_convertvector(samples, LinearDouble4);
        const auto right = __builtin_shufflevector(left, next, 1, 2, 3, 4);
        const auto even = left * q.a + right * q.b;
        const auto odd =
            Odd ? right * q.c +
                      __builtin_shufflevector(left, next, 2, 3, 4, 5) * q.d
                : left * q.c + right * q.d;
        left = next;
        return LinearPhases{even, odd};
      }
      return reconstruct_phases<T, Step, Odd>(source, q);
    }();
#else
    const auto v = reconstruct_phases<T, Step, Odd>(source, q);
#endif
    const auto lo = __builtin_shufflevector(v.even, v.odd, 0, 4, 1, 5),
               hi = __builtin_shufflevector(v.even, v.odd, 2, 6, 3, 7);
    std::memcpy(out + 8 * g, &lo, sizeof(lo));
    std::memcpy(out + 8 * g + 4, &hi, sizeof(hi));
  }
}
template <class T>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
__attribute__((always_inline)) inline void store_linear_pair(
    unsigned char* out, LinearPhases top, LinearPhases bottom, double a,
    double b) {
  using F = float __attribute__((vector_size(16)));
  using V = std::conditional_t<sizeof(T) == 4, F, LinearDouble4>;
  const V even = __builtin_convertvector(a * top.even + b * bottom.even, V);
  const V odd = __builtin_convertvector(a * top.odd + b * bottom.odd, V);
  const auto lo = __builtin_shufflevector(even, odd, 0, 4, 1, 5),
             hi = __builtin_shufflevector(even, odd, 2, 6, 3, 7);
  std::memcpy(out, &lo, sizeof(lo));
  std::memcpy(out + sizeof(lo), &hi, sizeof(hi));
}
enum class VerticalPattern { General, SharedMiddle, SharedNext };
struct VerticalMix {
  unsigned first, second;
  double a, b;
};
#if defined(__x86_64__) && defined(__clang__)
#define PS_LINEAR_INLINE __attribute__((always_inline, target("avx2")))
#else
#define PS_LINEAR_INLINE __attribute__((always_inline))
#endif
template <class T, unsigned Step, unsigned Odd, bool Exact = false>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
void linear_band(const unsigned char* const input[], unsigned input_rows,
                 const VerticalMix mix[], unsigned height,
                 VerticalPattern pattern, const double* weights,
                 std::uint64_t groups, unsigned char* output,
                 std::ptrdiff_t row_stride) {
  using F = float __attribute__((vector_size(16)));
  using V = std::conditional_t<sizeof(T) == 4, F, LinearDouble4>;
  for (std::uint64_t g = 0; g < groups; ++g) {
    LinearWeights q;
    std::memcpy(&q, weights + 16 * g, sizeof(q));
    if (pattern != VerticalPattern::General) {
      const auto offset = g * 4 * Step * sizeof(T);
      const auto load = [&](unsigned r) PS_LINEAR_INLINE {
        return reconstruct_phases<T, Step, Odd, Exact>(input[r] + offset, q);
      };  // NOLINT(readability/braces)
      const auto store = [&](unsigned y, LinearPhases top,
                             LinearPhases bottom) PS_LINEAR_INLINE {
        store_linear_pair<T>(output +
                                 static_cast<std::ptrdiff_t>(y) * row_stride +
                                 8 * g * sizeof(T),
                             top, bottom, mix[y].a, mix[y].b);
      };  // NOLINT(readability/braces)
      if (pattern == VerticalPattern::SharedMiddle) {
        for (unsigned pair = 0; pair < 4; ++pair) {
          const auto top = load(3 * pair), middle = load(3 * pair + 1);
          store(2 * pair, top, middle);
          const auto bottom = load(3 * pair + 2);
          store(2 * pair + 1, middle, bottom);
        }
      } else {
        auto top = load(0);
        for (unsigned pair = 0; pair < 4; ++pair) {
          const auto second = load(3 * pair + 1);
          store(2 * pair, top, second);
          const auto third = load(3 * pair + 2), last = load(3 * pair + 3);
          store(2 * pair + 1, third, last);
          top = last;
        }
      }
      continue;
    }
    LinearPhases values[16];
    for (unsigned i = 0; i < input_rows; ++i)
      values[i] = reconstruct_phases<T, Step, Odd, Exact>(
          input[i] + 4 * g * Step * sizeof(T), q);
    for (unsigned y = 0; y < height; ++y) {
      const auto v = mix[y];
      auto* out = output + static_cast<std::ptrdiff_t>(y) * row_stride +
                  8 * g * sizeof(T);
      if (v.b != 0) {
        store_linear_pair<T>(out, values[v.first], values[v.second], v.a, v.b);
      } else {
        const V ev = __builtin_convertvector(values[v.first].even, V),
                od = __builtin_convertvector(values[v.first].odd, V);
        const auto lo = __builtin_shufflevector(ev, od, 0, 4, 1, 5),
                   hi = __builtin_shufflevector(ev, od, 2, 6, 3, 7);
        std::memcpy(out, &lo, sizeof(lo));
        std::memcpy(out + sizeof(lo), &hi, sizeof(hi));
      }
    }
  }
}

#undef PS_LINEAR_INLINE

template <class T, unsigned Odd>
void decimating_linear_band(const unsigned char* const input[],
                            unsigned input_rows, const VerticalMix mix[],
                            unsigned height, VerticalPattern pattern,
                            const double* weights, std::uint64_t groups,
                            unsigned char* out, std::ptrdiff_t row_stride,
                            [[maybe_unused]] bool exact_products) {
#if defined(__aarch64__)
  if constexpr (std::is_same_v<T, float>) {
    if (exact_products) {
      linear_band<T, 3, Odd, true>(input, input_rows, mix, height, pattern,
                                   weights, groups, out, row_stride);
      return;
    }
  }
#endif
  linear_band<T, 3, Odd>(input, input_rows, mix, height, pattern, weights,
                         groups, out, row_stride);
}
template <class T, bool UnitFirst, bool UnitRight>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
void mixed_area_run(const unsigned char* copy_source,
                    const unsigned char* other_source, unsigned char* unit_out,
                    unsigned char* blend_out, const double* weights,
                    std::uint64_t groups, double unit_weight,
                    double other_weight) {
#if defined(__x86_64__) && defined(__clang__)
  constexpr unsigned lanes = 4;
#else
  constexpr unsigned lanes = 2;
#endif
  using D = double __attribute__((vector_size(lanes * sizeof(double))));
  using F = float __attribute__((vector_size(lanes * sizeof(float))));
  using V = std::conditional_t<sizeof(T) == 4, F, D>;
  for (std::uint64_t g = 0; g < groups; ++g) {
    for (unsigned k = 0; k < 4; k += lanes) {
      const auto i = 4 * g + k;
      V copy_left, copy_right, other_left, other_right;
      std::memcpy(&copy_left, copy_source + i * sizeof(T), sizeof(V));
      std::memcpy(&copy_right, copy_source + (i + 1) * sizeof(T), sizeof(V));
      std::memcpy(&other_left, other_source + i * sizeof(T), sizeof(V));
      std::memcpy(&other_right, other_source + (i + 1) * sizeof(T), sizeof(V));
      D a, b;
      std::memcpy(&a, weights + 12 * g + k, sizeof(D));
      std::memcpy(&b, weights + 12 * g + k + 4, sizeof(D));
      const D horizontal_copy = a * __builtin_convertvector(copy_left, D) +
                                b * __builtin_convertvector(copy_right, D);
      const D horizontal_other = a * __builtin_convertvector(other_left, D) +
                                 b * __builtin_convertvector(other_right, D);
      const V original = UnitRight ? copy_right : copy_left;
      const D axial =
          unit_weight * __builtin_convertvector(original, D) +
          other_weight *
              __builtin_convertvector(UnitRight ? other_right : other_left, D);
      const D combined =
          unit_weight * horizontal_copy + other_weight * horizontal_other;
      const V horizontal = __builtin_convertvector(horizontal_copy, V),
              vertical = __builtin_convertvector(axial, V),
              filtered = __builtin_convertvector(combined, V);
      const V even0 = UnitFirst ? original : horizontal,
              odd0 = UnitFirst ? horizontal : original;
      const V even1 = UnitFirst ? vertical : filtered,
              odd1 = UnitFirst ? filtered : vertical;
      auto* copy_dest = unit_out + 2 * i * sizeof(T);
      auto* blend_dest = blend_out + 2 * i * sizeof(T);
      if constexpr (lanes == 4) {
        const V lo0 = __builtin_shufflevector(even0, odd0, 0, 4, 1, 5),
                hi0 = __builtin_shufflevector(even0, odd0, 2, 6, 3, 7);
        const V lo1 = __builtin_shufflevector(even1, odd1, 0, 4, 1, 5),
                hi1 = __builtin_shufflevector(even1, odd1, 2, 6, 3, 7);
        std::memcpy(copy_dest, &lo0, sizeof(V));
        std::memcpy(copy_dest + sizeof(V), &hi0, sizeof(V));
        std::memcpy(blend_dest, &lo1, sizeof(V));
        std::memcpy(blend_dest + sizeof(V), &hi1, sizeof(V));
      } else {
        const auto row0 = __builtin_shufflevector(even0, odd0, 0, 2, 1, 3);
        const auto row1 = __builtin_shufflevector(even1, odd1, 0, 2, 1, 3);
        std::memcpy(copy_dest, &row0, sizeof(row0));
        std::memcpy(blend_dest, &row1, sizeof(row1));
      }
    }
  }
}

// Deinterleave twelve consecutive samples into their three source phases.
template <class T, class Result>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
__attribute__((always_inline)) inline void load_phase_triplet(
    const unsigned char* input, Result (&result)[3]) {
  using F = float __attribute__((vector_size(16)));
  using V = std::conditional_t<sizeof(T) == 4, F, LinearDouble4>;
  V low[3];
#if defined(__aarch64__)
  if constexpr (sizeof(T) == 4) {
    const auto triple = vld3q_f32(reinterpret_cast<const float*>(input));
    for (unsigned r = 0; r < 3; ++r)
      low[r] = triple.val[r];
  } else {
    const auto l = vld3q_f64(reinterpret_cast<const double*>(input));
    const auto h = vld3q_f64(reinterpret_cast<const double*>(input) + 6);
    for (unsigned r = 0; r < 3; ++r)
      low[r] = __builtin_shufflevector(l.val[r], h.val[r], 0, 1, 2, 3);
  }
#else
  V x, y, z;
  std::memcpy(&x, input, sizeof(V));
  std::memcpy(&y, input + sizeof(V), sizeof(V));
  std::memcpy(&z, input + 2 * sizeof(V), sizeof(V));
  const V aa = __builtin_shufflevector(x, y, 0, 3, 6, 6),
          bb = __builtin_shufflevector(x, y, 1, 4, 7, 7),
          cc = __builtin_shufflevector(x, y, 2, 5, 5, 5);
  low[0] = __builtin_shufflevector(aa, z, 0, 1, 2, 5);
  low[1] = __builtin_shufflevector(bb, z, 0, 1, 2, 6);
  low[2] = __builtin_shufflevector(cc, z, 0, 1, 4, 7);
#endif
  for (unsigned r = 0; r < 3; ++r)
    result[r] = __builtin_convertvector(low[r], Result);
}

// Combine two overlapping phases in the original Double reduction order.
template <unsigned Even, unsigned Offset, unsigned Odd, class V, auto... I>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
__attribute__((always_inline)) inline void convolve_phase_vectors(
    const V (&low)[3], const V (&high)[3], const double* weights, double* out,
    std::index_sequence<I...>) {
  using D = LinearDouble4;
  D even{}, odd{};
  const auto tap = [&](auto n) {
    constexpr unsigned j = decltype(n)::value, r = j % 3, shift = j / 3;
    const auto v = __builtin_shufflevector(low[r], high[r], shift + 0,
                                           shift + 1, shift + 2, shift + 3);
    const auto samples = __builtin_convertvector(v, D);
    if constexpr (j < Even) {
      D weight;
      std::memcpy(&weight, weights + 4 * j, sizeof(D));
      if constexpr (j == 0)
        even = samples * weight;
      else
        even += samples * weight;
    }
    if constexpr (j >= Offset && j < Offset + Odd) {
      D weight;
      std::memcpy(&weight, weights + 4 * (Even + j - Offset), sizeof(D));
      if constexpr (j == Offset)
        odd = samples * weight;
      else
        odd += samples * weight;
    }
  };
  (tap(std::integral_constant<std::size_t, I>{}), ...);
  const D a = __builtin_shufflevector(even, odd, 0, 4, 1, 5),
          b = __builtin_shufflevector(even, odd, 2, 6, 3, 7);
  std::memcpy(out, &a, sizeof(D));
  std::memcpy(out + 4, &b, sizeof(D));
}

template <unsigned Even, unsigned Offset, class T, unsigned Odd, auto... I>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
__attribute__((always_inline)) inline void convolve_phase_packet(
    const unsigned char* input, const double* weights, double* out,
    std::index_sequence<I...> taps) {
  using F = float __attribute__((vector_size(16)));
  using V = std::conditional_t<sizeof(T) == 4, F, LinearDouble4>;
  constexpr unsigned extent = std::max(Even, Offset + Odd);
  static_assert(extent >= 3 && extent <= 15);
  V low[3], high[3]{};
  load_phase_triplet<T>(input, low);
  for (unsigned i = 12; i < 9 + extent; ++i) {
    T v;
    std::memcpy(&v, input + i * sizeof(T), sizeof(T));
    high[i % 3][i / 3 - 4] = v;
  }
  convolve_phase_vectors<Even, Offset, Odd>(low, high, weights, out, taps);
}

template <class T, unsigned Odd>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
void cubic_span(const unsigned char* src, const double* weights, double* out,
                std::uint64_t groups) {
  if (!groups)
    return;
  LinearDouble4 current[3];
  load_phase_triplet<T>(src, current);
  constexpr auto taps = std::make_index_sequence<4 + Odd>{};
  for (std::uint64_t g = 0; g + 1 < groups; ++g) {
    LinearDouble4 next[3];
    load_phase_triplet<T>(src + (g + 1) * 12 * sizeof(T), next);
    convolve_phase_vectors<4, Odd, 4>(current, next, weights + 32 * g,
                                      out + 8 * g, taps);
    for (unsigned r = 0; r < 3; ++r)
      current[r] = next[r];
  }
  // The last packet can end at the view boundary. Only its selected
  // tail samples may be read beyond the twelve already in registers.
  LinearDouble4 tail[3]{};
  for (unsigned r = 0; r < 1 + Odd; ++r) {
    T value;
    std::memcpy(&value, src + (groups * 12 + r) * sizeof(T), sizeof(T));
    tail[r][0] = static_cast<double>(value);
  }
  convolve_phase_vectors<4, Odd, 4>(current, tail, weights + 32 * (groups - 1),
                                    out + 8 * (groups - 1), taps);
}
template <unsigned EvenCount, class T, unsigned OddCount = EvenCount>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
void convolve_stride_three(const unsigned char* input, const double* weights,
                           double* out, unsigned odd) {
  if (odd == 1)
    convolve_phase_packet<EvenCount, 1, T, OddCount>(
        input, weights, out,
        std::make_index_sequence<std::max(EvenCount, OddCount + 1)>{});
  else
    convolve_phase_packet<EvenCount, 2, T, OddCount>(
        input, weights, out,
        std::make_index_sequence<std::max(EvenCount, OddCount + 2)>{});
}
#endif
#if defined(__x86_64__) && defined(__clang__)
enum class IntelCoreType { Other, Performance, Efficiency };

// CPUID leaf 1Ah describes the logical processor running this invocation.
// Only the capability is process-wide. A migrated invocation remains valid
// because both kernels use the already verified AVX2 feature set.
inline IntelCoreType current_intel_core_type() {
#if __has_include(<cpuid.h>)
  static const bool reports_core_type = [] {
    unsigned vendor = 0;
    if (__get_cpuid_max(0, &vendor) < 0x1a || vendor != signature_INTEL_ebx)
      return false;
    unsigned a, b, c, d;
    __cpuid_count(7, 0, a, b, c, d);
    return (d & (1u << 15)) != 0;
  }();
  if (reports_core_type) {
    unsigned a, b, c, d;
    __cpuid_count(0x1a, 0, a, b, c, d);
    if ((a >> 24) == 0x40)
      return IntelCoreType::Performance;
    if ((a >> 24) == 0x20)
      return IntelCoreType::Efficiency;
  }
#endif
  return IntelCoreType::Other;
}

struct BoxSamples8 {
  __m256 top0, top1, bottom0, bottom1;
};
__attribute__((target("avx2"))) inline BoxSamples8 load_box_eight(
    const unsigned char* top, const unsigned char* bottom, std::uint64_t x) {
  const auto* t = reinterpret_cast<const float*>(top) + 2 * x;
  const auto* b = reinterpret_cast<const float*>(bottom) + 2 * x;
  return {_mm256_loadu_ps(t), _mm256_loadu_ps(t + 8), _mm256_loadu_ps(b),
          _mm256_loadu_ps(b + 8)};
}
__attribute__((target("avx2"))) inline __m256i box_magnitude_bits(
    BoxSamples8 v) {
  return _mm256_castps_si256(_mm256_or_ps(_mm256_or_ps(v.top0, v.top1),
                                          _mm256_or_ps(v.bottom0, v.bottom1)));
}
template <bool Streaming>
__attribute__((target("avx2"))) inline void store_box_eight(
    BoxSamples8 v, unsigned char* dest) {
  const auto a = _mm256_hadd_ps(v.top0, v.top1),
             b = _mm256_hadd_ps(v.bottom0, v.bottom1);
  const auto avg = _mm256_mul_ps(_mm256_add_ps(a, b), _mm256_set1_ps(.25f));
  const auto packed = _mm256_permute4x64_epi64(_mm256_castps_si256(avg),
                                               _MM_SHUFFLE(3, 1, 2, 0));
  if constexpr (Streaming) {
    if (!(reinterpret_cast<std::uintptr_t>(dest) & 31)) {
      _mm256_stream_si256(reinterpret_cast<__m256i*>(dest), packed);
    } else {
      _mm_stream_si128(reinterpret_cast<__m128i*>(dest),
                       _mm256_castsi256_si128(packed));
      _mm_stream_si128(reinterpret_cast<__m128i*>(dest + 16),
                       _mm256_extracti128_si256(packed, 1));
    }
  } else {
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(dest), packed);
  }
}

template <bool Streaming>
__attribute__((target("avx2"))) inline std::uint64_t bounded_box_row(
    const unsigned char* top, const unsigned char* bottom, unsigned char* out,
    std::uint64_t width) {
  std::uint64_t x = 0;
  for (; width - x >= 16; x += 16) {
    const auto first = load_box_eight(top, bottom, x),
               second = load_box_eight(top, bottom, x + 8);
    // A clear high exponent bit proves |v| < 2 for every source word.
    // Keep the eight-output check for the rest of the bounded domain.
    const auto bits =
        _mm256_or_si256(box_magnitude_bits(first), box_magnitude_bits(second));
    if (!_mm256_testz_si256(bits, _mm256_set1_epi32(0x40000000)))
      break;
    store_box_eight<Streaming>(first, out + x * 4);
    store_box_eight<Streaming>(second, out + (x + 8) * 4);
  }
  for (; width - x >= 8; x += 8) {
    const auto values = load_box_eight(top, bottom, x);
    const auto bits = _mm256_and_si256(box_magnitude_bits(values),
                                       _mm256_set1_epi32(INT32_MAX));
    if (_mm256_movemask_ps(_mm256_castsi256_ps(
            _mm256_cmpgt_epi32(bits, _mm256_set1_epi32(0x40800000)))))
      break;
    store_box_eight<Streaming>(values, out + x * 4);
  }
  if constexpr (Streaming) {
    if (x)
      _mm_sfence();
  }
  return x;
}

__attribute__((target("avx2"))) inline __m256d half_horizontal_avx2(__m256d a,
                                                                    __m256d b) {
  const auto half = _mm256_set1_pd(.5);
  const auto even = _mm256_unpacklo_pd(a, b), odd = _mm256_unpackhi_pd(a, b);
  return _mm256_add_pd(_mm256_mul_pd(even, half), _mm256_mul_pd(odd, half));
}

// Preserve the scalar order, including scaling before addition at the
// extremes of binary64. UNPACK groups lanes 0,2,1,3 before the final store.
__attribute__((target("avx2"))) inline std::uint64_t half_double_row_avx2(
    const unsigned char* top, const unsigned char* bottom, unsigned char* out,
    std::uint64_t w) {
  const auto half = _mm256_set1_pd(.5), zero = _mm256_setzero_pd();
  std::uint64_t x = 0;
#pragma clang loop unroll_count(4)
  for (; w - x >= 4; x += 4) {
    const auto* t = reinterpret_cast<const double*>(top) + 2 * x;
    const auto* u = reinterpret_cast<const double*>(bottom) + 2 * x;
    const auto t0 = _mm256_loadu_pd(t), t1 = _mm256_loadu_pd(t + 4);
    const auto b0 = _mm256_loadu_pd(u), b1 = _mm256_loadu_pd(u + 4);
    // Preserve the established two-lane path's NaN payload selection.
    // A clear exponent bit in every lane rules out both NaNs and infinities.
    const auto bits = _mm256_castpd_si256(
        _mm256_or_pd(_mm256_or_pd(t0, t1), _mm256_or_pd(b0, b1)));
    const auto exponent = _mm256_set1_epi64x(INT64_C(0x7ff0000000000000));
    const auto suspect =
        _mm256_cmpeq_epi64(_mm256_and_si256(bits, exponent), exponent);
    if (_mm256_movemask_pd(_mm256_castsi256_pd(suspect)))
      break;
    const auto a = half_horizontal_avx2(t0, t1),
               b = half_horizontal_avx2(b0, b1);
    // Positive half weights preserve the sign of zero. A final addition
    // of +0 preserves the scalar accumulator's zero sign in each rounding mode.
    const auto avg = _mm256_add_pd(
        zero, _mm256_add_pd(_mm256_mul_pd(a, half), _mm256_mul_pd(b, half)));
    _mm256_storeu_pd(reinterpret_cast<double*>(out) + x,
                     _mm256_permute4x64_pd(avg, _MM_SHUFFLE(3, 1, 2, 0)));
  }
  return x;
}
#elif defined(__aarch64__)
// For biased exponents 512 through 1535, the pair sums, their differences
// down to the least input bit, and division by four stay normal or zero.
// Scaling the final pairwise sum then gives the same binary64 result as
// scaling before each addition, without overflow or intermediate underflow.
inline std::uint64_t bounded_double_box_row(const unsigned char* top,
                                            const unsigned char* bottom,
                                            unsigned char* out,
                                            std::uint64_t width) {
  const auto middle_exponent = [](float64x2_t samples) {
    const auto bits = vreinterpretq_u64_f64(samples);
    return veorq_u64(bits, vshlq_n_u64(bits, 1));
  };
  std::uint64_t x = 0;
  for (; width - x >= 4; x += 4) {
    float64x2x2_t a[2], b[2];
    auto common = vdupq_n_u64(UINT64_MAX);
    for (unsigned j = 0; j < 2; ++j) {
      a[j] = vld1q_f64_x2(reinterpret_cast<const double*>(top) + 2 * x + 4 * j);
      b[j] =
          vld1q_f64_x2(reinterpret_cast<const double*>(bottom) + 2 * x + 4 * j);
      for (unsigned i = 0; i < 2; ++i)
        common = vandq_u64(common, vandq_u64(middle_exponent(a[j].val[i]),
                                             middle_exponent(b[j].val[i])));
    }
    if (!(vgetq_lane_u64(common, 0) & vgetq_lane_u64(common, 1) &
          (UINT64_C(1) << 62)))
      break;
    for (unsigned j = 0; j < 2; ++j) {
      const auto upper = vpaddq_f64(a[j].val[0], a[j].val[1]);
      const auto lower = vpaddq_f64(b[j].val[0], b[j].val[1]);
      vst1q_f64(reinterpret_cast<double*>(out) + x + 2 * j,
                vmulq_n_f64(vaddq_f64(upper, lower), .25));
    }
  }
  return x;
}

inline std::uint64_t bounded_box_row(const unsigned char* top,
                                     const unsigned char* bottom,
                                     unsigned char* out, std::uint64_t width) {
  std::uint64_t x = 0;
  for (; x + 8 <= width; x += 8) {
    const auto* t = reinterpret_cast<const float*>(top) + 2 * x;
    const auto* b = reinterpret_cast<const float*>(bottom) + 2 * x;
    const auto t0 = vld1q_f32(t), t1 = vld1q_f32(t + 4), t2 = vld1q_f32(t + 8),
               t3 = vld1q_f32(t + 12);
    const auto b0 = vld1q_f32(b), b1 = vld1q_f32(b + 4), b2 = vld1q_f32(b + 8),
               b3 = vld1q_f32(b + 12);
    auto bits = vorrq_u32(
        vorrq_u32(vreinterpretq_u32_f32(t0), vreinterpretq_u32_f32(t1)),
        vorrq_u32(vreinterpretq_u32_f32(t2), vreinterpretq_u32_f32(t3)));
    bits = vorrq_u32(
        bits,
        vorrq_u32(
            vorrq_u32(vreinterpretq_u32_f32(b0), vreinterpretq_u32_f32(b1)),
            vorrq_u32(vreinterpretq_u32_f32(b2), vreinterpretq_u32_f32(b3))));
    if (vmaxvq_u32(vandq_u32(bits, vdupq_n_u32(INT32_MAX))) > 0x40800000u)
      break;
    const auto low = vaddq_f32(vpaddq_f32(t0, t1), vpaddq_f32(b0, b1));
    const auto high = vaddq_f32(vpaddq_f32(t2, t3), vpaddq_f32(b2, b3));
    vst1q_f32(reinterpret_cast<float*>(out) + x, vmulq_n_f32(low, .25f));
    vst1q_f32(reinterpret_cast<float*>(out) + x + 4, vmulq_n_f32(high, .25f));
  }
  return x;
}
#endif

}  // namespace ps::plugin_internal::transform
