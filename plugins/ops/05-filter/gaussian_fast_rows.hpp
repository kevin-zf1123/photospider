// Copyright 2026 Photospider contributors
#pragma once

#include <algorithm>
#include <cstring>

#include "05-filter/gaussian_fast_axis.hpp"

namespace ps::plugin_internal::filter::native_gaussian {
#if PS_FRQ_PACKETS
// Four adjacent output rows reuse the same vertical source packets.
template <int Radius, unsigned Lines, class T>
PS_FRQ_VECTOR_TARGET void vertical_group(const T* const* inputs,
                                         T* __restrict output, Size width,
                                         const T* __restrict weights) {
  using P = frequency::NativePacket<T>;
  Size i = 0;
  for (; i + P::width <= width; i += P::width) {
    typename P::Register rows[2 * Radius + Lines];
#pragma unroll
    for (unsigned k = 0; k < 2 * Radius + Lines; ++k)
      rows[k] = P::load(inputs[k] + i);
#pragma unroll
    for (unsigned q = 0; q < Lines; ++q) {
      auto sum = P::scale(rows[q + Radius], weights[0]);
#pragma unroll
      for (int j = 1; j <= Radius; ++j)
        sum = P::madd(sum, P::add(rows[q + Radius - j], rows[q + Radius + j]),
                      weights[j]);
      P::store(output + q * width + i, sum);
    }
  }
  for (; i < width; ++i) {
    for (unsigned q = 0; q < Lines; ++q) {
      T sum = inputs[q + Radius][i] * weights[0];
      for (int j = 1; j <= Radius; ++j)
        sum = std::fma(inputs[q + Radius - j][i] + inputs[q + Radius + j][i],
                       weights[j], sum);
      output[q * width + i] = sum;
    }
  }
}

template <int Radius, class T>
PS_FRQ_VECTOR_TARGET void horizontal_span(const T* __restrict in,
                                          T* __restrict out, Size n,
                                          const T* __restrict weights) {
  using P = frequency::NativePacket<T>;
  Size i = 0;
  for (; i + 4 * P::width <= n; i += 4 * P::width) {
    typename P::Register sums[4];
#pragma unroll
    for (unsigned q = 0; q < 4; ++q)
      sums[q] = P::scale(P::load(in + i + q * P::width), weights[0]);
#pragma unroll
    for (int j = 1; j <= Radius; ++j) {
#pragma unroll
      for (unsigned q = 0; q < 4; ++q) {
        const auto* at = in + i + q * P::width;
        sums[q] = P::madd(sums[q], P::add(P::load(at - j), P::load(at + j)),
                          weights[j]);
      }
    }
#pragma unroll
    for (unsigned q = 0; q < 4; ++q)
      P::store(out + i + q * P::width, sums[q]);
  }
  for (; i + P::width <= n; i += P::width) {
    auto sum = P::scale(P::load(in + i), weights[0]);
    for (int j = 1; j <= Radius; ++j)
      sum = P::madd(sum, P::add(P::load(in + i - j), P::load(in + i + j)),
                    weights[j]);
    P::store(out + i, sum);
  }
  for (; i < n; ++i) {
    T sum = in[i] * weights[0];
    for (int j = 1; j <= Radius; ++j)
      sum = std::fma(*(in + i - j) + in[i + j], weights[j], sum);
    out[i] = sum;
  }
}

template <class T>
using DenseHorizontal = void (*)(const T*, T*, Size, const T*);

template <class T>
using DenseVertical = void (*)(const T* const*, T*, Size, const T*);

template <class T>
DenseHorizontal<T> dense_horizontal(Size r) {
  switch (r) {
    case 1:
      return horizontal_span<1, T>;
    case 2:
      return horizontal_span<2, T>;
    case 3:
      return horizontal_span<3, T>;
    case 4:
      return horizontal_span<4, T>;
    case 5:
      return horizontal_span<5, T>;
    case 6:
      return horizontal_span<6, T>;
    case 7:
      return horizontal_span<7, T>;
    default:
      return horizontal_span<8, T>;
  }
}
template <unsigned Lines, class T>
DenseVertical<T> dense_vertical(Size r) {
  switch (r) {
    case 1:
      return vertical_group<1, Lines, T>;
    case 2:
      return vertical_group<2, Lines, T>;
    case 3:
      return vertical_group<3, Lines, T>;
    case 4:
      return vertical_group<4, Lines, T>;
    case 5:
      return vertical_group<5, Lines, T>;
    case 6:
      return vertical_group<6, Lines, T>;
    case 7:
      return vertical_group<7, Lines, T>;
    default:
      return vertical_group<8, Lines, T>;
  }
}

template <class T>
bool dense_small(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                 const T* input, T* output, T* scratch, const Work* work) {
  constexpr Size lanes = frequency::NativePacket<T>::width;
  const Size w = g.w, h = g.h, rx = ax.radius, ry = ay.radius;
  if (w > 64 || h > 64 || w <= rx || h <= ry || !rx || !ry || rx > 8 ||
      ry > 8 || !frequency::transform_packets_available())
    return false;
  const Size pitch = (w + lanes - 1) / lanes * lanes;
  admit(work, Wide(h) * pitch * (2 * rx + 2 * ry + 2));
  if (rx == 1 && ry == 1 && pitch > w) {
    const T c = static_cast<T>(g.cval);
    const auto left = edge_index(g, -1, w), right = edge_index(g, w, w);
    T* interior = scratch + w;
    const T* wx = ax.weights.data();
    // Stream the horizontal interior through row boundaries, then replace
    // their two affected samples using the configured extension.
    horizontal_span<1, T>(input + 1, interior + 1, w * h - 2, wx);
    for (Size j = 0; j < h; ++j) {
      cancelled(work);
      const T* p = input + j * w;
      T* q = interior + j * w;
      q[0] = std::fma((left < 0 ? c : p[left]) + p[1], wx[1], p[0] * wx[0]);
      q[w - 1] = std::fma(p[w - 2] + (right < 0 ? c : p[right]), wx[1],
                          p[w - 1] * wx[0]);
    }
    const auto fill_boundary_row = [&](T* dst, std::int64_t y) {
      const auto mapped = edge_index(g, y, h);
      if (mapped < 0)
        std::fill_n(dst, w, c);
      else
        std::memcpy(dst, interior + mapped * w, w * sizeof(T));
    };
    fill_boundary_row(scratch, -1);
    fill_boundary_row(interior + h * w, h);
    cancelled(work);
    const T* rows[3] = {scratch, interior, interior + w};
    vertical_group<1, 1, T>(rows, output, h * w, ay.weights.data());
    if (work)
      check((*work)(0));
    return true;
  }
  const auto* wx = ax.weights.data();
  const auto* wy = ay.weights.data();
  const auto horizontal = dense_horizontal<T>(rx);
  const auto four = dense_vertical<4, T>(ry);
  const auto vertical = dense_vertical<1, T>(ry);
  T* pad = scratch + (h + 1) * pitch;
  auto* constant_row = scratch + h * pitch;
  std::fill_n(constant_row, pitch, static_cast<T>(g.cval));
  std::fill_n(pad + rx + w + rx, pitch - w, T(0));
  for (Size j = 0; j < h; ++j) {
    cancelled(work);
    const auto* p = input + j * w;
    std::memcpy(pad + rx, p, w * sizeof(T));
    if (g.boundary == Boundary::Constant || g.boundary == Boundary::Clamp) {
      std::fill_n(
          pad, rx,
          g.boundary == Boundary::Constant ? static_cast<T>(g.cval) : p[0]);
      std::fill_n(
          pad + rx + w, rx,
          g.boundary == Boundary::Constant ? static_cast<T>(g.cval) : p[w - 1]);
    } else if (g.boundary == Boundary::Wrap) {
      std::memcpy(pad, p + w - rx, rx * sizeof(T));
      std::memcpy(pad + rx + w, p, rx * sizeof(T));
    } else {
      const Size bias = g.boundary == Boundary::Whole ? 1 : 0;
      std::reverse_copy(p + bias, p + rx + bias, pad);
      std::reverse_copy(p + w - rx - bias, p + w - bias, pad + rx + w);
    }
    horizontal(pad + rx, scratch + j * pitch, pitch, wx);
  }
  const T* rows[80];
  for (Size j = 0; j < h + 2 * ry; ++j) {
    const auto y = edge_index(
        g, static_cast<std::int64_t>(j) - static_cast<std::int64_t>(ry), h);
    rows[j] = y < 0 ? constant_row : scratch + y * pitch;
  }
  Size j = 0;
  for (; j + 4 <= h; j += 4) {
    cancelled(work);
    four(rows + j, output + j * w, w, wy);
  }
  for (; j < h; ++j) {
    cancelled(work);
    vertical(rows + j, output + j * w, w, wy);
  }
  if (work)
    check((*work)(0));
  return true;
}

#if defined(__x86_64__)
template <int HX, int VY, class T>
PS_FRQ_VECTOR_TARGET void fused_four_span(const T* src, Size stride,
                                          T* const* ring, T* output, Size w,
                                          Size start, Size n, const T* wx,
                                          const T* wy) {
  using P = frequency::NativePacket<T>;
  Size x = 0;
  for (; x + P::width <= n; x += P::width) {
    typename P::Register rows[2 * VY + 4];
#pragma unroll
    for (int j = 0; j < 2 * VY; ++j)
      rows[j] = P::load(ring[j] + start + x);
#pragma unroll
    for (int q = 0; q < 4; ++q) {
      const T* at = src + q * stride + x;
      auto h = P::scale(P::load(at), wx[0]);
#pragma unroll
      for (int j = 1; j <= HX; ++j)
        h = P::madd(h, P::add(P::load(at - j), P::load(at + j)), wx[j]);
      rows[2 * VY + q] = h;
      P::store(ring[2 * VY + q] + start + x, h);
    }
#pragma unroll
    for (int q = 0; q < 4; ++q) {
      auto v = P::scale(rows[q + VY], wy[0]);
#pragma unroll
      for (int j = 1; j <= VY; ++j)
        v = P::madd(v, P::add(rows[q + VY - j], rows[q + VY + j]), wy[j]);
      P::store(output + q * w + start + x, v);
    }
  }
  for (; x < n; ++x) {
    for (int q = 0; q < 4; ++q) {
      const T* at = src + q * stride + x;
      T h = at[0] * wx[0];
      for (int j = 1; j <= HX; ++j)
        h = std::fma(at[-j] + at[j], wx[j], h);
      ring[2 * VY + q][start + x] = h;
    }
    for (int q = 0; q < 4; ++q) {
      T v = ring[q + VY][start + x] * wy[0];
      for (int j = 1; j <= VY; ++j)
        v = std::fma(ring[q + VY - j][start + x] + ring[q + VY + j][start + x],
                     wy[j], v);
      output[q * w + start + x] = v;
    }
  }
}

template <class T>
using FusedFour = void (*)(const T*, Size, T* const*, T*, Size, Size, Size,
                           const T*, const T*);

template <int HX, class T>
FusedFour<T> fused_for_height(Size ry) {
  switch (ry) {
    case 1:
      return fused_four_span<HX, 1, T>;
    case 2:
      return fused_four_span<HX, 2, T>;
    case 3:
      return fused_four_span<HX, 3, T>;
    case 4:
      return fused_four_span<HX, 4, T>;
    default:
      return nullptr;
  }
}
template <class T>
FusedFour<T> fused_four(Size rx, Size ry) {
  // Short horizontal and vertical sums fit together in AVX2 registers.
  switch (rx) {
    case 1:
      return fused_for_height<1, T>(ry);
    case 2:
      return fused_for_height<2, T>(ry);
    case 3:
      return fused_for_height<3, T>(ry);
    case 4:
      return fused_for_height<4, T>(ry);
    default:
      return nullptr;
  }
}
#endif

template <unsigned Lines, bool ReuseBoundary, class T>
bool dense_row_ring(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                    const T* input, T* output, T* scratch, const Work* work) {
  const Size w = g.w, h = g.h, rx = ax.radius, ry = ay.radius;
  if (w < 32 || w > 8192 || h < 4 || !rx || !ry || rx > 8 || ry > 8 ||
      !frequency::transform_packets_available())
    return false;
  const auto horizontal = dense_horizontal<T>(rx);
  const auto vertical =
      Lines == 8 ? vertical_group<8, 8, T> : dense_vertical<4, T>(ry);
  const auto one = dense_vertical<1, T>(ry);
  const Size count = 2 * ry + Lines;
#if defined(__x86_64__)
  // On AVX2 the four-row interleave can stall when every row repeats the
  // same source and destination cache-line offset within a 4 KiB page.
  constexpr std::uintptr_t kPageLineMask = 4096 - 64;
  const bool same_page_offset = sizeof(T) == 4 && rx >= 4 &&
                                (w * sizeof(T)) % 4096 == 0 &&
                                ((reinterpret_cast<std::uintptr_t>(input) ^
                                  reinterpret_cast<std::uintptr_t>(output)) &
                                 kPageLineMask) == 0;
  const auto fused = Lines == 4 && !ReuseBoundary && !same_page_offset &&
                             (sizeof(T) == 4 || Wide(w) * h >= 131072)
                         ? fused_four<T>(rx, ry)
                         : nullptr;
#endif
  // Add a cache line between consecutive aligned rows to stagger their sets.
  const Size pitch = ((w * sizeof(T) + 63) / 64 + 1) * (64 / sizeof(T));
  const Size edge = std::min<Size>(16, w / 2);
  const Size high = w - edge;
  const auto* wx = ax.weights.data();
  const auto* wy = ay.weights.data();
  std::int64_t left[8], right[8];
  for (Size i = 0; i < rx; ++i) {
    left[i] =
        g.map(static_cast<std::int64_t>(i) - static_cast<std::int64_t>(rx), w);
    right[i] = g.map(w + i, w);
  }
  admit(work,
        Wide(w) * (h + 2 * ry) * (1 + 2 * rx) + Wide(w) * h * (1 + 2 * ry));
  T* ring[2 * (16 + Lines)];
  for (Size k = 0; k < count; ++k)
    ring[k] = ring[count + k] = scratch + k * pitch;
  std::int64_t cached[16 + Lines];
  if constexpr (ReuseBoundary)
    std::fill_n(cached, count, -1);
  Size next = 0;
  const auto pack_edges = [&](const T* src, T* lo, T* hi) {
    for (Size j = 0; j < rx; ++j) {
      lo[j] = left[j] < 0 ? static_cast<T>(g.cval) : src[left[j]];
      hi[rx + edge + j] = right[j] < 0 ? static_cast<T>(g.cval) : src[right[j]];
    }
    std::memcpy(lo + rx, src, (edge + rx) * sizeof(T));
    std::memcpy(hi, src + high - rx, (edge + rx) * sizeof(T));
  };
  const auto load_row = [&](Size extended_y) {
    cancelled(work);
    const auto logical =
        static_cast<std::int64_t>(extended_y) - static_cast<std::int64_t>(ry);
    const auto sy = logical >= 0 && static_cast<Size>(logical) < h
                        ? logical
                        : g.map(logical, h);
    Size slot = next;
    if constexpr (ReuseBoundary) {
      // Clamp and reflection map adjacent coordinates to samples at most one
      // row apart. Distinct live source rows therefore occupy distinct slots.
      slot = static_cast<Size>(sy) % count;
      ring[next] = ring[next + count] = scratch + slot * pitch;
    }
    next = (next + 1 == count) ? 0 : next + 1;
    if constexpr (ReuseBoundary) {
      if (cached[slot] == sy)
        return;
      cached[slot] = sy;
    }
    T* row = scratch + slot * pitch;
    if (sy < 0) {
      std::fill_n(row, w, static_cast<T>(g.cval));
      return;
    }
    const auto* src = input + sy * w;
    T lo[32], hi[32];
    pack_edges(src, lo, hi);
    horizontal(lo + rx, row, edge, wx);
    horizontal(src + edge, row + edge, high - edge, wx);
    horizontal(hi + rx, row + high, edge, wx);
  };
  for (Size j = 0; j < 2 * ry; ++j)
    load_row(j);
  Size y = 0;
  for (; y + Lines <= h; y += Lines) {
#if defined(__x86_64__)
    // A four-row group with physical input rows can feed its fresh horizontal
    // packets straight into the vertical pass before evicting them from
    // registers.
    if (fused && y + ry + 4 <= h) {
      cancelled(work);
      constexpr Size kBorderPitch = 32;
      T lower[4 * kBorderPitch], upper[4 * kBorderPitch];
      const T* src = input + (y + ry) * w;
      for (unsigned q = 0; q < 4; ++q) {
        pack_edges(src + q * w, lower + q * kBorderPitch,
                   upper + q * kBorderPitch);
      }
      next = (next + 4) % count;
      auto* dst = output + y * w;
      fused(lower + rx, kBorderPitch, ring + next, dst, w, 0, edge, wx, wy);
      fused(src + edge, w, ring + next, dst, w, edge, high - edge, wx, wy);
      fused(upper + rx, kBorderPitch, ring + next, dst, w, high, edge, wx, wy);
      continue;
    }
#endif
    for (Size q = 0; q < Lines; ++q)
      load_row(y + 2 * ry + q);
    vertical(ring + next, output + y * w, w, wy);
  }
  for (; y < h; ++y) {
    load_row(y + 2 * ry);
    const auto start =
        next + Lines - 1 < count ? next + Lines - 1 : next + Lines - 1 - count;
    one(ring + start, output + y * w, w, wy);
  }
  if (work)
    check((*work)(0));
  return true;
}
template <class T>
bool dense_rows(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                const T* input, T* output, T* scratch, const Work* work) {
  // Repeated evaluations are material for wide images with a short Y axis.
  const bool reuse_boundary =
      g.h <= 64 && g.w >= 256 &&
      (g.boundary == Boundary::Clamp || g.boundary == Boundary::Half ||
       g.boundary == Boundary::Whole);
  if (dense_vertical_lines<T>(g.w, g.h, ay.radius) == 8)
    return dense_row_ring<8, false>(g, ax, ay, input, output, scratch, work);
  if (reuse_boundary)
    return dense_row_ring<4, true>(g, ax, ay, input, output, scratch, work);
  return dense_row_ring<4, false>(g, ax, ay, input, output, scratch, work);
}
#endif

// A full image chooses the pass order once. A cropped, transposed or tiled
// invocation uses the same vertical intermediate at each consumed x position.
template <class T>
bool vertical_first(const Geometry& g, const Axis<T>& x, const Axis<T>& y) {
  return x.radius == 1 && y.radius == 1 && g.w >= 32 && g.w <= 8192 && g.h >= 3;
}

#if PS_FRQ_PACKETS
#if defined(__x86_64__)
#define PS_GAUSSIAN_SHIFT __attribute__((target("avx2,fma")))
#define PS_GAUSSIAN_SHIFT_INLINE \
  inline __attribute__((always_inline, target("avx2,fma")))
#else
#define PS_GAUSSIAN_SHIFT
#define PS_GAUSSIAN_SHIFT_INLINE inline __attribute__((always_inline))
#endif
template <class T>
PS_GAUSSIAN_SHIFT_INLINE auto vertical_packet(const T* lo, const T* mid,
                                              const T* hi, Size i, T a, T b) {
  using P = frequency::NativePacket<T>;
  return P::madd(P::scale(P::load(mid + i), a),
                 P::add(P::load(lo + i), P::load(hi + i)), b);
}

#if !defined(__x86_64__)
template <class T>
PS_GAUSSIAN_SHIFT_INLINE auto shift_three(
    typename frequency::NativePacket<T>::Register prev,
    typename frequency::NativePacket<T>::Register cur,
    typename frequency::NativePacket<T>::Register next, T a, T b) {
  using P = frequency::NativePacket<T>;
  if constexpr (sizeof(T) == 4)
    return P::madd(P::scale(cur, a),
                   P::add(vextq_f32(prev, cur, 3), vextq_f32(cur, next, 1)), b);
  else
    return P::madd(P::scale(cur, a),
                   P::add(vextq_f64(prev, cur, 1), vextq_f64(cur, next, 1)), b);
}
#endif

template <class T>
PS_GAUSSIAN_SHIFT Size vertical_stream(const T* lo, const T* mid, const T* hi,
                                       T* __restrict out, Size w, T left,
                                       T right, T xa, T xb, T ya, T yb) {
#if defined(__x86_64__)
  using P = frequency::NativePacket<T>;
  using Packet = typename P::Register;
  constexpr Size lanes = P::width;
  const auto splat = [](T value) PS_GAUSSIAN_SHIFT {
    if constexpr (sizeof(T) == 4)
      return _mm256_set1_ps(value);
    else
      return _mm256_set1_pd(value);
  };
  const auto at = [&](Size x) PS_GAUSSIAN_SHIFT {
    return vertical_packet(lo, mid, hi, x, ya, yb);
  };
  const auto sample = [&](Size x) {
    return std::fma(lo[x] + hi[x], yb, mid[x] * ya);
  };
  const auto bridge = [&](Packet a, Packet b) PS_GAUSSIAN_SHIFT {
    if constexpr (sizeof(T) == 4)
      return _mm256_permute2f128_ps(a, b, 0x21);
    else
      return _mm256_permute2f128_pd(a, b, 0x21);
  };
  const auto filter = [&](Packet before, Packet center,
                          Packet after) PS_GAUSSIAN_SHIFT {
    Packet lower, upper;
    // Select adjacent samples within each 128-bit lane. Clang otherwise lowers
    // the FP32 alignr intrinsics to four separate floating-point shuffles.
    asm("vpalignr {%3, %1, %2, %0|%0, %2, %1, %3}"
        : "=x"(lower)
        : "x"(before), "x"(center), "i"(16 - sizeof(T)));
    asm("vpalignr {%3, %1, %2, %0|%0, %2, %1, %3}"
        : "=x"(upper)
        : "x"(center), "x"(after), "i"(sizeof(T)));
    return P::madd(P::scale(center, xa), P::add(lower, upper), xb);
  };
  Size x = 0;
  T previous = left;
  const Size prefix =
      (0 - reinterpret_cast<std::uintptr_t>(out) / sizeof(T)) % lanes;
  if (prefix) {
    T current = sample(0);
    for (; x < prefix; ++x) {
      const T next = sample(x + 1);
      out[x] = std::fma(previous + next, xb, current * xa);
      previous = current;
      current = next;
    }
  }
  auto center = at(x);
  auto before = bridge(splat(previous), center);
#if defined(__clang__)
#pragma clang loop unroll_count(4)
#endif
  for (; x + 2 * lanes <= w; x += lanes) {
    const auto next = at(x + lanes);
    const auto after = bridge(center, next);
    P::store(out + x, filter(before, center, after));
    before = after;
    center = next;
  }
  const Size end = x + lanes;
  const T neighbor = end == w ? right : sample(end);
  P::store(out + x, filter(before, center, bridge(center, splat(neighbor))));
  if (end < w) {
    T prev = sample(end - 1), cur = neighbor;
    for (Size i = end; i < w; ++i) {
      const T next = i + 1 == w ? right : sample(i + 1);
      out[i] = std::fma(prev + next, xb, cur * xa);
      prev = cur;
      cur = next;
    }
  }
  return w;
#else
  using P = frequency::NativePacket<T>;
  constexpr Size kLanes = P::width;
  // Only the last lane of the synthetic left packet participates. Replicate
  // via a local array so the kernel builds on both packet back ends.
  T edge[kLanes];
  std::fill_n(edge, kLanes, left);
  auto prev = P::load(edge);
  auto cur = vertical_packet(lo, mid, hi, 0, ya, yb);
  Size i = 0;
  for (; i + 2 * kLanes <= w; i += kLanes) {
    const auto next = vertical_packet(lo, mid, hi, i + kLanes, ya, yb);
    P::store(out + i, shift_three<T>(prev, cur, next, xa, xb));
    prev = cur;
    cur = next;
  }
  if (i + kLanes == w) {
    std::fill_n(edge, kLanes, right);
    P::store(out + i, shift_three<T>(prev, cur, P::load(edge), xa, xb));
    return w;
  }
  return i;
#endif
}
#undef PS_GAUSSIAN_SHIFT_INLINE
#undef PS_GAUSSIAN_SHIFT
#endif

template <class T>
void three_dense_yx(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                    const T* in, T* out, const Work* work) {
  const Size w = g.w, h = g.h;
  const auto left = g.map(-1, w), right = g.map(w, w);
  const T xa = ax.weights[0], xb = ax.weights[1], ya = ay.weights[0],
          yb = ay.weights[1];
  const T c = static_cast<T>(g.cval);
  admit(work, Wide(h) * (w + 4) * 6);
  for (Size y = 0; y < h; ++y) {
    cancelled(work);
    const auto lo = y ? static_cast<std::int64_t>(y - 1) : g.map(-1, h);
    const auto hi = y + 1 < h ? static_cast<std::int64_t>(y + 1) : g.map(h, h);
    const T* top = lo >= 0 ? in + lo * w : nullptr;
    const T* mid = in + y * w;
    const T* bot = hi >= 0 ? in + hi * w : nullptr;
    const auto v = [&](std::int64_t x) {
      if (x < 0)
        return c;
      return std::fma((top ? top[x] : c) + (bot ? bot[x] : c), yb, mid[x] * ya);
    };
    T* dst = out + y * w;
    Size x = 0;
#if PS_FRQ_PACKETS
#if defined(__x86_64__)
    const bool shift =
        __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
#else
    const bool shift = true;
#endif
    if (shift && top && bot)
      x = vertical_stream(top, mid, bot, dst, w, v(left), v(right), xa, xb, ya,
                          yb);
#endif
    if (x < w) {
      T prev = v(x ? static_cast<std::int64_t>(x - 1) : left), cur = v(x);
      for (; x < w; ++x) {
        const T next = v(x + 1 < w ? static_cast<std::int64_t>(x + 1) : right);
        dst[x] = std::fma(prev + next, xb, cur * xa);
        prev = cur;
        cur = next;
      }
    }
  }
  if (work)
    check((*work)(0));
}
}  // namespace ps::plugin_internal::filter::native_gaussian
