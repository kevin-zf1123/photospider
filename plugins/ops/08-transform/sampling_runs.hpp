// Copyright 2026 Photospider Authors
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "08-transform/kernels.hpp"

namespace ps::plugin_internal::transform {
#if defined(__clang__) && (defined(__aarch64__) || defined(__x86_64__))
#if defined(__x86_64__)
#define PS_GEO_VECTOR __attribute__((target("avx2")))
#else
#define PS_GEO_VECTOR
#endif
using MapDouble4 = double __attribute__((vector_size(32)));
using MapInt4 = std::int32_t __attribute__((vector_size(16)));
template <class T>
using Sample4 = T __attribute__((ext_vector_type(4)));

template <bool Linear, class M>
PS_GEO_VECTOR inline MapInt4 clamp_map_four(const unsigned char* data,
                                            double upper,
                                            MapDouble4* fraction) {
  constexpr double low = Linear ? .5 : 0.;
#if defined(__x86_64__)
  __m256d v;
  if constexpr (sizeof(M) == 8)
    v = _mm256_loadu_pd(reinterpret_cast<const double*>(data));
  else
    v = _mm256_cvtps_pd(_mm_loadu_ps(reinterpret_cast<const float*>(data)));
  v = _mm256_min_pd(_mm256_max_pd(v, _mm256_set1_pd(low)),
                    _mm256_set1_pd(upper));
  if constexpr (Linear)
    v = _mm256_sub_pd(v, _mm256_set1_pd(.5));
  const auto i = _mm256_cvttpd_epi32(v);
  if constexpr (Linear)
    *fraction = _mm256_sub_pd(v, _mm256_cvtepi32_pd(i));
  return i;
#else
  int32x2_t halves[2];
  for (unsigned half = 0; half < 2; ++half) {
    float64x2_t v;
    if constexpr (sizeof(M) == 8)
      v = vld1q_f64(reinterpret_cast<const double*>(data) + half * 2);
    else
      v = vcvt_f64_f32(
          vld1_f32(reinterpret_cast<const float*>(data) + half * 2));
    v = vminq_f64(vmaxq_f64(v, vdupq_n_f64(low)), vdupq_n_f64(upper));
    if constexpr (Linear)
      v = vsubq_f64(v, vdupq_n_f64(.5));
    const auto i = vcvtq_s64_f64(v);
    halves[half] = vmovn_s64(i);
    if constexpr (Linear) {
      const auto f = vsubq_f64(v, vcvtq_f64_s64(i));
      std::memcpy(reinterpret_cast<unsigned char*>(fraction) + half * sizeof(f),
                  &f, sizeof(f));
    }
  }
  return vcombine_s32(halves[0], halves[1]);
#endif
}

template <class T, bool Consecutive = false, bool UseGather = true>
PS_GEO_VECTOR inline Sample4<T> gather_four(const unsigned char* data,
                                            MapInt4 offsets) {
  Sample4<T> result;
  if constexpr (Consecutive) {
    std::memcpy(&result,
                data + static_cast<std::ptrdiff_t>(offsets[0]) * sizeof(T),
                sizeof(result));
    return result;
  }
#if defined(__x86_64__)
  if constexpr (UseGather && sizeof(T) == 8) {
    using GatherWord = long long;  // NOLINT(runtime/int) AVX2 intrinsic type.
    const auto bits = _mm256_i32gather_epi64(
        reinterpret_cast<const GatherWord*>(data), offsets, 8);
    std::memcpy(&result, &bits, sizeof(result));
    return result;
  } else if constexpr (UseGather && sizeof(T) == 4) {
    const auto bits =
        _mm_i32gather_epi32(reinterpret_cast<const int*>(data), offsets, 4);
    std::memcpy(&result, &bits, sizeof(result));
    return result;
  }
#endif
  {
    T lanes[4];
    for (unsigned k = 0; k < 4; ++k)
      std::memcpy(lanes + k,
                  data + static_cast<std::ptrdiff_t>(offsets[k]) * sizeof(T),
                  sizeof(T));
    std::memcpy(&result, lanes, sizeof(result));
  }
  return result;
}

template <class T, unsigned Channels, bool Consecutive, bool UseGather>
PS_GEO_VECTOR inline MapDouble4 right_neighbours(
    const unsigned char* data, MapInt4 offsets,
    [[maybe_unused]] MapDouble4 left) {
#if defined(__aarch64__)
  if constexpr (Consecutive && Channels > 1 && std::is_same_v<T, float>) {
    // Four adjacent bilinear footprints share three widened source samples.
    T tail;
    std::memcpy(
        &tail, data + (static_cast<std::ptrdiff_t>(offsets[0]) + 4) * sizeof(T),
        sizeof(T));
    const MapDouble4 extra{static_cast<double>(tail), 0., 0., 0.};
    return __builtin_shufflevector(left, extra, 1, 2, 3, 4);
  }
#endif
  return __builtin_convertvector(
      (gather_four<T, Consecutive, UseGather>(data, offsets + 1)), MapDouble4);
}

template <class T, unsigned Channels, bool Consecutive, bool UseGather = true>
PS_GEO_VECTOR inline void linear_four(const unsigned char* data,
                                      MapInt4 offsets, std::int32_t pitch,
                                      MapDouble4 fx, MapDouble4 fy,
                                      const MapDouble4* weights,
                                      unsigned char* out) {
  const auto a = __builtin_convertvector(
      (gather_four<T, Consecutive, UseGather>(data, offsets)), MapDouble4);
  const auto b =
      right_neighbours<T, Channels, Consecutive, UseGather>(data, offsets, a);
  const auto c = __builtin_convertvector(
      (gather_four<T, Consecutive, UseGather>(data, offsets + pitch)),
      MapDouble4);
  const auto d = right_neighbours<T, Channels, Consecutive, UseGather>(
      data, offsets + pitch, c);
  MapDouble4 sum;
  if constexpr (Channels == 1)
    sum = (1. - fy) * ((1. - fx) * a + fx * b) + fy * ((1. - fx) * c + fx * d);
  else
    sum = ((weights[0] * a + weights[1] * b) + weights[2] * c) + weights[3] * d;
  const auto result = __builtin_convertvector(sum, Sample4<T>);
  std::memcpy(out, &result, sizeof(result));
}

// Pointers reference immutable input views for the lifetime of an invocation.
template <class T, unsigned Channels>
struct GatherPlanes {
  std::array<const unsigned char*, Channels> data{};
  std::int32_t pitch = 0, origin_x = 0, origin_y = 0;
  TileIndex tile = UINT64_MAX;
  bool usable = false;
  bool set(Plane<const T> p, unsigned c, std::uint64_t nx, std::uint64_t ny,
           std::uint64_t extent) {
    if (!p.data || p.column != sizeof(T) || p.row <= 0 || p.row % sizeof(T) ||
        p.origin_x < 0 || p.origin_y < 0 ||
        static_cast<std::uint64_t>(p.origin_x) >= nx ||
        static_cast<std::uint64_t>(p.origin_y) >= ny)
      return false;
    const auto stride = static_cast<std::uint64_t>(p.row) / sizeof(T);
    const auto height = std::min(extent, ny - p.origin_y),
               width = std::min(extent, nx - p.origin_x);
    // This bound covers every flattened index, including linear neighbours.
    if (stride > INT32_MAX || (height - 1) * stride + width - 1 > INT32_MAX)
      return false;
    if (c && (pitch != static_cast<std::int32_t>(stride) ||
              origin_x != p.origin_x || origin_y != p.origin_y))
      return false;
    pitch = static_cast<std::int32_t>(stride);
    origin_x = p.origin_x;
    origin_y = p.origin_y;
    data[c] = p.data;
    return true;
  }
};

template <class T, unsigned Channels>
PS_GEO_VECTOR bool select_gather_tile(ImageReader<T>* sources, MapInt4 ix,
                                      MapInt4 iy, int right, int bottom,
                                      std::uint64_t nx, std::uint64_t ny,
                                      GatherPlanes<T, Channels>* cache) {
  const auto extent = sources[0].extent;
  // Tile extents are powers of two. All participating corners must share
  // the high coordinate bits with the first point.
  const auto dx = (ix ^ ix[0]) | ((ix + right) ^ ix[0]);
  const auto dy = (iy ^ iy[0]) | ((iy + bottom) ^ iy[0]);
  if (static_cast<std::uint64_t>(__builtin_reduce_or(dx | dy)) >= extent)
    return false;
  const auto tile = (static_cast<std::uint64_t>(iy[0]) >> sources[0].shift) *
                        sources[0].columns +
                    (static_cast<std::uint64_t>(ix[0]) >> sources[0].shift);
  if (tile != cache->tile) {
    cache->tile = tile;
    cache->usable = true;
    for (unsigned c = 0; c < Channels; ++c) {
      auto& source = sources[c];
      source.locate(iy[0], ix[0]);
      if (!cache->set({source.data, source.row, source.column, source.origin_y,
                       source.origin_x},
                      c, nx, ny, extent)) {
        cache->usable = false;
        break;
      }
    }
  }
  return cache->usable;
}

template <bool Linear, class T, unsigned Channels, class Read>
inline void scalar_sample(Read* sources, Plane<T>* outputs, std::uint64_t y,
                          std::uint64_t x, std::int64_t ix, std::int64_t iy,
                          double fx, double fy) {
  for (unsigned c = 0; c < Channels; ++c) {
    if (!Linear || (fx == 0 && fy == 0)) {
      outputs[c].put(y, x, sources[c].get(iy, ix));
    } else {
      const unsigned selected = 1 | (fx != 0 ? 2 : 0) | (fy != 0 ? 4 : 0) |
                                (fx != 0 && fy != 0 ? 8 : 0);
      const auto v = source_quad(sources[c], iy, ix, selected);
      const double sx = 1 - fx, sy = 1 - fy;
      double sum = sx * sy * static_cast<double>(v[0]);
      if (fx != 0)
        sum += fx * sy * static_cast<double>(v[1]);
      if (fy != 0)
        sum += sx * fy * static_cast<double>(v[2]);
      if (fx != 0 && fy != 0)
        sum += fx * fy * static_cast<double>(v[3]);
      outputs[c].put(y, x, static_cast<T>(sum));
    }
  }
}

template <class T, unsigned Channels, class M, class N, class Read>
PS_GEO_VECTOR inline bool copy_nearest_sixteen(
    Read* sources, GatherPlanes<T, Channels>& planes, const unsigned char* px,
    const unsigned char* py, const unsigned char* mask,
    const std::array<unsigned char*, Channels>& rows, std::uint64_t x,
    std::uint64_t nx, std::uint64_t ny) {
#if defined(__x86_64__)
  const auto flags =
      _mm_loadu_si128(reinterpret_cast<const __m128i*>(mask + x));
  if (_mm_movemask_epi8(_mm_cmpeq_epi8(flags, _mm_set1_epi8(1))) != 0xffff)
    return false;
#else
  static constexpr std::array<std::uint8_t, 16> valid{1, 1, 1, 1, 1, 1, 1, 1,
                                                      1, 1, 1, 1, 1, 1, 1, 1};
  if (std::memcmp(mask + x, valid.data(), valid.size()) != 0)
    return false;
#endif
  MapInt4 ix[4], iy[4];
  for (unsigned j = 0; j < 4; ++j) {
    ix[j] = clamp_map_four<false, M>(px + (x + 4 * j) * sizeof(M),
                                     static_cast<double>(nx - 1), nullptr);
    iy[j] = clamp_map_four<false, N>(py + (x + 4 * j) * sizeof(N),
                                     static_cast<double>(ny - 1), nullptr);
  }
  if constexpr (!std::is_same_v<Read, Plane<const T>>) {
    MapInt4 different{};
    for (unsigned j = 0; j < 4; ++j)
      different |= (ix[j] ^ ix[0][0]) | (iy[j] ^ iy[0][0]);
    if (static_cast<std::uint64_t>(__builtin_reduce_or(different)) >=
            sources[0].extent ||
        !select_gather_tile(sources, ix[0], iy[0], 0, 0, nx, ny, &planes))
      return false;
  }
  MapInt4 offsets[4], different{};
  bool consecutive[4], repeated[4];
  for (unsigned j = 0; j < 4; ++j) {
    offsets[j] =
        (iy[j] - planes.origin_y) * planes.pitch + (ix[j] - planes.origin_x);
    const auto starts = offsets[j] - MapInt4{0, 1, 2, 3};
    consecutive[j] = __builtin_reduce_or(starts ^ starts[0]) == 0;
    repeated[j] = __builtin_reduce_or(offsets[j] ^ offsets[j][0]) == 0;
    different |= (starts - static_cast<int>(4 * j)) ^ offsets[0][0];
  }
  // A contiguous span needs only one raw copy per channel. Scattered
  // packets share the same checked offsets across the requested planes.
  const bool whole = __builtin_reduce_or(different) == 0;
  for (unsigned c = 0; c < Channels; ++c) {
    auto* out = rows[c] + x * sizeof(T);
    if (whole) {
      std::memcpy(out,
                  planes.data[c] +
                      static_cast<std::ptrdiff_t>(offsets[0][0]) * sizeof(T),
                  16 * sizeof(T));
    } else {
      for (unsigned j = 0; j < 4; ++j) {
        Sample4<T> value;
        if (consecutive[j]) {
          value = gather_four<T, true>(planes.data[c], offsets[j]);
        } else if (repeated[j]) {
          T word;
          std::memcpy(
              &word, planes.data[c] + std::ptrdiff_t(offsets[j][0]) * sizeof(T),
              sizeof(T));
          value = Sample4<T>{word, word, word, word};
        } else {
          for (unsigned lane = 0; lane < 4; ++lane) {
            T word;
            std::memcpy(
                &word,
                planes.data[c] + std::ptrdiff_t(offsets[j][lane]) * sizeof(T),
                sizeof(T));
            value[lane] = word;
          }
        }
        std::memcpy(out + 4 * j * sizeof(T), &value, sizeof(value));
      }
    }
  }
  return true;
}

template <bool Linear, class T, unsigned Channels, bool UseGather, class R,
          class M, class N, class Poll>  // NOLINT(whitespace/indent_namespace)
PS_GEO_VECTOR void sample_gathered_region(
    R* sources, Plane<T>* outputs, const T* fills, Plane<const M> mx,
    Plane<const N> my, Plane<const std::uint8_t> valid, std::uint64_t nx,
    std::uint64_t ny, std::uint64_t ox, std::uint64_t oy, std::uint64_t first_y,
    std::uint64_t end_y, std::uint64_t first_x, std::uint64_t end_x,
    GatherPlanes<T, Channels>& planes, Poll& poll) {
  constexpr double low = Linear ? .5 : 0.;
  const double upper_x = static_cast<double>(nx) - (Linear ? .5 : 1.);
  const double upper_y = static_cast<double>(ny) - (Linear ? .5 : 1.);
  for (auto y = first_y; y < end_y; ++y) {
    poll((Linear ? 9 : 3) * (end_x - first_x) * Channels);
    std::array<unsigned char*, Channels> output_rows{};
    for (unsigned c = 0; c < Channels; ++c)
      output_rows[c] =
          outputs[c].data + static_cast<std::ptrdiff_t>(y) * outputs[c].row;
    const auto rx = source_row(mx, oy + y), ry = source_row(my, oy + y);
    const auto rv = source_row(valid, oy + y);
    const auto gx = static_cast<std::int64_t>(ox);
    const auto* px = rx.data + (gx - rx.origin) * rx.column;
    const auto* py = ry.data + (gx - ry.origin) * ry.column;
    const auto* pv = rv.data + (gx - rv.origin);
    for (auto x = first_x; x < end_x; x += 4) {
      if (x != first_x && !(x & 1023))
        poll(0);
#if defined(__x86_64__)
      constexpr bool batch_nearest = Channels == 3 && sizeof(T) == 8;
#else
      constexpr bool batch_nearest = sizeof(T) == 4 || sizeof(T) == 8;
#endif
      if constexpr (!Linear && batch_nearest) {
        if (end_x - x >= 16 && (x & 1023) <= 1008 &&
            copy_nearest_sixteen<T, Channels, M, N>(sources, planes, px, py, pv,
                                                    output_rows, x, nx, ny)) {
          x += 12;
          continue;
        }
      }

      const auto count = std::min<std::uint64_t>(4, end_x - x);
      std::uint32_t flags = 0;
      if (count == 4)
        std::memcpy(&flags, pv + x, sizeof(flags));
      if (count == 4 && flags == 0) {
        for (unsigned c = 0; c < Channels; ++c) {
          const Sample4<T> fill{fills[c], fills[c], fills[c], fills[c]};
          std::memcpy(output_rows[c] + x * sizeof(T), &fill, sizeof(fill));
        }
        continue;
      }
      if (flags != UINT32_C(0x01010101)) {
        for (unsigned k = 0; k < count; ++k) {
          if (!pv[x + k]) {
            for (unsigned c = 0; c < Channels; ++c)
              outputs[c].put(y, x + k, fills[c]);
            continue;
          }
          const double u = std::clamp(static_cast<double>(rx.get(gx + x + k)),
                                      low, upper_x) -
                           low;
          const double v = std::clamp(static_cast<double>(ry.get(gx + x + k)),
                                      low, upper_y) -
                           low;
          const auto ix = static_cast<std::int32_t>(u),
                     iy = static_cast<std::int32_t>(v);
          scalar_sample<Linear, T, Channels>(sources, outputs, y, x + k, ix, iy,
                                             u - ix, v - iy);
        }
        continue;
      }
      MapDouble4 fx{}, fy{};
      const auto ix =
          clamp_map_four<Linear, M>(px + x * sizeof(M), upper_x, &fx);
      const auto iy =
          clamp_map_four<Linear, N>(py + x * sizeof(N), upper_y, &fy);
      // The two support bits select a right and a lower neighbour. Use a
      // shared stencil only when every lane has the same nonzero taps.
      unsigned support = Linear ? 3 : 0;
      bool packed = true;
      if constexpr (Linear) {
        const auto xzero = fx == 0, yzero = fy == 0;
        if (__builtin_reduce_or(xzero | yzero)) {
          const bool x_unit = __builtin_reduce_and(xzero) != 0;
          const bool y_unit = __builtin_reduce_and(yzero) != 0;
          packed = (x_unit || !__builtin_reduce_or(xzero)) &&
                   (y_unit || !__builtin_reduce_or(yzero));
          support = (x_unit ? 0 : 1) | (y_unit ? 0 : 2);
        }
      }
      if constexpr (!std::is_same_v<R, Plane<const T>>) {
        if (packed)
          packed = select_gather_tile(sources, ix, iy, support & 1,
                                      support >> 1, nx, ny, &planes);
      }
      if (!packed) {
        for (unsigned k = 0; k < 4; ++k)
          scalar_sample<Linear, T, Channels>(sources, outputs, y, x + k, ix[k],
                                             iy[k], fx[k], fy[k]);
        continue;
      }
      const MapInt4 offsets =
          (iy - planes.origin_y) * planes.pitch + (ix - planes.origin_x);
      // Subtracting the lane number also works near the Int32 upper bound.
      const auto bases = offsets - MapInt4{0, 1, 2, 3};
      const bool consecutive = __builtin_reduce_or(bases ^ bases[0]) == 0;
      MapDouble4 weights[4];
      if constexpr (Linear && Channels > 1) {
        if (support == 3) {
          const auto sx = 1. - fx, sy = 1. - fy;
          weights[0] = sx * sy;
          weights[1] = fx * sy;
          weights[2] = sx * fy;
          weights[3] = fx * fy;
        }
      }
      for (unsigned c = 0; c < Channels; ++c) {
        auto* out = output_rows[c] + x * sizeof(T);
        const auto* p = planes.data[c];
        if (!Linear || support == 0) {
          const auto values =
              consecutive ? gather_four<T, true>(p, offsets)
                          : gather_four<T, false, UseGather>(p, offsets);
          std::memcpy(out, &values, sizeof(values));
        } else if (support != 3) {
          const auto delta = support == 1 ? 1 : planes.pitch;
          const auto weight = support == 1 ? fx : fy;
          const auto low_values =
              consecutive ? gather_four<T, true>(p, offsets)
                          : gather_four<T, false, UseGather>(p, offsets);
          const auto high_values =
              consecutive
                  ? gather_four<T, true>(p, offsets + delta)
                  : gather_four<T, false, UseGather>(p, offsets + delta);
          const auto sum =
              (1. - weight) * __builtin_convertvector(low_values, MapDouble4) +
              weight * __builtin_convertvector(high_values, MapDouble4);
          const auto values = __builtin_convertvector(sum, Sample4<T>);
          std::memcpy(out, &values, sizeof(values));
        } else if (consecutive) {
          linear_four<T, Channels, true>(p, offsets, planes.pitch, fx, fy,
                                         weights, out);
        } else {
          linear_four<T, Channels, false, UseGather>(p, offsets, planes.pitch,
                                                     fx, fy, weights, out);
        }
      }
    }
  }
}

template <bool Linear, class T, unsigned Channels, class Read, class M, class N,
          class Poll>  // NOLINT(whitespace/indent_namespace)
PS_GEO_VECTOR bool sample_gathered(
    Read* sources, Plane<T>* outputs, const T* fills, Plane<const M> mx,
    Plane<const N> my, Plane<const std::uint8_t> valid, std::uint64_t nx,
    std::uint64_t ny, std::uint64_t ox, std::uint64_t oy, std::uint64_t h,
    std::uint64_t w, Poll poll) {
  if (mx.column != sizeof(M) || my.column != sizeof(N) || valid.column != 1 ||
      w < 4)
    return false;
  GatherPlanes<T, Channels> planes;
  for (unsigned c = 0; c < Channels; ++c) {
    if (outputs[c].column != sizeof(T))
      return false;
    if constexpr (std::is_same_v<Read, Plane<const T>>) {
      if (sources[c].origin_x || sources[c].origin_y ||
          !planes.set(sources[c], c, nx, ny, UINT64_MAX))
        return false;
    } else if (!sources[c].regular || sources[c].extent != sources[0].extent ||
               sources[c].columns != sources[0].columns) {
      return false;
    }
  }
  auto region =
      sample_gathered_region<Linear, T, Channels, true, Read, M, N, Poll>;
#if defined(__x86_64__)
  if constexpr (Linear && (sizeof(T) == 4 || sizeof(T) == 8)) {
    // Irregular four-pixel neighbourhoods are cheaper to load individually
    // on Intel hybrid efficiency cores. Consecutive neighbours stay packed.
    if (w >= 16 && h > 1023 / w &&
        current_intel_core_type() == IntelCoreType::Efficiency)
      region =
          sample_gathered_region<Linear, T, Channels, false, Read, M, N, Poll>;
  }
#endif
#if defined(__x86_64__)
  if constexpr (Channels == 3 && sizeof(T) == 8) {
    // Keep the neighbouring source rows for all three planes close in cache.
    // Each block begins on a packet boundary and charges its own output rows.
    if (w >= 512 && h > (1048576 - 1) / w) {
      for (std::uint64_t y = 0; y < h; y += 8) {
        for (std::uint64_t x = 0; x < w; x += 256) {
          region(sources, outputs, fills, mx, my, valid, nx, ny, ox, oy, y,
                 y + std::min<std::uint64_t>(8, h - y), x,
                 x + std::min<std::uint64_t>(256, w - x), planes, poll);
        }
      }
      return true;
    }
  }
#endif
  region(sources, outputs, fills, mx, my, valid, nx, ny, ox, oy, 0, h, 0, w,
         planes, poll);
  return true;
}
template <bool Linear, class T, unsigned Channels, class Read, class X, class Y,
          class V, class Poll>  // NOLINT(whitespace/indent_namespace)
bool sample_gathered(Read*, Plane<T>*, const T*, X, Y, V, std::uint64_t,
                     std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                     std::uint64_t, Poll) {
  return false;
}
#undef PS_GEO_VECTOR
#endif
}  // namespace ps::plugin_internal::transform
