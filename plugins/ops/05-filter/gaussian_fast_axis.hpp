// Copyright 2026 Photospider contributors
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "05-filter/common.hpp"
#include "05-filter/frequency_native_simd.hpp"
#include "05-filter/gaussian_fast_block_matrix.hpp"
#include "05-filter/gaussian_fast_coefficients.hpp"

namespace ps::plugin_internal::filter::native_gaussian {
using Size = std::uint64_t;
using Wide = unsigned __int128;

inline void cancelled(const Work* work) {
  if (work) {
    const auto& token = work->invocation.cancellation;
    if (token.is_cancelled && token.is_cancelled(token.context))
      throw Status{ErrorCode::Cancelled, {}, FailureReason::Cancelled};
  }
}

inline void admit(const Work* work, Wide cost) {
  if (!work)
    return;
  if (cost > std::numeric_limits<Size>::max())
    check(work->fail(ErrorCode::ResourceExhausted, FailureReason::WorkLimit));
  check((*work)(static_cast<Size>(cost)));
}

// Cache only bounded static tables. Large tables use declared invocation
// scratch.
template <class T>
struct Axis {
  double sigma;
  Size radius;
  std::vector<T> weights;
  Axis(double s, Size r) : sigma(s), radius(r) {
    // exp(-40^2/2) is below half the smallest binary64 subnormal.
    if (s < static_cast<double>(r) / 40)
      radius = std::min(r, static_cast<Size>(std::ceil(40 * s)));
    if (radius <= 256) {
      weights.resize(radius + 1);
      fill(weights.data(), nullptr);
      while (radius && weights[radius] == 0)
        --radius;
      weights.resize(radius + 1);
    }
  }
  void fill(T* target, const Work* work) const {
    admit(work, 2 * Wide(radius + 1));
    double sum = 1;
    target[0] = T(1);
    for (Size i = 1; i <= radius; ++i) {
      if ((i & 511) == 0)
        cancelled(work);
      target[i] = static_cast<T>(coefficient(sigma, i));
      sum += 2 * static_cast<double>(target[i]);
    }
    for (Size i = 0; i <= radius; ++i) {
      if ((i & 511) == 0)
        cancelled(work);
      target[i] = static_cast<T>(static_cast<double>(target[i]) / sum);
    }
  }
  Size storage() const { return weights.empty() ? radius + 1 : 0; }
  const T* materialize(T* scratch, const Work* work) const {
    if (!weights.empty())
      return weights.data();
    fill(scratch, work);
    return scratch;
  }
};

// Keep a strip of horizontal results near the vertical pass. The extra rows
// amortize moving the trailing halo when a strip's contiguous buffer fills.
constexpr Size kColumns = 256;
constexpr Size kRows = 64;

#if PS_FRQ_PACKETS
template <class T>
Size dense_vertical_lines(Size width, Size height, Size radius) {
#if defined(__x86_64__)
  if constexpr (sizeof(T) == sizeof(float))
    return 4;
#endif
  return radius == 8 && width >= 128 && height >= 128 ? 8 : 4;
}
#endif

template <class T>
Size scratch_bytes(const Geometry& g, Size width, Size height, const Axis<T>& x,
                   const Axis<T>& y) {
  const Size columns = std::min(width, kColumns);
  if (x.radius == 0 && y.radius == 0)
    return columns * sizeof(T);
  const Size rows = std::min(height, kRows);
  Wide samples = x.storage() + y.storage() + 2 * Wide(x.radius) + columns +
                 (rows + 2 * Wide(y.radius)) * columns + columns;
#ifdef PS_GAUSSIAN_BLOCK_MATRIX
  samples = std::max(samples, Wide(block_matrix::scratch_samples(
                                  g.w, g.h, x.radius, y.radius)));
#endif
#if PS_FRQ_PACKETS
  const bool full_plane = g.dims.size() == 2 && g.ya == 0 && g.xa == 1 &&
                          width == g.w && height == g.h;
  if (full_plane && width >= 128 && height >= 8 && x.radius > 8 &&
      y.radius > 8 && x.radius <= 64 && y.radius <= 64) {
    const Size cols = std::min<Size>(width, 256);
    const Size pitch = ((cols * sizeof(T) + 63) / 64 + 1) * (64 / sizeof(T));
    samples = std::max(samples,
                       Wide(pitch) * (2 * y.radius + 1) + cols + 2 * x.radius);
  }

  if (full_plane && width <= 64 && height <= 64 && x.radius <= 8 &&
      y.radius <= 8) {
    constexpr Size lanes = frequency::NativePacket<T>::width;
    const Size pitch = (width + lanes - 1) / lanes * lanes;
    samples = std::max(samples, Wide(height + 2) * pitch + 2 * x.radius);
  }
  if (full_plane && width >= 32 && width <= 8192 && height >= 4 &&
      x.radius >= 1 && x.radius <= 8 && y.radius >= 1 && y.radius <= 8) {
    const Size pitch = ((width * sizeof(T) + 63) / 64 + 1) * (64 / sizeof(T));
    samples = std::max(
        samples, Wide(pitch) * (2 * y.radius + dense_vertical_lines<T>(
                                                   width, height, y.radius)));
  }
#endif
  if (x.radius == 1 && y.radius == 1)
    samples = std::max(samples, Wide(4) * (columns + 2));
  return bytes(samples * sizeof(T));
}

// Common finite-image extensions have a direct mapping through the first
// reflection. Wider supports and repeated periods use the general mapping.
inline std::int64_t edge_index(const Geometry& g, std::int64_t i, Size length) {
  const auto n = static_cast<std::int64_t>(length);
  if (i >= 0 && i < n)
    return i;
  if (g.boundary == Boundary::Constant)
    return -1;
  if (n == 1)
    return 0;
  if (g.boundary == Boundary::Clamp)
    return i < 0 ? 0 : n - 1;
  if (i > -n && i < 2 * n - 1) {
    if (g.boundary == Boundary::Wrap)
      return i < 0 ? i + n : i - n;
    if (g.boundary == Boundary::Half)
      return i < 0 ? -1 - i : 2 * n - 1 - i;
    return i < 0 ? -i : 2 * n - 2 - i;
  }
  return g.map(i, length);
}

}  // namespace ps::plugin_internal::filter::native_gaussian
