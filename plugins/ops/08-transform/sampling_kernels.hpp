// Copyright 2026 Photospider Authors
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "08-transform/kernels.hpp"
#include "08-transform/sampling_runs.hpp"
namespace ps::plugin_internal::transform {
struct SamplingGeometry {
  Frame source;
  Boundary bx, by;
  struct LinearAxis {
    std::array<Tap, 2> taps{};
    unsigned count = 0;
    bool inside = true;
  };
  __attribute__((always_inline)) LinearAxis linear_axis(double q,
                                                        std::int64_t origin,
                                                        std::uint64_t n,
                                                        Boundary b) const {
    LinearAxis result;
    // Linear weights are nonnegative and normalized. At a clamped edge,
    // coincident taps reduce to one value while the original support is
    // outside.
    if (origin == 0 && n <= UINT64_C(0x10000000000000) &&
        b == Boundary::Clamp && (q < .5 || q > static_cast<double>(n) - .5)) {
      finite_geometry(q);
      result.taps[0] = {q < .5 ? 0 : n - 1, 1, false, false};
      result.count = 1;
      result.inside = false;
      return result;
    }
    // Preserve the split phase calculation while avoiding wide-integer
    // boundary reduction for ordinary clamp/constant coordinates.
    if (origin == 0 && (b == Boundary::Clamp || b == Boundary::Constant) &&
        q > -0x1p62 && q < 0x1p62) {
      const double base = std::floor(q);
      const double center = (q - base) - .5;
      const auto offset = static_cast<std::int64_t>(std::floor(center));
      const auto first = static_cast<std::int64_t>(base) + offset;
      const double phase = center - offset;
      const auto extend = [n, b](std::int64_t index, double weight) {
        const bool inside = index >= 0 && static_cast<std::uint64_t>(index) < n;
        const auto mapped = inside      ? static_cast<std::uint64_t>(index)
                            : index < 0 ? 0
                                        : n - 1;
        return Tap{mapped, weight, !inside && b == Boundary::Constant, inside};
      };
      result.taps[result.count++] =
          extend(first, center < 0 ? -center : 1 - center);
      if (phase != 0)
        result.taps[result.count++] =
            extend(first + 1, center < 0 ? 1 + center : center);
      result.inside =
          result.taps[0].inside && (result.count == 1 || result.taps[1].inside);
      return result;
    }
    double base, phase;
    std::int64_t start;
    const bool interior = origin == 0 && q >= .5 &&
                          q <= static_cast<double>(n) - .5 &&
                          q < static_cast<double>(n);
    if (interior) {
      base = q - .5;
      start = static_cast<std::int64_t>(base);
      phase = base - start;
      result.taps[result.count++] = {static_cast<std::uint64_t>(start),
                                     1 - phase, false, true};
      if (phase != 0)
        result.taps[result.count++] = {static_cast<std::uint64_t>(start + 1),
                                       phase, false, true};
    } else {
      finite_geometry(q);
      base = std::floor(q);
      const double center = q - base - .5;
      start = static_cast<std::int64_t>(std::floor(center));
      phase = center - start;
      auto a = absolute_tap(base, static_cast<__int128>(start) - origin, n, b);
      a.weight = center < 0 ? -center : 1 - center;
      result.taps[result.count++] = a;
      if (phase != 0) {
        auto t =
            absolute_tap(base, static_cast<__int128>(start + 1) - origin, n, b);
        t.weight = center < 0 ? 1 + center : center;
        result.taps[result.count++] = t;
      }
      for (unsigned i = 0; i < result.count; ++i)
        result.inside &= result.taps[i].inside;
    }
    unsigned kept = 0;
    result.inside = true;
    for (unsigned i = 0; i < result.count; ++i)
      if (result.taps[i].weight != 0) {
        result.taps[kept++] = result.taps[i];
        result.inside &= result.taps[i].inside;
      }
    result.count = kept;
    return result;
  }
  Tap nearest_axis(double q, std::int64_t origin, std::uint64_t n,
                   Boundary b) const {
    if (origin == 0 && q >= 0 && q < static_cast<double>(n))
      return {static_cast<std::uint64_t>(q), 1, false, true};
    if (origin == 0 && n <= UINT64_C(0x10000000000000) &&
        (b == Boundary::Clamp || b == Boundary::Constant)) {
      finite_geometry(q);
      return {q < 0 ? 0 : n - 1, 1, b == Boundary::Constant, false};
    }
    return absolute_tap(std::floor(q), -static_cast<__int128>(origin), n, b);
  }
};
template <class T>
Plane<const T> sampling_patch(const Plane<const T>& source, std::int64_t,
                              std::int64_t, unsigned, unsigned) {
  return source.column == sizeof(T) ? source : Plane<const T>{};
}
template <class T>
Plane<const T> sampling_patch(const ImageReader<T>& source, std::int64_t y,
                              std::int64_t x, unsigned dx, unsigned dy) {
  if (source.single ||
      (source.regular &&
       (static_cast<std::uint64_t>(x) >> source.shift) ==
           (static_cast<std::uint64_t>(x + dx) >> source.shift) &&
       (static_cast<std::uint64_t>(y) >> source.shift) ==
           (static_cast<std::uint64_t>(y + dy) >> source.shift))) {
    source.locate(y, x);
    if (source.column == sizeof(T))
      return {source.data, source.row, source.column, source.origin_y,
              source.origin_x};
  }
  return {};
}
#if defined(__aarch64__) || defined(__SSE2__)
#if defined(__aarch64__)
using SamplingPair = float64x2_t;
inline SamplingPair pair_set(double a, double b) {
  return vsetq_lane_f64(b, vdupq_n_f64(a), 1);
}
inline SamplingPair pair_add(SamplingPair a, SamplingPair b) {
  return vaddq_f64(a, b);
}
inline SamplingPair pair_subtract(SamplingPair a, SamplingPair b) {
  return vsubq_f64(a, b);
}
inline SamplingPair pair_multiply(SamplingPair a, SamplingPair b) {
  return vmulq_f64(a, b);
}
inline SamplingPair pair_index(SamplingPair p, std::int64_t* indices) {
  const auto i = vcvtq_s64_f64(p);
  vst1q_s64(indices, i);
  return vcvtq_f64_s64(i);
}
inline bool pair_nonzero(SamplingPair x, SamplingPair y) {
  const auto zeros =
      vorrq_u64(vceqq_f64(x, vdupq_n_f64(0)), vceqq_f64(y, vdupq_n_f64(0)));
  return (vgetq_lane_u64(zeros, 0) | vgetq_lane_u64(zeros, 1)) == 0;
}
#else
using SamplingPair = __m128d;
inline SamplingPair pair_set(double a, double b) {
  return _mm_set_pd(b, a);
}
inline SamplingPair pair_add(SamplingPair a, SamplingPair b) {
  return _mm_add_pd(a, b);
}
inline SamplingPair pair_subtract(SamplingPair a, SamplingPair b) {
  return _mm_sub_pd(a, b);
}
inline SamplingPair pair_multiply(SamplingPair a, SamplingPair b) {
  return _mm_mul_pd(a, b);
}
inline SamplingPair pair_index(SamplingPair p, std::int64_t* indices) {
  const auto i = _mm_cvttpd_epi32(p);
  std::int32_t narrow[2];
  _mm_storel_epi64(reinterpret_cast<__m128i*>(narrow), i);
  indices[0] = narrow[0];
  indices[1] = narrow[1];
  return _mm_cvtepi32_pd(i);
}
inline bool pair_nonzero(SamplingPair x, SamplingPair y) {
  return _mm_movemask_pd(_mm_or_pd(_mm_cmpeq_pd(x, _mm_setzero_pd()),
                                   _mm_cmpeq_pd(y, _mm_setzero_pd()))) == 0;
}
#endif
template <class M>
auto coordinate_pair(const unsigned char* data) {
#if defined(__aarch64__)
  if constexpr (sizeof(M) == 8)
    return vld1q_f64(reinterpret_cast<const double*>(data));
  else
    return vcvt_f64_f32(vld1_f32(reinterpret_cast<const float*>(data)));
#else
  if constexpr (sizeof(M) == 8)
    return _mm_loadu_pd(reinterpret_cast<const double*>(data));
  else
    return _mm_cvtps_pd(_mm_castsi128_ps(
        _mm_loadl_epi64(reinterpret_cast<const __m128i*>(data))));
#endif
}
template <class T, class Read, bool Separable = false>
__attribute__((always_inline)) void linear_pair(
    Read& source, Plane<T> destination, std::uint64_t y, std::uint64_t x,
    const std::array<std::int64_t, 2>& ix,
    const std::array<std::int64_t, 2>& iy, const SamplingPair weights[4],
    unsigned selected = 15, SamplingPair fx = {}, SamplingPair fy = {}) {
  if (selected == 1) {
    destination.put(y, x, source.get(iy[0], ix[0]));
    destination.put(y, x + 1, source.get(iy[1], ix[1]));
    return;
  }
  SamplingPair samples[4]{};
  const auto patch =
      iy[0] == iy[1] && ix[1] == ix[0] + 1
          ? sampling_patch(source, iy[0], ix[0], 1 + ((selected & 2) != 0),
                           (selected & 4) != 0)
          : Plane<const T>{};
  if (patch.data) {
    const auto* base = patch.data + (iy[0] - patch.origin_y) * patch.row +
                       (ix[0] - patch.origin_x) * sizeof(T);
    samples[0] = coordinate_pair<T>(base);
    if (selected & 2)
      samples[1] = coordinate_pair<T>(base + sizeof(T));
    if (selected & 4)
      samples[2] = coordinate_pair<T>(base + patch.row);
    if (selected & 8)
      samples[3] = coordinate_pair<T>(base + patch.row + sizeof(T));
  } else {
    const auto a = source_quad(source, iy[0], ix[0], selected);
    const auto b = source_quad(source, iy[1], ix[1], selected);
    for (unsigned j = 0; j < 4; ++j)
      if (selected & (1u << j))
        samples[j] = pair_set(a[j], b[j]);
  }
  SamplingPair sum;
  if constexpr (Separable) {
    const auto sx = pair_subtract(pair_set(1, 1), fx);
    const auto top = selected & 2 ? pair_add(pair_multiply(sx, samples[0]),
                                             pair_multiply(fx, samples[1]))
                                  : samples[0];
    if (selected & 4) {
      const auto bottom = selected & 8 ? pair_add(pair_multiply(sx, samples[2]),
                                                  pair_multiply(fx, samples[3]))
                                       : samples[2];
      sum = pair_add(pair_multiply(pair_subtract(pair_set(1, 1), fy), top),
                     pair_multiply(fy, bottom));
    } else {
      sum = top;
    }
  } else {
    sum = pair_multiply(weights[0], samples[0]);
    for (unsigned j = 1; j < 4; ++j)
      if (selected & (1u << j))
        sum = pair_add(sum, pair_multiply(weights[j], samples[j]));
  }
  if (destination.column == sizeof(T)) {
    auto* out = destination.data + y * destination.row + x * sizeof(T);
#if defined(__aarch64__)
    if constexpr (sizeof(T) == 8)
      vst1q_f64(reinterpret_cast<double*>(out), sum);
    else
      vst1_f32(reinterpret_cast<float*>(out), vcvt_f32_f64(sum));
#else
    if constexpr (sizeof(T) == 8)
      _mm_storeu_pd(reinterpret_cast<double*>(out), sum);
    else
      _mm_storel_epi64(reinterpret_cast<__m128i*>(out),
                       _mm_castps_si128(_mm_cvtpd_ps(sum)));
#endif
  } else {
    double result[2];
#if defined(__aarch64__)
    vst1q_f64(result, sum);
#else
    _mm_storeu_pd(result, sum);
#endif
    destination.put(y, x, static_cast<T>(result[0]));
    destination.put(y, x + 1, static_cast<T>(result[1]));
  }
}
#endif
#if defined(__aarch64__) || defined(__SSE2__)
template <bool Linear, class M, class N>
void bounds_octet(const unsigned char* mx, const unsigned char* my,
                  unsigned char* out, double lo, double hi_x, double hi_y) {
#if defined(__aarch64__)
  uint32x2_t masks[4];
  const auto lower = vdupq_n_f64(lo);
  for (unsigned i = 0; i < 4; ++i) {
    const auto vx = coordinate_pair<M>(mx + 2 * i * sizeof(M));
    const auto vy = coordinate_pair<N>(my + 2 * i * sizeof(N));
    if constexpr (Linear && sizeof(M) == 8 && sizeof(N) == 8) {
      // The closed support interval starts at +0.5. Positive binary64
      // encodings are ordered as unsigned integers. Subtracting the lower
      // endpoint also places negatives, signed zero and NaNs outside it.
      const auto low = vreinterpretq_u64_f64(lower);
      const auto ux = vsubq_u64(vreinterpretq_u64_f64(vdupq_n_f64(hi_x)), low);
      const auto uy = vsubq_u64(vreinterpretq_u64_f64(vdupq_n_f64(hi_y)), low);
      masks[i] = vmovn_u64(
          vandq_u64(vcleq_u64(vsubq_u64(vreinterpretq_u64_f64(vx), low), ux),
                    vcleq_u64(vsubq_u64(vreinterpretq_u64_f64(vy), low), uy)));
    } else {
      const auto bx = Linear ? vcleq_f64(vx, vdupq_n_f64(hi_x))
                             : vcltq_f64(vx, vdupq_n_f64(hi_x));
      const auto by = Linear ? vcleq_f64(vy, vdupq_n_f64(hi_y))
                             : vcltq_f64(vy, vdupq_n_f64(hi_y));
      masks[i] = vmovn_u64(
          vandq_u64(vandq_u64(vcgeq_f64(vx, lower), vcgeq_f64(vy, lower)),
                    vandq_u64(bx, by)));
    }
  }
  const auto a = vmovn_u32(vcombine_u32(masks[0], masks[1]));
  const auto b = vmovn_u32(vcombine_u32(masks[2], masks[3]));
  vst1_u8(out, vand_u8(vmovn_u16(vcombine_u16(a, b)), vdup_n_u8(1)));
#else
  __m128i masks[4];
  const auto lower = _mm_set1_pd(lo);
  for (unsigned i = 0; i < 4; ++i) {
    const auto vx = coordinate_pair<M>(mx + 2 * i * sizeof(M));
    const auto vy = coordinate_pair<N>(my + 2 * i * sizeof(N));
    const auto bx = Linear ? _mm_cmple_pd(vx, _mm_set1_pd(hi_x))
                           : _mm_cmplt_pd(vx, _mm_set1_pd(hi_x));
    const auto by = Linear ? _mm_cmple_pd(vy, _mm_set1_pd(hi_y))
                           : _mm_cmplt_pd(vy, _mm_set1_pd(hi_y));
    const auto ok =
        _mm_and_pd(_mm_and_pd(_mm_cmpge_pd(vx, lower), _mm_cmpge_pd(vy, lower)),
                   _mm_and_pd(bx, by));
    masks[i] = _mm_shuffle_epi32(_mm_castpd_si128(ok), _MM_SHUFFLE(2, 0, 2, 0));
  }
  const auto a = _mm_unpacklo_epi64(masks[0], masks[1]);
  const auto b = _mm_unpacklo_epi64(masks[2], masks[3]);
  const auto halves = _mm_packs_epi32(a, b);
  const auto bytes =
      _mm_and_si128(_mm_packs_epi16(halves, halves), _mm_set1_epi8(1));
  _mm_storel_epi64(reinterpret_cast<__m128i*>(out), bytes);
#endif
}
#endif
#if defined(__x86_64__) && defined(__clang__)
template <bool Linear, class M, class N, class Poll>
__attribute__((target("avx2"))) void contiguous_bounds_avx2(
    Plane<const M> mx, Plane<const N> my, Plane<const std::uint8_t> valid,
    Plane<std::uint8_t> mask, std::uint64_t ox, std::uint64_t oy,
    std::uint64_t h, std::uint64_t w, double lo, double hi_x, double hi_y,
    Poll poll) {
  static constexpr auto bytes = [] {
    std::array<std::uint64_t, 256> table{};
    for (unsigned i = 0; i < 256; ++i)
      for (unsigned j = 0; j < 8; ++j)
        table[i] |= static_cast<std::uint64_t>((i >> j) & 1) << (8 * j);
    return table;
  }();
  const auto lower = _mm256_set1_pd(lo), upper_x = _mm256_set1_pd(hi_x),
             upper_y = _mm256_set1_pd(hi_y);
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(2 * w);
    const auto gy = static_cast<std::int64_t>(oy + y);
    const auto gx = static_cast<std::int64_t>(ox);
    const auto* px =
        mx.data + (gy - mx.origin_y) * mx.row + (gx - mx.origin_x) * sizeof(M);
    const auto* py =
        my.data + (gy - my.origin_y) * my.row + (gx - my.origin_x) * sizeof(N);
    const auto* pv =
        valid.data + (gy - valid.origin_y) * valid.row + gx - valid.origin_x;
    auto* out = mask.data + static_cast<std::ptrdiff_t>(y) * mask.row;
    for (std::uint64_t x = 0; x < w;) {
      if (x && (x & 1023) < 8)
        poll(0);
      if (x + 8 <= w) {
        std::uint64_t available;
        std::memcpy(&available, pv + x, 8);
        if (available == 0) {
          std::memset(out + x, 0, 8);
          x += 8;
          continue;
        }
        if (available == UINT64_C(0x0101010101010101)) {
          unsigned bits = 0;
          for (unsigned j = 0; j < 2; ++j) {
            __m256d vx, vy;
            if constexpr (sizeof(M) == 8)
              vx = _mm256_loadu_pd(reinterpret_cast<const double*>(
                  px + (x + 4 * j) * sizeof(M)));
            else
              vx = _mm256_cvtps_pd(_mm_loadu_ps(reinterpret_cast<const float*>(
                  px + (x + 4 * j) * sizeof(M))));
            if constexpr (sizeof(N) == 8)
              vy = _mm256_loadu_pd(reinterpret_cast<const double*>(
                  py + (x + 4 * j) * sizeof(N)));
            else
              vy = _mm256_cvtps_pd(_mm_loadu_ps(reinterpret_cast<const float*>(
                  py + (x + 4 * j) * sizeof(N))));
            if constexpr (Linear && sizeof(M) == 8 && sizeof(N) == 8) {
              // AVX2 has a signed 64-bit comparison. Bias the unsigned
              // intervals by the sign bit, then reject either excess.
              const auto sign = _mm256_set1_epi64x(INT64_MIN),
                         low = _mm256_castpd_si256(lower);
              const auto bias = _mm256_xor_si256(sign, low);
              const auto maxx = _mm256_xor_si256(
                  sign, _mm256_sub_epi64(_mm256_castpd_si256(upper_x), low));
              const auto maxy = _mm256_xor_si256(
                  sign, _mm256_sub_epi64(_mm256_castpd_si256(upper_y), low));
              const auto bx = _mm256_cmpgt_epi64(
                  _mm256_sub_epi64(_mm256_castpd_si256(vx), bias), maxx);
              const auto by = _mm256_cmpgt_epi64(
                  _mm256_sub_epi64(_mm256_castpd_si256(vy), bias), maxy);
              bits |= (15u ^ static_cast<unsigned>(_mm256_movemask_pd(
                                 _mm256_castsi256_pd(_mm256_or_si256(bx, by)))))
                      << (4 * j);
            } else {
              const auto bx =
                  _mm256_cmp_pd(vx, upper_x, Linear ? _CMP_LE_OQ : _CMP_LT_OQ);
              const auto by =
                  _mm256_cmp_pd(vy, upper_y, Linear ? _CMP_LE_OQ : _CMP_LT_OQ);
              const auto ok = _mm256_and_pd(
                  _mm256_and_pd(_mm256_cmp_pd(vx, lower, _CMP_GE_OQ),
                                _mm256_cmp_pd(vy, lower, _CMP_GE_OQ)),
                  _mm256_and_pd(bx, by));
              bits |= static_cast<unsigned>(_mm256_movemask_pd(ok)) << (4 * j);
            }
          }
          std::memcpy(out + x, &bytes[bits], 8);
          x += 8;
          continue;
        }
      }
      if (pv[x] == 0) {
        out[x] = 0;
      } else {
        M qx;
        N qy;
        std::memcpy(&qx, px + x * sizeof(M), sizeof(M));
        std::memcpy(&qy, py + x * sizeof(N), sizeof(N));
        out[x] = qx >= lo && qy >= lo && (Linear ? qx <= hi_x : qx < hi_x) &&
                 (Linear ? qy <= hi_y : qy < hi_y);
      }
      ++x;
    }
  }
}
#endif
template <bool Linear, class Map, class MapY, class Valid, class Poll>
bool contiguous_bounds(Map, MapY, Valid, Plane<std::uint8_t>, std::uint64_t,
                       std::uint64_t, std::uint64_t, std::uint64_t, double,
                       double, double, Poll) {
  return false;
}
template <bool Linear, class M, class N, class Poll>
bool contiguous_bounds(Plane<const M> mx, Plane<const N> my,
                       Plane<const std::uint8_t> valid,
                       Plane<std::uint8_t> mask, std::uint64_t ox,
                       std::uint64_t oy, std::uint64_t h, std::uint64_t w,
                       double lo, double hi_x, double hi_y, Poll poll) {
  if (mx.column != sizeof(M) || my.column != sizeof(N) || valid.column != 1 ||
      mask.column != 1)
    return false;
#if defined(__x86_64__) && defined(__clang__)
  if (w >= 8 && __builtin_cpu_supports("avx2")) {
    contiguous_bounds_avx2<Linear>(mx, my, valid, mask, ox, oy, h, w, lo, hi_x,
                                   hi_y, poll);
    return true;
  }
#endif
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(2 * w);
    const auto gy = static_cast<std::int64_t>(oy + y);
    const auto gx = static_cast<std::int64_t>(ox);
    const auto* px =
        mx.data + (gy - mx.origin_y) * mx.row + (gx - mx.origin_x) * sizeof(M);
    const auto* py =
        my.data + (gy - my.origin_y) * my.row + (gx - my.origin_x) * sizeof(N);
    const auto* pv =
        valid.data + (gy - valid.origin_y) * valid.row + gx - valid.origin_x;
    auto* out = mask.data + static_cast<std::ptrdiff_t>(y) * mask.row;
    for (std::uint64_t x = 0; x < w;) {
      if (x && (x & 1023) < 8)
        poll(0);
#if defined(__aarch64__) || defined(__SSE2__)
      if (x + 8 <= w) {
        std::uint64_t bits;
        std::memcpy(&bits, pv + x, sizeof(bits));
        if (bits == 0) {
          std::memset(out + x, 0, 8);
          x += 8;
          continue;
        }
        if (bits == UINT64_C(0x0101010101010101)) {
          bounds_octet<Linear, M, N>(px + x * sizeof(M), py + x * sizeof(N),
                                     out + x, lo, hi_x, hi_y);
          x += 8;
          continue;
        }
      }
#endif
      if (pv[x] == 0) {
        out[x] = 0;
      } else {
        M qx;
        N qy;
        std::memcpy(&qx, px + x * sizeof(M), sizeof(M));
        std::memcpy(&qy, py + x * sizeof(N), sizeof(N));
        out[x] = qx >= lo && qy >= lo && (Linear ? qx <= hi_x : qx < hi_x) &&
                 (Linear ? qy <= hi_y : qy < hi_y);
      }
      ++x;
    }
  }
  return true;
}

#if defined(__aarch64__) || defined(__SSE2__)
template <class Row>
SamplingPair map_pair(const Row& row, std::int64_t x) {
  return pair_set(row.get(x), row.get(x + 1));
}
template <class T>
SamplingPair map_pair(PlaneRow<T> row, std::int64_t x) {
  if (row.column == sizeof(T))
    return coordinate_pair<T>(row.data + (x - row.origin) * row.column);
  return pair_set(row.get(x), row.get(x + 1));
}

#endif
template <class Row>
bool valid_octet(const Row&, std::int64_t) {
  return false;
}
inline bool valid_octet(PlaneRow<std::uint8_t> row, std::int64_t x) {
  if (row.column != 1)
    return false;
  std::uint64_t flags;
  std::memcpy(&flags, row.data + (x - row.origin), sizeof(flags));
  return flags == UINT64_C(0x0101010101010101);
}
template <class T, unsigned FixedChannels, class Read, class Map, class MapY,
          class Valid, class Poll>  // NOLINT(whitespace/indent_namespace)
void sample_nearest_clamp(Read* sources, Plane<T>* destinations, const T* fills,
                          unsigned channels, Map mx, MapY my, Valid valid,
                          std::uint64_t nx, std::uint64_t ny, std::uint64_t ox,
                          std::uint64_t oy, std::uint64_t h, std::uint64_t w,
                          Poll poll) {
  if constexpr (FixedChannels)
    channels = FixedChannels;
  const double last_x = static_cast<double>(nx - 1);
  const double last_y = static_cast<double>(ny - 1);
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(3 * w * std::max<std::uint64_t>(1, channels));
    const auto rx = source_row(mx, oy + y);
    const auto ry = source_row(my, oy + y);
    const auto rv = source_row(valid, oy + y);
    for (std::uint64_t x = 0; x < w; x += 8) {
      if (x && (x & 1023) == 0)
        poll(0);
      const auto count = std::min<std::uint64_t>(8, w - x);
      std::array<std::int64_t, 8> ix, iy;
      std::array<std::uint8_t, 8> available;
      bool all = count == 8;
      if (all && valid_octet(rv, ox + x)) {
        available.fill(1);
      } else {
        for (unsigned j = 0; j < count; ++j) {
          available[j] = rv.get(ox + x + j) != 0;
          all &= available[j] != 0;
        }
      }
      bool vectorized = false;
#if defined(__aarch64__) || defined(__SSE2__)
      if (all) {
        for (unsigned j = 0; j < 8; j += 2) {
          auto qx = map_pair(rx, ox + x + j);
          auto qy = map_pair(ry, ox + x + j);
#if defined(__aarch64__)
          qx = vminq_f64(vmaxq_f64(qx, vdupq_n_f64(0)), vdupq_n_f64(last_x));
          qy = vminq_f64(vmaxq_f64(qy, vdupq_n_f64(0)), vdupq_n_f64(last_y));
#else
          qx =
              _mm_min_pd(_mm_max_pd(qx, _mm_setzero_pd()), _mm_set1_pd(last_x));
          qy =
              _mm_min_pd(_mm_max_pd(qy, _mm_setzero_pd()), _mm_set1_pd(last_y));
#endif
          pair_index(qx, ix.data() + j);
          pair_index(qy, iy.data() + j);
        }
        vectorized = true;
      }
#endif
      if (!vectorized) {
        for (unsigned j = 0; j < count; ++j) {
          if (!available[j])
            continue;
          const double qx = rx.get(ox + x + j), qy = ry.get(ox + x + j);
          ix[j] = static_cast<std::int64_t>(std::clamp(qx, 0., last_x));
          iy[j] = static_cast<std::int64_t>(std::clamp(qy, 0., last_y));
        }
      }
      std::array<bool, 2> adjacent{}, repeated{};
      for (unsigned group = 0; group < 2; ++group) {
        const unsigned j = group * 4;
        if (count < j + 4 || !available[j] || !available[j + 1] ||
            !available[j + 2] || !available[j + 3])
          continue;
        const bool same_row =
            iy[j] == iy[j + 1] && iy[j] == iy[j + 2] && iy[j] == iy[j + 3];
        adjacent[group] = same_row && ix[j + 1] == ix[j] + 1 &&
                          ix[j + 2] == ix[j] + 2 && ix[j + 3] == ix[j] + 3;
        repeated[group] = same_row && ix[j + 1] == ix[j] &&
                          ix[j + 2] == ix[j] && ix[j + 3] == ix[j];
      }
      for (unsigned c = 0; c < channels; ++c) {
        const auto dst = destinations[c];
        auto* out = dst.data + y * dst.row + x * dst.column;
        for (unsigned j = 0; j < count;) {
          if ((j & 3) == 0 && adjacent[j / 4]) {
            const auto patch = sampling_patch(sources[c], iy[j], ix[j], 3, 0);
            if (patch.data) {
              const auto* first = patch.data +
                                  (iy[j] - patch.origin_y) * patch.row +
                                  (ix[j] - patch.origin_x) * sizeof(T);
              if (dst.column == sizeof(T)) {
                std::memcpy(out + j * sizeof(T), first, 4 * sizeof(T));
              } else {
                for (unsigned k = 0; k < 4; ++k)
                  std::memcpy(out + (j + k) * dst.column, first + k * sizeof(T),
                              sizeof(T));
              }
              j += 4;
              continue;
            }
          }
          if ((j & 3) == 0 && repeated[j / 4]) {
            const auto value = sources[c].get(iy[j], ix[j]);
            for (unsigned k = 0; k < 4; ++k)
              std::memcpy(out + (j + k) * dst.column, &value, sizeof(T));
            j += 4;
            continue;
          }
          const auto value =
              available[j] ? sources[c].get(iy[j], ix[j]) : fills[c];
          std::memcpy(out + j * dst.column, &value, sizeof(T));
          ++j;
        }
      }
    }
  }
}
template <class T, unsigned FixedChannels, class Read, class Map, class MapY,
          class Valid, class Poll>  // NOLINT(whitespace/indent_namespace)
void sample_linear_clamp(Read* sources, Plane<T>* destinations, const T* fills,
                         unsigned channels, Map mx, MapY my, Valid valid,
                         std::uint64_t nx, std::uint64_t ny, std::uint64_t ox,
                         std::uint64_t oy, std::uint64_t h, std::uint64_t w,
                         Poll poll) {
  if constexpr (FixedChannels)
    channels = FixedChannels;
  const double hi_x = static_cast<double>(nx) - .5;
  const double hi_y = static_cast<double>(ny) - .5;
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(9 * w * std::max<std::uint64_t>(1, channels));
    const auto rx = source_row(mx, oy + y);
    const auto ry = source_row(my, oy + y);
    const auto rv = source_row(valid, oy + y);
    for (std::uint64_t x = 0; x < w; ++x) {
      if (x && (x & 1023) <= 1)
        poll(0);
      const auto gx = ox + x;
      if (!rv.get(gx)) {
        for (unsigned c = 0; c < channels; ++c)
          destinations[c].put(y, x, fills[c]);
        continue;
      }
#if defined(__aarch64__) || defined(__SSE2__)
      if (x + 2 <= w && rv.get(gx + 1)) {
        auto vx = map_pair(rx, gx);
        auto vy = map_pair(ry, gx);
        const auto half = pair_set(.5, .5), one = pair_set(1, 1);
#if defined(__aarch64__)
        vx = vminq_f64(vmaxq_f64(vx, half), vdupq_n_f64(hi_x));
        vy = vminq_f64(vmaxq_f64(vy, half), vdupq_n_f64(hi_y));
#else
        vx = _mm_min_pd(_mm_max_pd(vx, half), _mm_set1_pd(hi_x));
        vy = _mm_min_pd(_mm_max_pd(vy, half), _mm_set1_pd(hi_y));
#endif
        const auto px = pair_subtract(vx, half);
        const auto py = pair_subtract(vy, half);
        std::array<std::int64_t, 2> ix, iy;
        const auto fx = pair_subtract(px, pair_index(px, ix.data()));
        const auto fy = pair_subtract(py, pair_index(py, iy.data()));
        unsigned selected = 15;
        if (!pair_nonzero(fx, fy)) {
          double ax[2], ay[2];
#if defined(__aarch64__)
          vst1q_f64(ax, fx);
          vst1q_f64(ay, fy);
#else
          _mm_storeu_pd(ax, fx);
          _mm_storeu_pd(ay, fy);
#endif
          const unsigned a = 1 | (ax[0] != 0 ? 2 : 0) | (ay[0] != 0 ? 4 : 0) |
                             (ax[0] != 0 && ay[0] != 0 ? 8 : 0);
          const unsigned b = 1 | (ax[1] != 0 ? 2 : 0) | (ay[1] != 0 ? 4 : 0) |
                             (ax[1] != 0 && ay[1] != 0 ? 8 : 0);
          selected = a == b ? a : 0;
        }
        if (selected != 0) {
          if constexpr (FixedChannels == 1) {
            linear_pair<T, Read, true>(sources[0], destinations[0], y, x, ix,
                                       iy, nullptr, selected, fx, fy);
          } else {
            const auto sx = pair_subtract(one, fx);
            const auto sy = pair_subtract(one, fy);
            const SamplingPair weights[4] = {
                pair_multiply(sx, sy), pair_multiply(fx, sy),
                pair_multiply(sx, fy), pair_multiply(fx, fy)};
            for (unsigned c = 0; c < channels; ++c)
              linear_pair(sources[c], destinations[c], y, x, ix, iy, weights,
                          selected);
          }
          ++x;
          continue;
        }
      }
#endif
      const double qx = rx.get(gx), qy = ry.get(gx);
      const double px = std::clamp(qx, .5, hi_x) - .5;
      const double py = std::clamp(qy, .5, hi_y) - .5;
      const auto ix = static_cast<std::int64_t>(px);
      const auto iy = static_cast<std::int64_t>(py);
      const double fx = px - ix, fy = py - iy;
      const double weights[4] = {(1 - fx) * (1 - fy), fx * (1 - fy),
                                 (1 - fx) * fy, fx * fy};
      const unsigned selected = 1 | (fx != 0 ? 2 : 0) | (fy != 0 ? 4 : 0) |
                                (fx != 0 && fy != 0 ? 8 : 0);
      for (unsigned c = 0; c < channels; ++c) {
        if (selected == 1) {
          destinations[c].put(y, x, sources[c].get(iy, ix));
        } else {
          const auto samples = source_quad(sources[c], iy, ix, selected);
          double sum = 0;
          for (unsigned j = 0; j < 4; ++j)
            if (selected & (1u << j))
              sum += weights[j] * static_cast<double>(samples[j]);
          destinations[c].put(y, x, static_cast<T>(sum));
        }
      }
    }
  }
}
#if defined(__x86_64__) && defined(__clang__)
template <class T, unsigned Channels, class Read, class Map, class MapY,
          class Valid, class Poll>  // NOLINT(whitespace/indent_namespace)
__attribute__((target("avx2"))) void sample_linear_clamp_avx2(
    Read* sources, Plane<T>* destinations, const T* fills, Map mx, MapY my,
    Valid valid, std::uint64_t nx, std::uint64_t ny, std::uint64_t ox,
    std::uint64_t oy, std::uint64_t h, std::uint64_t w, Poll poll) {
  const auto half = _mm256_set1_pd(.5), one = _mm256_set1_pd(1);
  const auto hi_x = _mm256_set1_pd(static_cast<double>(nx) - .5);
  const auto hi_y = _mm256_set1_pd(static_cast<double>(ny) - .5);
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(9 * w * Channels);
    const auto rx = source_row(mx, oy + y);
    const auto ry = source_row(my, oy + y);
    const auto rv = source_row(valid, oy + y);
    for (std::uint64_t x = 0; x < w; x += 4) {
      if (x && (x & 1023) == 0)
        poll(0);
      const auto count = std::min<std::uint64_t>(4, w - x);
      unsigned available = 0;
      for (unsigned j = 0; j < count; ++j)
        available |= rv.get(ox + x + j) != 0 ? 1u << j : 0;
      if (available == 0) {
        for (unsigned c = 0; c < Channels; ++c) {
          const auto dst = destinations[c];
          auto* out = dst.data + y * dst.row + x * dst.column;
          for (unsigned j = 0; j < count; ++j)
            std::memcpy(out + j * dst.column, fills + c, sizeof(T));
        }
        continue;
      }
      if (count != 4 || available != 15) {
        std::array<Plane<T>, Channels> tail;
        for (unsigned c = 0; c < Channels; ++c) {
          tail[c] = destinations[c];
          tail[c].data += y * tail[c].row + x * tail[c].column;
        }
        // This bounded remainder is already charged by the outer row.
        sample_linear_clamp<T, Channels>(sources, tail.data(), fills, Channels,
                                         mx, my, valid, nx, ny, ox + x, oy + y,
                                         1, count, [](std::uint64_t) {});
        continue;
      }
      const auto qx = _mm256_set_pd(rx.get(ox + x + 3), rx.get(ox + x + 2),
                                    rx.get(ox + x + 1), rx.get(ox + x));
      const auto qy = _mm256_set_pd(ry.get(ox + x + 3), ry.get(ox + x + 2),
                                    ry.get(ox + x + 1), ry.get(ox + x));
      const auto px =
          _mm256_sub_pd(_mm256_min_pd(_mm256_max_pd(qx, half), hi_x), half);
      const auto py =
          _mm256_sub_pd(_mm256_min_pd(_mm256_max_pd(qy, half), hi_y), half);
      const auto xi = _mm256_cvttpd_epi32(px), yi = _mm256_cvttpd_epi32(py);
      std::int32_t ix[4], iy[4];
      _mm_storeu_si128(reinterpret_cast<__m128i*>(ix), xi);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(iy), yi);
      const auto fx = _mm256_sub_pd(px, _mm256_cvtepi32_pd(xi));
      const auto fy = _mm256_sub_pd(py, _mm256_cvtepi32_pd(yi));
      const auto sx = _mm256_sub_pd(one, fx), sy = _mm256_sub_pd(one, fy);
      const unsigned zx = _mm256_movemask_pd(
          _mm256_cmp_pd(fx, _mm256_setzero_pd(), _CMP_EQ_OQ));
      const unsigned zy = _mm256_movemask_pd(
          _mm256_cmp_pd(fy, _mm256_setzero_pd(), _CMP_EQ_OQ));
      unsigned selected[4];
      for (unsigned j = 0; j < 4; ++j) {
        const bool a = (zx & (1u << j)) == 0, b = (zy & (1u << j)) == 0;
        selected[j] = 1 | (a ? 2 : 0) | (b ? 4 : 0) | (a && b ? 8 : 0);
      }
      const __m256d weights[4] = {_mm256_mul_pd(sx, sy), _mm256_mul_pd(fx, sy),
                                  _mm256_mul_pd(sx, fy), _mm256_mul_pd(fx, fy)};
      const bool uniform = selected[0] == selected[1] &&
                           selected[0] == selected[2] &&
                           selected[0] == selected[3];
      const bool adjacent = uniform && iy[0] == iy[1] && iy[0] == iy[2] &&
                            iy[0] == iy[3] && ix[1] == ix[0] + 1 &&
                            ix[2] == ix[0] + 2 && ix[3] == ix[0] + 3;
      for (unsigned c = 0; c < Channels; ++c) {
        const auto dst = destinations[c];
        auto* out = dst.data + y * dst.row + x * dst.column;
        const auto patch = adjacent
                               ? sampling_patch(sources[c], iy[0], ix[0],
                                                3 + ((selected[0] & 2) != 0),
                                                (selected[0] & 4) != 0)
                               : Plane<const T>{};
        const unsigned char* top = nullptr;
        if (patch.data)
          top = patch.data + (iy[0] - patch.origin_y) * patch.row +
                (ix[0] - patch.origin_x) * sizeof(T);
        if (uniform && selected[0] == 1) {
          if (top && dst.column == sizeof(T)) {
            std::memcpy(out, top, 4 * sizeof(T));
          } else {
            for (unsigned j = 0; j < 4; ++j) {
              const auto value = sources[c].get(iy[j], ix[j]);
              std::memcpy(out + j * dst.column, &value, sizeof(T));
            }
          }
          continue;
        }
        T units[4];
        __m256d values[4];
        if (top) {
          const auto selected_mask = selected[0];
          values[1] = values[2] = values[3] = _mm256_setzero_pd();
          if constexpr (sizeof(T) == 8) {
            values[0] = _mm256_loadu_pd(reinterpret_cast<const double*>(top));
            if (selected_mask & 2)
              values[1] = _mm256_loadu_pd(
                  reinterpret_cast<const double*>(top + sizeof(T)));
            if (selected_mask & 4)
              values[2] = _mm256_loadu_pd(
                  reinterpret_cast<const double*>(top + patch.row));
            if (selected_mask & 8)
              values[3] = _mm256_loadu_pd(
                  reinterpret_cast<const double*>(top + patch.row + sizeof(T)));
          } else {
            values[0] = _mm256_cvtps_pd(
                _mm_loadu_ps(reinterpret_cast<const float*>(top)));
            if (selected_mask & 2)
              values[1] = _mm256_cvtps_pd(_mm_loadu_ps(
                  reinterpret_cast<const float*>(top + sizeof(T))));
            if (selected_mask & 4)
              values[2] = _mm256_cvtps_pd(_mm_loadu_ps(
                  reinterpret_cast<const float*>(top + patch.row)));
            if (selected_mask & 8)
              values[3] = _mm256_cvtps_pd(_mm_loadu_ps(
                  reinterpret_cast<const float*>(top + patch.row + sizeof(T))));
          }
        } else {
          T samples[4][4];
          for (unsigned j = 0; j < 4; ++j) {
            if (selected[j] == 1) {
              units[j] = sources[c].get(iy[j], ix[j]);
              for (unsigned k = 0; k < 4; ++k)
                samples[k][j] = 0;
            } else {
              const auto gathered =
                  source_quad(sources[c], iy[j], ix[j], selected[j]);
              for (unsigned k = 0; k < 4; ++k)
                samples[k][j] = gathered[k];
            }
          }
          for (unsigned k = 0; k < 4; ++k) {
            if constexpr (sizeof(T) == 8)
              values[k] = _mm256_loadu_pd(samples[k]);
            else
              values[k] = _mm256_cvtps_pd(_mm_loadu_ps(samples[k]));
          }
        }
        __m256d sum;
        if constexpr (Channels == 1) {
          const auto top = _mm256_add_pd(_mm256_mul_pd(sx, values[0]),
                                         _mm256_mul_pd(fx, values[1]));
          const auto bottom = _mm256_add_pd(_mm256_mul_pd(sx, values[2]),
                                            _mm256_mul_pd(fx, values[3]));
          sum =
              _mm256_add_pd(_mm256_mul_pd(sy, top), _mm256_mul_pd(fy, bottom));
        } else {
          sum = _mm256_mul_pd(weights[0], values[0]);
          for (unsigned k = 1; k < 4; ++k)
            sum = _mm256_add_pd(sum, _mm256_mul_pd(weights[k], values[k]));
        }
        if (dst.column == sizeof(T)) {
          if constexpr (sizeof(T) == 8)
            _mm256_storeu_pd(reinterpret_cast<double*>(out), sum);
          else
            _mm_storeu_ps(reinterpret_cast<float*>(out), _mm256_cvtpd_ps(sum));
        } else {
          double result[4];
          _mm256_storeu_pd(result, sum);
          for (unsigned j = 0; j < 4; ++j) {
            const T value = static_cast<T>(result[j]);
            std::memcpy(out + j * dst.column, &value, sizeof(T));
          }
        }
        for (unsigned j = 0; j < 4; ++j)
          if (selected[j] == 1)
            std::memcpy(out + j * dst.column, units + j, sizeof(T));
      }
    }
  }
}
#endif
template <class T, bool Linear, unsigned FixedChannels = 0, class Read,
          class Map, class MapY,  // NOLINT(whitespace/indent_namespace)
          class Valid,            // NOLINT(whitespace/indent_namespace)
          typename Poll>          // NOLINT(whitespace/indent_namespace)
void sample_raw(const SamplingGeometry geometry, Read* source_readers,
                Plane<T>* destinations, const T* borders, const T* fills,
                unsigned channels, Map mx, MapY my, Valid valid,
                Plane<std::uint8_t> mask, unsigned member, std::uint64_t ox,
                std::uint64_t oy, std::uint64_t h, std::uint64_t w, Poll poll) {
  if constexpr (FixedChannels == 0) {
    if (member == 0 && channels == 1) {
      sample_raw<T, Linear, 1>(geometry, source_readers, destinations, borders,
                               fills, 1, mx, my, valid, mask, 0, ox, oy, h, w,
                               poll);
      return;
    }
    if (member == 0 && channels == 3) {
      sample_raw<T, Linear, 3>(geometry, source_readers, destinations, borders,
                               fills, 3, mx, my, valid, mask, 0, ox, oy, h, w,
                               poll);
      return;
    }
  } else {
    channels = FixedChannels;
    member = 0;
  }
#if defined(__clang__) && (defined(__aarch64__) || defined(__x86_64__))
  if constexpr (FixedChannels != 0) {
    if (geometry.source.x == 0 && geometry.source.y == 0 &&
        geometry.source.width <= INT32_MAX &&
        geometry.source.height <= INT32_MAX && geometry.bx == Boundary::Clamp &&
        geometry.by == Boundary::Clamp
#if defined(__x86_64__)
        && __builtin_cpu_supports("avx2")
#endif
        &&
        sample_gathered<Linear, T, FixedChannels>(
            source_readers, destinations, fills, mx, my, valid,
            geometry.source.width, geometry.source.height, ox, oy, h, w, poll))
      return;
  }
#endif
  if constexpr (!Linear) {
    if (member == 0 && geometry.source.x == 0 && geometry.source.y == 0 &&
        geometry.source.width <= INT32_MAX &&
        geometry.source.height <= INT32_MAX && geometry.bx == Boundary::Clamp &&
        geometry.by == Boundary::Clamp) {
      sample_nearest_clamp<T, FixedChannels>(
          source_readers, destinations, fills, channels, mx, my, valid,
          geometry.source.width, geometry.source.height, ox, oy, h, w, poll);
      return;
    }
  }
  if constexpr (Linear) {
    if (member == 0 && geometry.source.x == 0 && geometry.source.y == 0 &&
        geometry.source.width <= INT32_MAX &&
        geometry.source.height <= INT32_MAX && geometry.bx == Boundary::Clamp &&
        geometry.by == Boundary::Clamp) {
#if defined(__x86_64__) && defined(__clang__)
      if constexpr (FixedChannels != 0) {
        if (__builtin_cpu_supports("avx2")) {
          sample_linear_clamp_avx2<T, FixedChannels>(
              source_readers, destinations, fills, mx, my, valid,
              geometry.source.width, geometry.source.height, ox, oy, h, w,
              poll);
          return;
        }
      }
#endif
      sample_linear_clamp<T, FixedChannels>(
          source_readers, destinations, fills, channels, mx, my, valid,
          geometry.source.width, geometry.source.height, ox, oy, h, w, poll);
      return;
    }
  }
  // Valid masks are 0/1 by the input contract; this is a bit-preserving copy.
  if (member == 1) {
    copy_transform(valid, mask, h, w, ox, oy, 1, 0, 0, 1, 0, 0, poll);
    return;
  }
  if (member == 2 && geometry.source.x == 0 && geometry.source.y == 0 &&
      geometry.source.width <= UINT64_C(0x10000000000000) &&
      geometry.source.height <= UINT64_C(0x10000000000000)) {
    const double lo = Linear ? .5 : 0,
                 hi_x = static_cast<double>(geometry.source.width) -
                        (Linear ? .5 : 0),
                 hi_y = static_cast<double>(geometry.source.height) -
                        (Linear ? .5 : 0);
    if (contiguous_bounds<Linear>(mx, my, valid, mask, ox, oy, h, w, lo, hi_x,
                                  hi_y, poll))
      return;
    for (std::uint64_t y = 0; y < h; ++y) {
      poll(2 * w);
      const auto gy = oy + y;
      for (std::uint64_t x = 0; x < w;) {
        const auto gx = ox + x;
        if (x && (x & 1023) <= 1)
          poll(0);
#if defined(__aarch64__) || defined(__SSE2__)
        if (x + 2 <= w && valid.get(gy, gx) != 0 &&
            valid.get(gy, gx + 1) != 0) {
          const double qx[2] = {static_cast<double>(mx.get(gy, gx)),
                                static_cast<double>(mx.get(gy, gx + 1))};
          const double qy[2] = {static_cast<double>(my.get(gy, gx)),
                                static_cast<double>(my.get(gy, gx + 1))};
#if defined(__aarch64__)
          const auto vx = vld1q_f64(qx), vy = vld1q_f64(qy),
                     lower = vdupq_n_f64(lo);
          const auto bx = Linear ? vcleq_f64(vx, vdupq_n_f64(hi_x))
                                 : vcltq_f64(vx, vdupq_n_f64(hi_x));
          const auto by = Linear ? vcleq_f64(vy, vdupq_n_f64(hi_y))
                                 : vcltq_f64(vy, vdupq_n_f64(hi_y));
          const auto ok =
              vandq_u64(vandq_u64(vcgeq_f64(vx, lower), vcgeq_f64(vy, lower)),
                        vandq_u64(bx, by));
          mask.put(y, x, vgetq_lane_u64(ok, 0) != 0);
          mask.put(y, x + 1, vgetq_lane_u64(ok, 1) != 0);
#else
          const auto vx = _mm_loadu_pd(qx), vy = _mm_loadu_pd(qy),
                     lower = _mm_set1_pd(lo);
          const auto bx = Linear ? _mm_cmple_pd(vx, _mm_set1_pd(hi_x))
                                 : _mm_cmplt_pd(vx, _mm_set1_pd(hi_x));
          const auto by = Linear ? _mm_cmple_pd(vy, _mm_set1_pd(hi_y))
                                 : _mm_cmplt_pd(vy, _mm_set1_pd(hi_y));
          const auto ok = _mm_and_pd(
              _mm_and_pd(_mm_cmpge_pd(vx, lower), _mm_cmpge_pd(vy, lower)),
              _mm_and_pd(bx, by));
          const auto bits = _mm_movemask_pd(ok);
          mask.put(y, x, bits & 1);
          mask.put(y, x + 1, (bits >> 1) & 1);
#endif
          x += 2;
          continue;
        }
#endif
        if (valid.get(gy, gx) == 0) {
          mask.put(y, x, 0);
        } else {
          const double qx = mx.get(gy, gx), qy = my.get(gy, gx);
          mask.put(y, x,
                   qx >= lo && qy >= lo && (Linear ? qx <= hi_x : qx < hi_x) &&
                       (Linear ? qy <= hi_y : qy < hi_y));
        }
        ++x;
      }
    }
    return;
  }
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w * (Linear ? 9 : 3) * std::max<std::uint64_t>(1, channels));
    const auto gy = oy + y;
    for (std::uint64_t x = 0; x < w; ++x) {
      if (x && (x & 1023) <= 1)
        poll(0);
      const auto gx = ox + x;
      const bool available = valid.get(gy, gx) != 0;
      if (member == 1) {
        mask.put(y, x, available);
        continue;
      }
      if (!available) {
        if (member == 2) {
          mask.put(y, x, 0);
        } else {
          for (unsigned c = 0; c < channels; ++c)
            destinations[c].put(y, x, fills[c]);
        }
        continue;
      }
      const double qx = mx.get(gy, gx), qy = my.get(gy, gx);
#if defined(__aarch64__) || defined(__SSE2__)
      if constexpr (Linear) {
        if (member == 0 && x + 2 <= w && geometry.source.x == 0 &&
            geometry.source.y == 0 && geometry.source.width <= INT32_MAX &&
            geometry.source.height <= INT32_MAX && valid.get(gy, gx + 1) != 0) {
          const double next_x = mx.get(gy, gx + 1), next_y = my.get(gy, gx + 1);
          const double hi_x = static_cast<double>(geometry.source.width) - .5;
          const double hi_y = static_cast<double>(geometry.source.height) - .5;
          if (qx >= .5 && next_x >= .5 && qy >= .5 && next_y >= .5 &&
              qx < hi_x && next_x < hi_x && qy < hi_y && next_y < hi_y) {
            const auto half = pair_set(.5, .5), one = pair_set(1, 1);
            const auto px = pair_subtract(pair_set(qx, next_x), half);
            const auto py = pair_subtract(pair_set(qy, next_y), half);
            std::array<std::int64_t, 2> ix, iy;
            const auto fx = pair_subtract(px, pair_index(px, ix.data()));
            const auto fy = pair_subtract(py, pair_index(py, iy.data()));
            if (pair_nonzero(fx, fy)) {
              const auto rx = pair_subtract(one, fx);
              const auto ry = pair_subtract(one, fy);
              const SamplingPair weights[4] = {
                  pair_multiply(rx, ry), pair_multiply(fx, ry),
                  pair_multiply(rx, fy), pair_multiply(fx, fy)};
              for (unsigned c = 0; c < channels; ++c)
                linear_pair(source_readers[c], destinations[c], y, x, ix, iy,
                            weights);
              ++x;
              continue;
            }
          }
        }
      }
#endif
      if constexpr (!Linear) {
        const auto ax = geometry.nearest_axis(qx, geometry.source.x,
                                              geometry.source.width,
                                              geometry.bx),
                   ay = geometry.nearest_axis(qy, geometry.source.y,
                                              geometry.source.height,
                                              geometry.by);
        if (member == 2) {
          mask.put(y, x, ax.inside && ay.inside);
          continue;
        }
        for (unsigned c = 0; c < channels; ++c)
          destinations[c].put(y, x,
                              ax.constant || ay.constant
                                  ? borders[c]
                                  : source_readers[c].get(ay.index, ax.index));
      } else {
        if (geometry.source.x == 0 && geometry.source.y == 0 && qx >= .5 &&
            qy >= .5 && qx <= static_cast<double>(geometry.source.width) - .5 &&
            qy <= static_cast<double>(geometry.source.height) - .5 &&
            qx < static_cast<double>(geometry.source.width) &&
            qy < static_cast<double>(geometry.source.height)) {
          if (member == 2) {
            mask.put(y, x, 1);
            continue;
          }
          const double px = qx - .5, py = qy - .5;
          const auto ix = static_cast<std::int64_t>(px),
                     iy = static_cast<std::int64_t>(py);
          const double fx = px - ix, fy = py - iy;
          const double wa = (1 - fx) * (1 - fy), wb = fx * (1 - fy),
                       wc = (1 - fx) * fy, wd = fx * fy;
          const unsigned selected = (wa != 0 ? 1 : 0) | (wb != 0 ? 2 : 0) |
                                    (wc != 0 ? 4 : 0) | (wd != 0 ? 8 : 0);
          for (unsigned c = 0; c < channels; ++c) {
            if (fx == 0 && fy == 0) {
              destinations[c].put(y, x, source_readers[c].get(iy, ix));
              continue;
            }
            double sum = 0;
            const auto samples =
                source_quad(source_readers[c], iy, ix, selected);
            if (wa != 0)
              sum += wa * static_cast<double>(samples[0]);
            if (wb != 0)
              sum += wb * static_cast<double>(samples[1]);
            if (wc != 0)
              sum += wc * static_cast<double>(samples[2]);
            if (wd != 0)
              sum += wd * static_cast<double>(samples[3]);
            destinations[c].put(y, x, static_cast<T>(sum));
          }
          continue;
        }
        const auto ax =
                       geometry.linear_axis(qx, geometry.source.x,
                                            geometry.source.width, geometry.bx),
                   ay = geometry.linear_axis(qy, geometry.source.y,
                                             geometry.source.height,
                                             geometry.by);
        if (member == 2) {
          mask.put(y, x, ax.inside && ay.inside);
          continue;
        }
        for (unsigned c = 0; c < channels; ++c) {
          if (ax.count == 1 && ay.count == 1) {
            const auto& a = ax.taps[0];
            const auto& b = ay.taps[0];
            destinations[c].put(y, x,
                                a.constant || b.constant
                                    ? borders[c]
                                    : source_readers[c].get(b.index, a.index));
            continue;
          }
          double sum = 0;
          for (unsigned j = 0; j < ay.count; ++j)
            for (unsigned i = 0; i < ax.count; ++i) {
              const auto& a = ax.taps[i];
              const auto& b = ay.taps[j];
              const auto weight = a.weight * b.weight;
              if (weight != 0)
                sum +=
                    weight * static_cast<double>(
                                 a.constant || b.constant
                                     ? borders[c]
                                     : source_readers[c].get(b.index, a.index));
            }
          destinations[c].put(y, x, static_cast<T>(sum));
        }
      }
    }
  }
}
}  // namespace ps::plugin_internal::transform
