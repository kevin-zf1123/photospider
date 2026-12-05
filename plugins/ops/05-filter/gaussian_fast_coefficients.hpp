// Copyright 2026 Photospider contributors
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace ps::plugin_internal::filter::native_gaussian {
// Dividing the distance first avoids squaring a large or subnormal sigma.
inline double coefficient(double sigma, std::uint64_t distance) {
  if (!distance)
    return 1.0;
  const double scaled = static_cast<double>(distance) / sigma;
  return std::exp((-0.5 * scaled) * scaled);
}

// 'dst' points at the requested first element, even for a negative stride.
inline void fill_coefficients(double sigma, std::uint64_t radius,
                              std::uint64_t first, std::uint64_t count,
                              void* dst, std::int64_t byte_stride) {
  if (!count)
    return;
  auto* data = static_cast<unsigned char*>(dst);
  const auto write = [&](std::uint64_t index, double value) {
    const auto offset = static_cast<std::int64_t>(index - first) * byte_stride;
    std::memcpy(data + offset, &value, sizeof(value));
  };
  const auto last = first + count - 1;
  const auto distance = [radius](std::uint64_t i) {
    return i < radius ? radius - i : i - radius;
  };
  if (first >= radius || last <= radius) {
    for (auto i = first; i <= last; ++i)
      write(i, coefficient(sigma, distance(i)));
    return;
  }
  write(radius, 1.0);
  const auto left = radius - first, right = last - radius;
  const auto overlap = std::min(left, right);
  for (std::uint64_t d = 1; d <= overlap; ++d) {
    const auto tap = coefficient(sigma, d);
    write(radius - d, tap);
    write(radius + d, tap);
  }
  for (auto d = overlap + 1; d <= left; ++d)
    write(radius - d, coefficient(sigma, d));
  for (auto d = overlap + 1; d <= right; ++d)
    write(radius + d, coefficient(sigma, d));
}
}  // namespace ps::plugin_internal::filter::native_gaussian
