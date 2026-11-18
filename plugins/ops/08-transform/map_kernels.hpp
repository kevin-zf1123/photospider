// Copyright 2026 Photospider Authors
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>

#include "08-transform/geometry_exact.hpp"
#include "08-transform/kernels.hpp"
namespace ps::plugin_internal::transform {
inline std::array<double, 6> affine_matrix(double px, double py, double tx,
                                           double ty, double sx, double sy,
                                           double hx, double hy,
                                           double degrees) {
  constexpr double radians_per_degree = 0.017453292519943295769236907684886;
  const double reduced =
      std::abs(degrees) <= 180.0 ? degrees : std::remainder(degrees, 360.0);
  const double angle = reduced * radians_per_degree;
  const double cs = std::cos(angle), sn = std::sin(angle);
  std::array<double, 6> a{
      sx * (cs - sn * hy), sy * (cs * hx - sn * (1 + hy * hx)), 0,
      sx * (sn + cs * hy), sy * (sn * hx + cs * (1 + hy * hx)), 0};
  a[2] = tx + (1 - a[0]) * px - a[1] * py;
  a[5] = ty - a[3] * px + (1 - a[4]) * py;
  if (!std::all_of(a.begin(), a.end(),
                   [](double v) { return std::isfinite(v); }))
    arithmetic_failure();
  return a;
}
#if defined(__x86_64__) && defined(__clang__)
// Peel each component separately so every full AVX2 store is aligned even
// when the two planes start at different offsets within a vector.
__attribute__((target("avx2"))) inline void affine64_component_avx2(
    unsigned char* out, std::uint64_t width, double first, double scale,
    double row_offset, double translation) {
  const auto scalar = [&](std::uint64_t i) {
    const double value =
        (scale * (first + static_cast<double>(i)) + row_offset) + translation;
    std::memcpy(out + i * sizeof(double), &value, sizeof(value));
  };
  const auto head = ((-reinterpret_cast<std::uintptr_t>(out)) & 31) / 8;
  std::uint64_t x = 0;
  for (; x < std::min<std::uint64_t>(head, width); ++x)
    scalar(x);
  const auto start = first + static_cast<double>(x);
  auto centers = _mm256_setr_pd(start, start + 1., start + 2., start + 3.);
  const auto factor = _mm256_set1_pd(scale), row = _mm256_set1_pd(row_offset),
             bias = _mm256_set1_pd(translation);
  auto second = _mm256_add_pd(centers, _mm256_set1_pd(4.));
  for (; width - x >= 8; x += 8) {
    const auto v0 =
        _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(centers, factor), row), bias);
    const auto v1 =
        _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(second, factor), row), bias);
    _mm256_store_pd(reinterpret_cast<double*>(out + x * 8), v0);
    _mm256_store_pd(reinterpret_cast<double*>(out + (x + 4) * 8), v1);
    centers = _mm256_add_pd(centers, _mm256_set1_pd(8.));
    second = _mm256_add_pd(second, _mm256_set1_pd(8.));
  }
  if (width - x >= 4) {
    const auto v =
        _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(centers, factor), row), bias);
    _mm256_store_pd(reinterpret_cast<double*>(out + x * 8), v);
    x += 4;
  }
  for (; x < width; ++x)
    scalar(x);
}

template <bool Streaming, class T>
__attribute__((target("avx2"), always_inline)) inline void store_affine_four(
    unsigned char* out, __m256d values) {
  if constexpr (sizeof(T) == 8) {
    if constexpr (Streaming)
      _mm256_stream_pd(reinterpret_cast<double*>(out), values);
    else
      _mm256_storeu_pd(reinterpret_cast<double*>(out), values);
  } else {
    const auto packed = _mm256_cvtpd_ps(values);
    if constexpr (Streaming)
      _mm_stream_ps(reinterpret_cast<float*>(out), packed);
    else
      _mm_storeu_ps(reinterpret_cast<float*>(out), packed);
  }
}
template <bool Streaming, class T, class Poll>
__attribute__((target("avx2"))) void affine_coordinates_avx2(
    const std::array<double, 6>& a, std::int64_t origin_x,
    std::int64_t origin_y, std::uint64_t ox, std::uint64_t oy, std::uint64_t h,
    std::uint64_t w, Plane<T> dx, Plane<T> dy, Poll poll) {
  const double first =
      static_cast<double>(origin_x) + static_cast<double>(ox) + .5;
  const auto a0 = _mm256_set1_pd(a[0]), a2 = _mm256_set1_pd(a[2]),
             a3 = _mm256_set1_pd(a[3]), a5 = _mm256_set1_pd(a[5]);
  const bool separate =
      !Streaming && sizeof(T) == 8 && w >= 64 && h > 4095 / w &&
      h <= (1024 * 1024 / sizeof(T)) / w &&
      reinterpret_cast<std::uintptr_t>(dx.data) % sizeof(T) == 0 &&
      reinterpret_cast<std::uintptr_t>(dy.data) % sizeof(T) == 0 &&
      dx.row % static_cast<std::ptrdiff_t>(sizeof(T)) == 0 &&
      dy.row % static_cast<std::ptrdiff_t>(sizeof(T)) == 0 &&
      current_intel_core_type() == IntelCoreType::Performance;
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w);
    const double py =
        static_cast<double>(origin_y) + static_cast<double>(oy + y) + .5;
    const double by = a[1] * py, cy = a[4] * py;
    auto* outx = dx.data + static_cast<std::ptrdiff_t>(y) * dx.row;
    auto* outy = dy.data + static_cast<std::ptrdiff_t>(y) * dy.row;
    if (separate) {
      affine64_component_avx2(outx, w, first, a[0], by, a[2]);
      affine64_component_avx2(outy, w, first, a[3], cy, a[5]);
      continue;
    }
    const auto scalar = [&](std::uint64_t x) {
      const double center =
          static_cast<double>(origin_x) + static_cast<double>(ox + x) + .5;
      dx.put(y, x, static_cast<T>((a[0] * center + by) + a[2]));
      dy.put(y, x, static_cast<T>((a[3] * center + cy) + a[5]));
    };
    std::uint64_t x = 0, limit = w;
    if constexpr (Streaming) {
      const auto prefix = std::min<std::uint64_t>(
          w, ((-reinterpret_cast<std::uintptr_t>(outx)) & 63) / sizeof(T));
      for (; x < prefix; ++x)
        scalar(x);
      limit = w - (w - x) % (64 / sizeof(T));
    }
    const auto start = first + static_cast<double>(x);
    auto px = _mm256_set_pd(start + 3, start + 2, start + 1, start);
    for (; x + 4 <= limit;
         x += 4, px = _mm256_add_pd(px, _mm256_set1_pd(4.0))) {
      const auto qx = _mm256_add_pd(
          _mm256_add_pd(_mm256_mul_pd(px, a0), _mm256_set1_pd(by)), a2);
      const auto qy = _mm256_add_pd(
          _mm256_add_pd(_mm256_mul_pd(px, a3), _mm256_set1_pd(cy)), a5);
      store_affine_four<Streaming, T>(outx + x * sizeof(T), qx);
      store_affine_four<Streaming, T>(outy + x * sizeof(T), qy);
    }
    for (; x < w; ++x)
      scalar(x);
    // Publish completed cache lines before the next row can poll or return.
    if constexpr (Streaming)
      _mm_sfence();
  }
}
#endif
#if defined(__aarch64__)
template <bool ExactProduct>
inline void affine_component_row(unsigned char* out, std::uint64_t w,
                                 double first, double scale, double row_offset,
                                 double translation) {
  std::uint64_t x = 0;
  if ((reinterpret_cast<std::uintptr_t>(out) & 15) == 8 && w) {
    const double value = (scale * first + row_offset) + translation;
    std::memcpy(out, &value, sizeof(value));
    ++x;
  }
  // Align each component independently, including when odd row widths
  // put the two component planes at different offsets within a vector.
  const auto center = first + static_cast<double>(x);
  const double centers[] = {center, center + 1.0};
  const auto start = vld1q_f64(centers);
  auto p0 = start, p1 = vaddq_f64(start, vdupq_n_f64(2.0));
  auto p2 = vaddq_f64(start, vdupq_n_f64(4.0)),
       p3 = vaddq_f64(start, vdupq_n_f64(6.0));
  const auto row = vdupq_n_f64(row_offset), bias = vdupq_n_f64(translation);
  const auto transform = [&](float64x2_t px) {
    if constexpr (ExactProduct)
      return vaddq_f64(vfmaq_n_f64(row, px, scale), bias);
    else
      return vaddq_f64(vaddq_f64(vmulq_n_f64(px, scale), row), bias);
  };
  for (; w - x >= 8; x += 8) {
    auto* dst = reinterpret_cast<double*>(out + x * 8);
    vst1q_f64(dst, transform(p0));
    vst1q_f64(dst + 2, transform(p1));
    vst1q_f64(dst + 4, transform(p2));
    vst1q_f64(dst + 6, transform(p3));
    p0 = vaddq_f64(p0, vdupq_n_f64(8.0));
    p1 = vaddq_f64(p1, vdupq_n_f64(8.0));
    p2 = vaddq_f64(p2, vdupq_n_f64(8.0));
    p3 = vaddq_f64(p3, vdupq_n_f64(8.0));
  }
  for (; x < w; ++x) {
    const double value =
        (scale * (first + static_cast<double>(x)) + row_offset) + translation;
    std::memcpy(out + x * 8, &value, sizeof(value));
  }
}
#endif
template <class T, class Poll>
void affine_coordinates(const std::array<double, 6>& a, std::int64_t origin_x,
                        std::int64_t origin_y, std::uint64_t ox,
                        std::uint64_t oy, std::uint64_t h, std::uint64_t w,
                        Plane<T> dx, Plane<T> dy, Plane<std::uint8_t> mask,
                        bool validity, Poll poll, void* storage = nullptr,
                        bool direct_forward = false) {
  if (direct_forward ||
      exact_affine_needed(a, origin_x, origin_y, ox, oy, w, h)) {
    GeometryScratch local;
    auto* exact = storage ? new (storage) GeometryScratch : &local;
    if (direct_forward)
      exact_affine_determinant(a, exact);
    const auto point = [&](std::uint64_t x, std::uint64_t y) {
      const auto px = split_pixel_center(origin_x, x);
      const auto py = split_pixel_center(origin_y, y);
      std::array<T, 2> q{};
      for (unsigned c = 0; c < 2; ++c) {
        q[c] = static_cast<T>(exact_affine_value(a, px, py, c, direct_forward,
                                                 sizeof(T) == 4, exact, poll));
        finite_geometry(q[c]);
      }
      return q;
    };
    if (validity) {
      point(ox, oy);
      point(ox + w - 1, oy);
      point(ox, oy + h - 1);
      point(ox + w - 1, oy + h - 1);
    }
    for (std::uint64_t y = 0; y < h; ++y) {
      poll(w);
      for (std::uint64_t x = 0; x < w; ++x) {
        if (validity) {
          mask.put(y, x, 1);
        } else {
          const auto q = point(ox + x, oy + y);
          dx.put(y, x, q[0]);
          dy.put(y, x, q[1]);
        }
      }
    }
    return;
  }
  const double a0 = a[0], a1 = a[1], a2 = a[2], a3 = a[3], a4 = a[4], a5 = a[5];
  const auto point = [&](std::uint64_t x, std::uint64_t y) {
    const double px =
        static_cast<double>(origin_x) + static_cast<double>(x) + .5;
    const double py =
        static_cast<double>(origin_y) + static_cast<double>(y) + .5;
    const T qx = static_cast<T>((a0 * px + a1 * py) + a2),
            qy = static_cast<T>((a3 * px + a4 * py) + a5);
    finite_geometry(qx);
    finite_geometry(qy);
  };
  // Ordered affine arithmetic is monotone along each axis. Check the
  // representable corners once, then vectorize the complete interior.
  point(ox, oy);
  point(ox + w - 1, oy);
  point(ox, oy + h - 1);
  point(ox + w - 1, oy + h - 1);
  if (validity) {
    if (w && mask.column == 1 && mask.row == static_cast<std::ptrdiff_t>(w)) {
      const auto rows = std::max<std::uint64_t>(1, 262144 / w);
      for (std::uint64_t y = 0; y < h; y += rows) {
        const auto pixels = std::min(rows, h - y) * w;
        poll(pixels);
        std::memset(mask.data + y * w, 1, pixels);
      }
      return;
    }
    for (std::uint64_t y = 0; y < h; ++y) {
      poll(w);
      if (mask.column == 1) {
        std::memset(mask.data + static_cast<std::ptrdiff_t>(y) * mask.row, 1,
                    w);
      } else {
        for (std::uint64_t x = 0; x < w; ++x)
          mask.put(y, x, 1);
      }
    }
    return;
  }
#if defined(__x86_64__) && defined(__clang__)
  if (w >= 8 && dx.column == sizeof(T) && dy.column == sizeof(T) &&
      __builtin_cpu_supports("avx2")) {
    // A common low address and row-pitch remainder let both component
    // planes write complete cache lines with the same scalar prefix.
    const auto addresses = reinterpret_cast<std::uintptr_t>(dx.data) ^
                           reinterpret_cast<std::uintptr_t>(dy.data);
    const auto pitches = static_cast<std::uintptr_t>(dx.row) ^
                         static_cast<std::uintptr_t>(dy.row);
    if (w * sizeof(T) >= 1024 && h > (4 * 1024 * 1024 - 1) / (w * sizeof(T)) &&
        ((addresses | pitches) & 63) == 0 &&
        reinterpret_cast<std::uintptr_t>(dx.data) % sizeof(T) == 0 &&
        dx.row % static_cast<std::ptrdiff_t>(sizeof(T)) == 0) {
      affine_coordinates_avx2<true>(a, origin_x, origin_y, ox, oy, h, w, dx, dy,
                                    poll);
    } else {
      affine_coordinates_avx2<false>(a, origin_x, origin_y, ox, oy, h, w, dx,
                                     dy, poll);
    }
    return;
  }
#endif
#if defined(__aarch64__)
  if constexpr (sizeof(T) == 8) {
    if (w >= 16 && dx.column == 8 && dy.column == 8) {
      // The ordinary coordinate path bounds both half-integer centers and
      // coefficients. Multiplying by zero or a power of two is exact in
      // binary64 throughout this interval. Only this product may fuse
      // with the already rounded row offset.
      const auto power = [](double coefficient) {
        return (geometry_raw_bits(coefficient) & UINT64_C(0xfffffffffffff)) ==
               0;
      };
      const bool exact = power(a0) && power(a3);
      const double first =
          static_cast<double>(origin_x) + static_cast<double>(ox) + .5;
      const auto run = [&](auto products) {
        for (std::uint64_t y = 0; y < h; ++y) {
          poll(w);
          const double py =
              static_cast<double>(origin_y) + static_cast<double>(oy + y) + .5;
          affine_component_row<decltype(products)::value>(
              dx.data + static_cast<std::ptrdiff_t>(y) * dx.row, w, first, a0,
              a1 * py, a2);
          affine_component_row<decltype(products)::value>(
              dy.data + static_cast<std::ptrdiff_t>(y) * dy.row, w, first, a3,
              a4 * py, a5);
        }
      };
      if (exact)
        run(std::true_type{});
      else
        run(std::false_type{});
      return;
    }
  }
#endif
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w);
    const double py =
        static_cast<double>(origin_y) + static_cast<double>(oy + y) + .5;
    const double by = a1 * py, cy = a4 * py;
    std::uint64_t x = 0;
#if defined(__aarch64__)
    if (dx.column == sizeof(T) && dy.column == sizeof(T)) {
      auto* outx = dx.data + static_cast<std::ptrdiff_t>(y) * dx.row;
      auto* outy = dy.data + static_cast<std::ptrdiff_t>(y) * dy.row;
      const double first =
          static_cast<double>(origin_x) + static_cast<double>(ox) + .5;
      const double centers[2] = {first, first + 1};
      auto px = vld1q_f64(centers);
      for (; x + 2 <= w; x += 2, px = vaddq_f64(px, vdupq_n_f64(2.0))) {
        const auto qx = vaddq_f64(
            vaddq_f64(vmulq_f64(px, vdupq_n_f64(a0)), vdupq_n_f64(by)),
            vdupq_n_f64(a2));
        const auto qy = vaddq_f64(
            vaddq_f64(vmulq_f64(px, vdupq_n_f64(a3)), vdupq_n_f64(cy)),
            vdupq_n_f64(a5));
        if constexpr (sizeof(T) == 8) {
          vst1q_f64(reinterpret_cast<double*>(outx + x * sizeof(T)), qx);
          vst1q_f64(reinterpret_cast<double*>(outy + x * sizeof(T)), qy);
        } else {
          const auto fx = vcvt_f32_f64(qx), fy = vcvt_f32_f64(qy);
          vst1_f32(reinterpret_cast<float*>(outx + x * sizeof(T)), fx);
          vst1_f32(reinterpret_cast<float*>(outy + x * sizeof(T)), fy);
        }
      }
    }
#elif defined(__SSE2__)
    if (dx.column == sizeof(T) && dy.column == sizeof(T)) {
      auto* outx = dx.data + static_cast<std::ptrdiff_t>(y) * dx.row;
      auto* outy = dy.data + static_cast<std::ptrdiff_t>(y) * dy.row;
      const double first =
          static_cast<double>(origin_x) + static_cast<double>(ox) + .5;
      auto px = _mm_set_pd(first + 1, first);
      for (; x + 2 <= w; x += 2, px = _mm_add_pd(px, _mm_set1_pd(2.0))) {
        const auto qx = _mm_add_pd(
            _mm_add_pd(_mm_mul_pd(px, _mm_set1_pd(a0)), _mm_set1_pd(by)),
            _mm_set1_pd(a2));
        const auto qy = _mm_add_pd(
            _mm_add_pd(_mm_mul_pd(px, _mm_set1_pd(a3)), _mm_set1_pd(cy)),
            _mm_set1_pd(a5));
        if constexpr (sizeof(T) == 8) {
          _mm_storeu_pd(reinterpret_cast<double*>(outx + x * sizeof(T)), qx);
          _mm_storeu_pd(reinterpret_cast<double*>(outy + x * sizeof(T)), qy);
        } else {
          _mm_storel_epi64(reinterpret_cast<__m128i*>(outx + x * sizeof(T)),
                           _mm_castps_si128(_mm_cvtpd_ps(qx)));
          _mm_storel_epi64(reinterpret_cast<__m128i*>(outy + x * sizeof(T)),
                           _mm_castps_si128(_mm_cvtpd_ps(qy)));
        }
      }
    }
#endif
    for (; x < w; ++x) {
      const double px =
          static_cast<double>(origin_x) + static_cast<double>(ox + x) + .5;
      const T qx = static_cast<T>((a0 * px + by) + a2),
              qy = static_cast<T>((a3 * px + cy) + a5);
      dx.put(y, x, qx);
      dy.put(y, x, qy);
    }
  }
}
template <class T, class Poll>
void reformat_coordinates(const ReformatGeometry& geometry, std::uint64_t ox,
                          std::uint64_t oy, std::uint64_t h, std::uint64_t w,
                          Plane<T> dx, Plane<T> dy, Plane<std::uint8_t> mask,
                          bool validity, GeometryScratch* scratch,
                          double* columns, Poll poll) {
  const auto first = std::clamp(geometry.x.first_valid, ox, ox + w) - ox;
  const auto past = std::clamp(geometry.x.past_valid, ox, ox + w) - ox;
  if (first < past) {
    finite_geometry(
        geometry.x.coordinate<T>(ox + first, &scratch->ratio, poll));
    finite_geometry(
        geometry.x.coordinate<T>(ox + past - 1, &scratch->ratio, poll));
  }
  if (!validity) {
    for (auto begin = first; begin < past;) {
      const auto end = std::min(past, begin + 256);
      poll(end - begin);
      for (auto x = begin; x < end; ++x)
        columns[x] = geometry.x.coordinate<T>(ox + x, &scratch->ratio, poll);
      begin = end;
    }
  }
  const unsigned char* valid_x_row = nullptr;
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w);
    const bool vy =
        oy + y >= geometry.y.first_valid && oy + y < geometry.y.past_valid;
    T qy{};
    if (vy && first < past) {
      qy = geometry.y.coordinate<T>(oy + y, &scratch->ratio, poll);
      finite_geometry(qy);
    }
    if (validity && mask.column == 1) {
      auto* row = mask.data + static_cast<std::ptrdiff_t>(y) * mask.row;
      std::memset(row, 0, w);
      if (vy)
        std::memset(row + first, 1, past - first);
      continue;
    }
    if (!validity && dx.column == sizeof(T) && dy.column == sizeof(T)) {
      auto* out_x = dx.data + static_cast<std::ptrdiff_t>(y) * dx.row;
      auto* out_y = dy.data + static_cast<std::ptrdiff_t>(y) * dy.row;
      if (!vy || first == past) {
        std::memset(out_x, 0, w * sizeof(T));
        std::memset(out_y, 0, w * sizeof(T));
        continue;
      }
      // Every valid scanline has the same rounded x coordinates.
      if (valid_x_row) {
        std::memcpy(out_x, valid_x_row, w * sizeof(T));
      } else {
        std::memset(out_x, 0, first * sizeof(T));
        if constexpr (sizeof(T) == sizeof(double)) {
          std::memcpy(out_x + first * sizeof(T), columns + first,
                      (past - first) * sizeof(T));
        } else {
          for (auto x = first; x < past; ++x) {
            const auto value = static_cast<T>(columns[x]);
            std::memcpy(out_x + x * sizeof(T), &value, sizeof(T));
          }
        }
        std::memset(out_x + past * sizeof(T), 0, (w - past) * sizeof(T));
        valid_x_row = out_x;
      }
      std::memset(out_y, 0, first * sizeof(T));
      for (auto x = first; x < past; ++x)
        std::memcpy(out_y + x * sizeof(T), &qy, sizeof(T));
      std::memset(out_y + past * sizeof(T), 0, (w - past) * sizeof(T));
      continue;
    }
    for (std::uint64_t x = 0; x < w; ++x) {
      const bool valid = vy && x >= first && x < past;
      if (validity) {
        mask.put(y, x, valid);
      } else {
        dx.put(y, x, valid ? static_cast<T>(columns[x]) : T{});
        dy.put(y, x, valid ? qy : T{});
      }
    }
  }
}
}  // namespace ps::plugin_internal::transform
