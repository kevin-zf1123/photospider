// Copyright 2026 Photospider contributors
#pragma once

#include <algorithm>
#include <cstring>

#include "05-filter/gaussian_fast_rows.hpp"

namespace ps::plugin_internal::filter::native_gaussian {
#if PS_FRQ_PACKETS
template <int Radius, bool Vertical, int Packets, class T>
PS_FRQ_VECTOR_TARGET void wide_span(const T* source, const T* const* rows,
                                    T* __restrict dest, Size n,
                                    const T* __restrict weights, Size radius) {
  using P = frequency::NativePacket<T>;
  using V = typename P::Register;
  const Size r = Radius ? Radius : radius;
  Size i = 0;
  for (; i + Packets * P::width <= n; i += Packets * P::width) {
    V sums[Packets];
#pragma unroll
    for (int q = 0; q < Packets; ++q) {
      sums[q] = P::scale(P::load(source + i + q * P::width), weights[0]);
    }
    Size j = 1;
#pragma clang loop unroll(disable)
    for (; j + 3 <= r; j += 4) {
#pragma unroll
      for (int s = 0; s < 4; ++s) {
        const T* lo = Vertical ? rows[r - j - s] + i : source + i - j - s;
        const T* hi = Vertical ? rows[r + j + s] + i : source + i + j + s;
        const auto w = weights[j + s];
#pragma unroll
        for (int q = 0; q < Packets; ++q) {
          const auto off = q * P::width;
          const auto pair = P::add(P::load(lo + off), P::load(hi + off));
          auto& acc = sums[q];
          acc = P::madd(acc, pair, w);
        }
      }
    }
    for (; j <= r; ++j) {
      const T* lo = Vertical ? rows[r - j] + i : source + i - j;
      const T* hi = Vertical ? rows[r + j] + i : source + i + j;
#pragma unroll
      for (int q = 0; q < Packets; ++q) {
        const auto off = q * P::width;
        sums[q] = P::madd(sums[q], P::add(P::load(lo + off), P::load(hi + off)),
                          weights[j]);
      }
    }
#pragma unroll
    for (int q = 0; q < Packets; ++q) {
      P::store(dest + i + q * P::width, sums[q]);
    }
  }
  if constexpr (Packets != 1) {
    if (i == n)
      return;
    const T* shifted[129];
    if constexpr (Vertical) {
      for (Size j = 0; j <= 2 * r; ++j)
        shifted[j] = rows[j] + i;
    }
    return wide_span<Radius, Vertical, 1>(
        source + i, Vertical ? shifted : nullptr, dest + i, n - i, weights, r);
  } else {
    for (; i < n; ++i) {
      T sum = source[i] * weights[0];
      for (Size j = 1; j <= r; ++j) {
        const auto lo = Vertical ? rows[r - j][i] : *(source + i - j);
        const auto hi = Vertical ? rows[r + j][i] : source[i + j];
        sum = std::fma(lo + hi, weights[j], sum);
      }
      dest[i] = sum;
    }
  }
}
template <bool Vertical, class T>
using WideSpan = void (*)(const T*, const T* const*, T*, Size, const T*, Size);
template <bool Vertical, class T>
WideSpan<Vertical, T> wide_select(Size r) {
  if (r == 16)
    return wide_span<16, Vertical, 8, T>;
  if (r == 32)
    return wide_span<32, Vertical, 8, T>;
  return wide_span<0, Vertical, 8, T>;
}
template <class T>
struct ShortKernels {
  DenseHorizontal<T> horizontal;
  DenseVertical<T> vertical;
};
template <class T>
ShortKernels<T> short_kernels(Size radius) {
  switch (radius) {
    case 9:
      return {horizontal_span<9, T>, vertical_group<9, 4, T>};
    case 10:
      return {horizontal_span<10, T>, vertical_group<10, 4, T>};
    case 11:
      return {horizontal_span<11, T>, vertical_group<11, 4, T>};
    case 12:
      return {horizontal_span<12, T>, vertical_group<12, 4, T>};
    default:
      return {nullptr, nullptr};
  }
}

template <class T>
bool dense_wide(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                const T* input, T* output, T* scratch, const Work* work) {
  const Size rx = ax.radius, ry = ay.radius, w = g.w, h = g.h;
  if (rx <= 8 || ry <= 8 || rx > 64 || ry > 64 || w < 128 || h < 8 ||
      !frequency::transform_packets_available())
    return false;
  const auto* wx = ax.weights.data();
  const auto* wy = ay.weights.data();
  const Size count = 2 * ry + 1;
  const Size cols = std::min<Size>(w, 256);
  const bool keep_plane = h < 64;
  const Size pitch =
      keep_plane ? cols : ((cols * sizeof(T) + 63) / 64 + 1) * (64 / sizeof(T));
  const auto horiz = wide_select<false, T>(rx), vert = wide_select<true, T>(ry);
  const auto short_horizontal =
      keep_plane ? short_kernels<T>(rx).horizontal : nullptr;
  const auto short_vertical =
      keep_plane ? short_kernels<T>(ry).vertical : nullptr;
  admit(work, Wide(h + 2 * ry) * w * (2 * rx + 1) + Wide(h) * w * (2 * ry + 1));
  auto* pad = scratch + (keep_plane ? h + 1 : count) * pitch;
  const T* ring[258];
  if (keep_plane) {
    // Keep each real row once, including when the support exceeds the image.
    auto* constant_row = scratch + h * pitch;
    std::fill_n(constant_row, cols, static_cast<T>(g.cval));
    for (Size j = 0; j < h + 2 * ry; ++j) {
      const auto y = edge_index(
          g, static_cast<std::int64_t>(j) - static_cast<std::int64_t>(ry), h);
      ring[j] = y < 0 ? constant_row : scratch + y * pitch;
    }
  } else {
    for (Size j = 0; j < count; ++j)
      ring[j] = ring[count + j] = scratch + j * pitch;
  }
  std::int64_t left[64], right[64];
  for (Size j = 0; j < rx; ++j) {
    left[j] = edge_index(
        g, static_cast<std::int64_t>(j) - static_cast<std::int64_t>(rx), w);
    right[j] = edge_index(g, static_cast<std::int64_t>(w + j), w);
  }
  for (Size x = 0; x < w; x += cols) {
    const Size n = std::min(cols, w - x);
    const Size lo = x < rx ? rx - x : 0;
    const Size hi = x + n + rx > w ? x + n + rx - w : 0;
    const auto filter_row = [&](std::int64_t y, T* dst) {
      cancelled(work);
      if (y < 0) {
        std::fill_n(dst, n, static_cast<T>(g.cval));
        return;
      }
      const auto* src = input + y * w;
      const T* center = src + x;
      if (lo || hi) {
        for (Size k = 0; k < lo; ++k) {
          const auto coord = left[rx - lo + k];
          pad[k] = coord < 0 ? static_cast<T>(g.cval) : src[coord];
        }
        const Size middle = n + 2 * rx - lo - hi;
        std::memcpy(pad + lo, src + (x + lo - rx), middle * sizeof(T));
        for (Size k = 0; k < hi; ++k) {
          const auto coord = right[k];
          pad[lo + middle + k] =
              coord < 0 ? static_cast<T>(g.cval) : src[coord];
        }
        center = pad + rx;
      }
      if (short_horizontal)
        short_horizontal(center, dst, n, wx);
      else
        horiz(center, nullptr, dst, n, wx, rx);
    };
    if (keep_plane) {
      for (Size y = 0; y < h; ++y)
        filter_row(y, scratch + y * pitch);
      Size y = 0;
      if (short_vertical) {
        auto* block = pad + cols + 2 * rx;
        for (; y + 4 <= h; y += 4) {
          cancelled(work);
          short_vertical(ring + y, block, n, wy);
          for (Size k = 0; k < 4; ++k)
            std::memcpy(output + (y + k) * w + x, block + k * n, n * sizeof(T));
        }
      }
      for (; y < h; ++y) {
        cancelled(work);
        vert(ring[y + ry], ring + y, output + y * w + x, n, wy, ry);
      }
      continue;
    }
    Size slot = 0;
    for (Size j = 0; j < h + 2 * ry; ++j) {
      const auto logical =
          static_cast<std::int64_t>(j) - static_cast<std::int64_t>(ry);
      const auto y = logical >= 0 && static_cast<Size>(logical) < h
                         ? logical
                         : edge_index(g, logical, h);
      filter_row(y, scratch + slot * pitch);
      if (++slot == count)
        slot = 0;
      if (j >= 2 * ry) {
        const auto** rows = ring + slot;
        vert(rows[ry], rows, output + (j - 2 * ry) * w + x, n, wy, ry);
      }
    }
  }
  if (work)
    check((*work)(0));
  return true;
}
#endif
}  // namespace ps::plugin_internal::filter::native_gaussian
