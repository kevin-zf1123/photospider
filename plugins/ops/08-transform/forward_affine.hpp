// Copyright 2026 Photospider Authors
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>

#include "08-transform/map_kernels.hpp"
#include "common/numeric_common.hpp"

namespace ps::plugin_internal::transform::affine_detail {
// Used only within the normal binary64 exponent range established below.
inline double binary_unit(int exponent) {
  return generation::number(static_cast<std::uint64_t>(exponent + 1023) << 52);
}
inline int binary_exponent(double normal) {
  return static_cast<int>((geometry_raw_bits(normal) >> 52) & 2047) - 1023;
}
// With ordinary exponents all intermediate products below are normal or zero.
// The precision bound certifies that every numerator on the tile's dyadic
// lattice is exact, including its additions in either order.
inline int unit_exponent(double v) {
  if (v == 0)
    return 1024;
  const auto parts = geometry_parts(v);
  return parts.exponent + __builtin_ctzll(parts.significand);
}
inline bool exact_difference(double a, double b, double difference) {
  const double virtual_b = a - difference;
  return ((a - (difference + virtual_b)) + (virtual_b - b)) == 0;
}
struct ForwardAxis {
  double x, y, bias, magnitude;
  bool exact;
  ForwardAxis(double sx, double sy, double px, double py, bool exact_center,
              std::uint64_t w, std::uint64_t h)
      : x(sx), y(sy) {
    const double a = x * px, b = y * py;
    bias = a + b;
    magnitude =
        std::abs(x) * (std::abs(px) + w) + std::abs(y) * (std::abs(py) + h);
    const int unit =
        std::min({unit_exponent(x), unit_exponent(y), unit_exponent(bias)});
    exact = exact_center && std::fma(x, px, -a) == 0 &&
            std::fma(y, py, -b) == 0 && exact_difference(a, -b, bias) &&
            magnitude <= binary_unit(std::min(1023, unit + 52));
  }
};

using numeric_internal::Split;
using numeric_internal::two_sum;

inline Split product(double a, double b) {
  const double high = a * b;
  return {high, std::fma(a, b, -high)};
}
inline Split times(Split a, double b) {
  const auto p = product(a.high, b);
  return two_sum(p.high, p.low + a.low * b);
}
inline Split plus(Split a, Split b) {
  const auto s = two_sum(a.high, b.high);
  return two_sum(s.high, s.low + (a.low + b.low));
}
inline Split quotient(Split n, Split d) {
  const double q = n.high / d.high;
  const auto rem = plus(n, times(d, -q));
  return two_sum(q, (rem.high + rem.low) / d.high);
}
// Each high coefficient is an integer multiple of unit, each low coefficient
// of fine. Both affine sums fit in 53 bits on their grids, so horizontal
// increments and row translations are exact in either evaluation order.
struct CoordinateGrid {
  double unit, fine, min_abs, phase_scale, error;
  CoordinateGrid(double magnitude, double condition, bool narrow,
                 std::uint64_t w, std::uint64_t h) {
    const int e = binary_exponent(magnitude);
    unit = binary_unit(e - 51);
    fine = binary_unit(e - 51 +
                       binary_exponent(static_cast<double>(w + h + 4)) - 52);
    const int span = narrow ? 9 : 16;
    min_abs = binary_unit(e - span);
    phase_scale = binary_unit((narrow ? 25 : 54) + span - e);
    const double eps = std::numeric_limits<double>::epsilon();
    error = 512 * eps * eps * (1 + condition) * (1 + condition) * magnitude +
            8 * fine;
  }
  static double snap(double value, double unit) {
    const double scaled = value / unit;
    const double magic = std::copysign(0x1p52, scaled);
    return ((scaled + magic) - magic) * unit;
  }
  Split split(Split v, std::uint64_t span) {
    const double hi = snap(v.high, unit);
    const auto residual = two_sum(v.high - hi, v.low);
    const double lo = snap(residual.high, fine);
    error += 1.000000000000001 * span *
             (std::abs(residual.high - lo) + std::abs(residual.low));
    return {hi, lo};
  }
};
// Truncate the reciprocal into two short significands. Multiplication by any
// numerator on this tile is then exact in each part. A rational quotient with
// odd denominator m is separated from every binary64 midpoint by >=0.5ulp/m
// (an exactly dyadic quotient is representable). The relative truncation
// error of the two parts is < 4*2^(-2*bits).
inline bool compact_reciprocal(const ForwardAxis& axis, double det,
                               double reciprocal, std::uint64_t odd,
                               bool narrow, Split* result) {
  const int unit = std::min(
      {unit_exponent(axis.x), unit_exponent(axis.y), unit_exponent(axis.bias)});
  const int numerator_bits =
      std::max(1, binary_exponent(axis.magnitude) - unit + 1);
  const int bits = 52 - numerator_bits;
  if (bits <= 0 || (narrow && odd >= (UINT64_C(1) << 25)))
    return false;
  const double coarse = binary_unit(binary_exponent(reciprocal) - bits + 1);
  const double high = CoordinateGrid::snap(reciprocal, coarse);
  const double residual = std::fma(-det, high, 1.);
  if (residual == 0) {
    *result = {high, 0};
    return true;
  }
  if (2 * bits <= 58 + binary_exponent(static_cast<double>(odd)))
    return false;
  const double low = residual / det;
  *result = {high, CoordinateGrid::snap(
                       low, binary_unit(binary_exponent(low) - bits + 1))};
  return true;
}
// A binary rounding midpoint in any binade above min_abs is a multiple
// of 1/phase_scale. Index the columns by fractional part on this grid.
// Only the row's matching buckets can contain an ambiguous rounding.
struct RoundingBuckets {
  std::array<std::uint32_t, 512> heads;
  std::uint32_t* next;
  unsigned shift = 55;
  std::uint64_t step, radius;
  static std::uint64_t phase(double v) {
    if (std::abs(v) >= 0x1p52)
      return 0;
    const double magic = std::copysign(0x1p52, v);
    const double f = v - ((v + magic) - magic);
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(f * 0x1p62)) *
           4;
  }
  static std::uint64_t key(Split v, double scale) {
    return phase(v.high * scale) + phase(v.low * scale);
  }
  void prepare(std::uint64_t delta, std::uint64_t w, std::uint64_t h,
               double band, void* links) {
    step = delta;
    next = static_cast<std::uint32_t*>(links);
    radius = band >= .125 || w >= UINT32_MAX / 2
                 ? UINT64_MAX
                 : static_cast<std::uint64_t>(std::ceil(band * 0x1p64)) +
                       8 * (w + h + 1);
    if (radius == UINT64_MAX)
      return;
    // Expand each column's interval once; query rows by one bucket lookup.
    // The chosen bin is wider than 2*radius, so each column has <=2 links.
    shift = std::max(55u, 65u - static_cast<unsigned>(__builtin_clzll(radius)));
    if (shift >= 64) {
      radius = UINT64_MAX;
      return;
    }
    const auto count = UINT64_C(1) << (64 - shift);
    std::fill_n(heads.begin(), count, UINT32_MAX);
    std::uint64_t pos = 0;
    const auto insert = [&](std::uint64_t b, std::uint32_t link) {
      next[link] = heads[b];
      heads[b] = link;
    };
    for (std::uint32_t x = 0; x < w; ++x, pos -= step) {
      const auto first = (pos - radius) >> shift,
                 last = (pos + radius) >> shift;
      insert(first, 2 * x);
      if (last != first)
        insert(last, 2 * x + 1);
    }
  }
  template <class Visit, class Poll>
  void visit(std::uint64_t key, std::uint64_t w, Visit visit, Poll poll) const {
    if (radius == UINT64_MAX) {
      poll(w);
      for (std::uint64_t x = 0; x < w; ++x)
        visit(x);
      return;
    }
    unsigned batch = 0;
    for (auto i = heads[key >> shift]; i != UINT32_MAX; i = next[i]) {
      if (++batch == 64) {
        poll(64);
        batch = 0;
      }
      const auto x = i / 2;
      if (key + x * step + radius <= 2 * radius)
        visit(x);
    }
  }
};
struct ForwardPlane {
  Split x, y, bias;
  Split row(std::uint64_t i) const {
    return {bias.high + y.high * static_cast<std::int64_t>(i),
            bias.low + y.low * static_cast<std::int64_t>(i)};
  }
  Split point(Split start, std::uint64_t i) const {
    return {start.high + x.high * static_cast<std::int64_t>(i),
            start.low + x.low * static_cast<std::int64_t>(i)};
  }
};

#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
template <class T>
#if defined(__x86_64__)
__attribute__((target("avx2")))
#endif
static void forward_vectors(Plane<T> dst, std::uint64_t first,
                            std::uint64_t rows, std::uint64_t w,
                            const ForwardPlane& plane) {
  using D = double __attribute__((vector_size(32)));
  using F = float __attribute__((vector_size(16)));
  auto* out = dst.data + static_cast<std::ptrdiff_t>(first) * dst.row;
  const auto addr = reinterpret_cast<std::uintptr_t>(out);
  const auto head = (dst.row % 32 == 0 && addr % sizeof(T) == 0)
                        ? std::min<std::uint64_t>(w, ((-addr) & 31) / sizeof(T))
                        : 0;
  constexpr unsigned groups = 2;
  const D index = D{0, 1, 2, 3} + static_cast<double>(head);
  D xh[groups], xl[groups];
  for (unsigned i = 0; i < groups; ++i) {
    const D lanes = index + static_cast<double>(4 * i);
    xh[i] = lanes * plane.x.high;
    xl[i] = lanes * plane.x.low;
  }
  const D dh = D{} + (4 * groups) * plane.x.high,
          dl = D{} + (4 * groups) * plane.x.low;
  for (std::uint64_t k = 0; k < rows; ++k, out += dst.row) {
    const auto row = plane.row(first + k);
    const auto scalar = [&](std::uint64_t i) {
      const auto q = plane.point(row, i);
      const T value = static_cast<T>(q.high + q.low);
      std::memcpy(out + i * sizeof(T), &value, sizeof(value));
    };
    const auto edge = [&](std::uint64_t x) {
      const D at =
          D{0, 1, 2, 3} + static_cast<double>(static_cast<std::int64_t>(x));
      const D q = (at * plane.x.high + row.high) + (at * plane.x.low + row.low);
      if constexpr (sizeof(T) == 8) {
        std::memcpy(out + x * sizeof(T), &q, sizeof(q));
      } else {
        const F f = __builtin_convertvector(q, F);
        std::memcpy(out + x * sizeof(T), &f, sizeof(f));
      }
    };
    if (w < 4) {
      for (std::uint64_t x = 0; x < w; ++x)
        scalar(x);
      continue;
    }
    if (head) {
      edge(0);
      if (head > 4)
        edge(std::min<std::uint64_t>(4, w - 4));
    }
    std::uint64_t x = head;
    D high[groups], low[groups];
    for (unsigned i = 0; i < groups; ++i) {
      high[i] = xh[i] + row.high;
      low[i] = xl[i] + row.low;
    }
    for (; x + 4 * groups <= w; x += 4 * groups) {
#if defined(__aarch64__)
      if (w - x > 64 + 64 / sizeof(T)) {
        __builtin_prefetch(out + (x + 64) * sizeof(T), 1, 3);
        __builtin_prefetch(out + (x + 64) * sizeof(T) + 64, 1, 3);
      }
#endif
      const D q0 = high[0] + low[0], q1 = high[1] + low[1];
      if constexpr (sizeof(T) == 8) {
        std::memcpy(out + x * sizeof(T), &q0, sizeof(q0));
        std::memcpy(out + (x + 4) * sizeof(T), &q1, sizeof(q1));
      } else {
        const F a = __builtin_convertvector(q0, F),
                b = __builtin_convertvector(q1, F);
        const auto packed =
            __builtin_shufflevector(a, b, 0, 1, 2, 3, 4, 5, 6, 7);
        std::memcpy(out + x * sizeof(T), &packed, sizeof(packed));
      }
      for (unsigned i = 0; i < groups; ++i) {
        high[i] += dh;
        low[i] += dl;
      }
    }
    for (unsigned i = 0; x + 4 <= w; x += 4, ++i) {
      const D q = high[i] + low[i];
      if constexpr (sizeof(T) == 8) {
        std::memcpy(out + x * sizeof(T), &q, sizeof(q));
      } else {
        const F f = __builtin_convertvector(q, F);
        std::memcpy(out + x * sizeof(T), &f, sizeof(f));
      }
    }
    if (x < w)
      edge(w - 4);
  }
}
#endif
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2"))) inline void narrow_eight(float* dst,
                                                         const double* columns,
                                                         __m256d row) {
  const auto a = _mm256_cvtpd_ps(_mm256_add_pd(_mm256_loadu_pd(columns), row));
  const auto b =
      _mm256_cvtpd_ps(_mm256_add_pd(_mm256_loadu_pd(columns + 4), row));
  _mm256_storeu_ps(dst, _mm256_insertf128_ps(_mm256_castps128_ps256(a), b, 1));
}
#endif
// Round each one-dimensional contribution onto the same binary64 lattice.
// Column plus row is then exact; the packed conversion is the only rounding
// in the image loop. The midpoint check includes both quantization errors.
template <class Poll>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
static void narrow_columns(Plane<float> out, std::uint64_t h, std::uint64_t w,
                           const ForwardPlane& p, double unit, double* columns,
                           Poll poll) {
  const double scale = 1 / unit;
  const auto snap = [&](Split v) {
    const double value = (v.high + v.low) * scale;
    return std::nearbyint(value) * unit;
  };
  poll(w);
  for (std::uint64_t x = 0; x < w; ++x)
    columns[x] = snap(p.point({0, 0}, x));
#if defined(__x86_64__) && defined(__clang__)
  if (out.column == sizeof(float) && w >= 8) {
    const auto batch = std::max<std::uint64_t>(1, 16384 / w);
    for (std::uint64_t block = 0; block < h; block += batch) {
      const auto n = std::min(batch, h - block);
      poll(n * w);
      for (std::uint64_t y = block; y < block + n; ++y) {
        auto* dst = out.data + static_cast<std::ptrdiff_t>(y) * out.row;
        const auto addr = reinterpret_cast<std::uintptr_t>(dst);
        const auto head = addr % 4 == 0 ? ((-addr) & 31) / 4 : 0;
        const auto row = _mm256_set1_pd(snap(p.row(y)));
        if (head)
          narrow_eight(reinterpret_cast<float*>(dst), columns, row);
        std::uint64_t x = head;
        for (; x + 8 <= w; x += 8)
          narrow_eight(reinterpret_cast<float*>(dst) + x, columns + x, row);
        if (x < w)
          narrow_eight(reinterpret_cast<float*>(dst) + w - 8, columns + w - 8,
                       row);
      }
    }
    return;
  }
#endif
  for (std::uint64_t block = 0; block < h; block += 4) {
    const auto count = std::min<std::uint64_t>(4, h - block);
    poll(count * w);
    double rows[4];
    for (unsigned i = 0; i < count; ++i)
      rows[i] = snap(p.row(block + i));
    std::uint64_t x = 0;
#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
    if (out.column == sizeof(float)) {
      using D = double __attribute__((vector_size(32)));
      using F = float __attribute__((vector_size(16)));
      for (; x + 8 <= w; x += 8) {
        D x0, x1;
        std::memcpy(&x0, columns + x, sizeof(D));
        std::memcpy(&x1, columns + x + 4, sizeof(D));
        for (unsigned i = 0; i < count; ++i) {
          const F a = __builtin_convertvector(x0 + rows[i], F),
                  b = __builtin_convertvector(x1 + rows[i], F);
          const auto packed =
              __builtin_shufflevector(a, b, 0, 1, 2, 3, 4, 5, 6, 7);
          std::memcpy(out.data +
                          static_cast<std::ptrdiff_t>(block + i) * out.row +
                          x * sizeof(float),
                      &packed, sizeof(packed));
        }
      }
    }
#endif
    for (; x < w; ++x)
      for (unsigned i = 0; i < count; ++i)
        out.put(block + i, x, static_cast<float>(columns[x] + rows[i]));
  }
}
template <class T, class Poll>
void write_forward(Plane<T> dst, std::uint64_t h, std::uint64_t w,
                   const ForwardPlane& plane, Poll poll) {
  const auto batch = std::max<std::uint64_t>(1, 16384 / w);
  for (std::uint64_t y = 0; y < h; y += batch) {
    const auto rows = std::min(batch, h - y);
    poll(rows * w);
#if defined(__clang__) && (defined(__x86_64__) || defined(__aarch64__))
    if (dst.column == sizeof(T)
#if defined(__x86_64__)
        && __builtin_cpu_supports("avx2")
#endif
    ) {
      forward_vectors(dst, y, rows, w, plane);
      continue;
    }
#endif
    for (std::uint64_t k = 0; k < rows; ++k) {
      const auto row = plane.row(y + k);
      for (std::uint64_t x = 0; x < w; ++x) {
        const auto q = plane.point(row, x);
        dst.put(y + k, x, static_cast<T>(q.high + q.low));
      }
    }
  }
}
template <class Poll>
void fill_affine_mask(Plane<std::uint8_t> mask, std::uint64_t h,
                      std::uint64_t w, Poll poll) {
  if (mask.column == 1 && mask.row == static_cast<std::ptrdiff_t>(w)) {
    const auto chunk = std::max<std::uint64_t>(1, 262144 / w);
    for (std::uint64_t y = 0; y < h; y += chunk) {
      const auto n = std::min(chunk, h - y) * w;
      poll(n);
      std::memset(mask.data + y * w, 1, n);
    }
    return;
  }
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w);
    if (mask.column == 1) {
      std::memset(mask.data + static_cast<std::ptrdiff_t>(y) * mask.row, 1, w);
    } else {
      for (std::uint64_t x = 0; x < w; ++x)
        mask.put(y, x, 1);
    }
  }
}
template <class T>
struct ForwardInvocation {
  const std::array<double, 6>& matrix;
  const Frame& target;
  std::uint64_t ox, oy, w, h;
  Plane<T> dx, dy;
  Plane<std::uint8_t> mask;
  bool validity;
  void* storage;
  const Work& work;
};
template <class T, class Poll>
__attribute__((noinline, cold)) static T exact_forward_point(
    const ForwardInvocation<T>& args, unsigned component, std::uint64_t x,
    std::uint64_t y, GeometryScratch** scratch, Poll poll) {
  if (*scratch == nullptr) {
    *scratch = new (args.storage) GeometryScratch;
    exact_affine_determinant(args.matrix, *scratch);
  }
  const auto value = static_cast<T>(exact_affine_value(
      args.matrix, split_pixel_center(args.target.x, args.ox + x),
      split_pixel_center(args.target.y, args.oy + y), component, true,
      sizeof(T) == 4, *scratch, poll));
  finite_geometry(value);
  return value;
}
template <class T>
__attribute__((noinline)) static void forward_coordinates(
    const ForwardInvocation<T>& args) {
  const auto& a = args.matrix;
  const auto& target = args.target;
  const auto ox = args.ox, oy = args.oy, w = args.w, h = args.h;
  const auto dx = args.dx, dy = args.dy;
  const auto mask = args.mask;
  const auto validity = args.validity;
  auto* storage = args.storage;
  const auto poll = [&](std::uint64_t n) { args.work.poll(n); };
  GeometryScratch* scratch = nullptr;
  if (exact_affine_needed(a, target.x, target.y, ox, oy, w, h)) {
    affine_coordinates(a, target.x, target.y, ox, oy, h, w, dx, dy, mask,
                       validity, poll, storage, true);
    return;
  }
  if (validity) {
    // A separated determinant and a finite upper bound prove validity for
    // the entire tile, without constructing either coordinate grid.
    const double ad = a[0] * a[4], bc = a[1] * a[3], d = std::abs(ad - bc);
    if (d > 8 * std::numeric_limits<double>::epsilon() *
                (std::abs(ad) + std::abs(bc))) {
      const double coeff = std::max(
          {std::abs(a[0]), std::abs(a[1]), std::abs(a[3]), std::abs(a[4])});
      const double center = 0x1p51 + std::max(std::abs(a[2]), std::abs(a[5]));
      if ((coeff / d) * center < std::numeric_limits<T>::max() / 8) {
        fill_affine_mask(mask, h, w, poll);
        return;
      }
    }
  }
  const auto ad = product(a[0], a[4]), bc = product(a[1], a[3]);
  const auto determinant = plus(ad, {-bc.high, -bc.low});
  const auto det = determinant.high;
  const double condition =
      (std::abs(ad.high) + std::abs(bc.high)) / std::abs(det);
  const auto px = two_sum(
      static_cast<double>(static_cast<__int128>(target.x) + ox) + .5, -a[2]);
  const auto py = two_sum(
      static_cast<double>(static_cast<__int128>(target.y) + oy) + .5, -a[5]);
  const bool direct = !(std::abs(det) > 0x1p-300 && std::abs(det) < 0x1p300 &&
                        condition < 0x1p20);
  if (direct) {
    affine_coordinates(a, target.x, target.y, ox, oy, h, w, dx, dy, mask,
                       validity, poll, storage, true);
    return;
  }
  const double reciprocal = 1 / det;
  const bool det_exact =
      ad.low == 0 && bc.low == 0 && exact_difference(ad.high, bc.high, det);
  const auto dparts = geometry_parts(det);
  const auto odd = dparts.significand >> __builtin_ctzll(dparts.significand);
  for (unsigned c = 0; c < 2; ++c) {
    const double sx = c == 0 ? a[4] : -a[3], sy = c == 0 ? -a[1] : a[0];
    const ForwardAxis axis(sx, sy, px.high, py.high, px.low == 0 && py.low == 0,
                           w, h);
    const auto out = c == 0 ? dx : dy;
    const auto exact = [&](std::uint64_t x, std::uint64_t y) {
      return exact_forward_point(args, c, x, y, &scratch, poll);
    };
    const double magnitude = axis.magnitude * std::abs(reciprocal);

    if (!(magnitude > 0x1p-300 && magnitude < 0x1p300) ||
        (sizeof(T) == 4 && magnitude > 0x1p120)) {
      if (validity) {
        for (std::uint64_t y : std::array<std::uint64_t, 2>{0, h - 1})
          for (std::uint64_t x : std::array<std::uint64_t, 2>{0, w - 1})
            exact(x, y);
      } else {
        for (std::uint64_t y = 0; y < h; ++y) {
          poll(w);
          for (std::uint64_t x = 0; x < w; ++x)
            out.put(y, x, exact(x, y));
        }
      }
      continue;
    }
    if (validity)
      continue;
    Split inv{};
    const bool compact =
        det_exact && axis.exact &&
        compact_reciprocal(axis, det, reciprocal, odd, sizeof(T) == 4, &inv);
    ForwardPlane plane;
    if (compact) {
      plane = {{sx * inv.high, sx * inv.low},
               {sy * inv.high, sy * inv.low},
               {axis.bias * inv.high, axis.bias * inv.low}};
      write_forward(out, h, w, plane, poll);
      continue;
    }
    RoundingBuckets buckets;
    CoordinateGrid grid(magnitude, condition, sizeof(T) == 4, w, h);
    std::uint64_t phase_start = 0, phase_y = 0;
    const double column_unit = grid.unit;
    const double rounding = sizeof(T) == 4 ? 2 * column_unit : 0;
    {
      plane = {
          grid.split(quotient({sx, 0}, determinant), w),
          grid.split(quotient({sy, 0}, determinant), h),
          grid.split(quotient(plus(times(px, sx), times(py, sy)), determinant),
                     1)};
      phase_start = buckets.key(plane.bias, grid.phase_scale);
      phase_y = buckets.key(plane.y, grid.phase_scale);
    }
    if constexpr (sizeof(T) == 4) {
#if defined(__x86_64__) && defined(__clang__)
      if (__builtin_cpu_supports("avx2"))
#endif
        narrow_columns(
            out, h, w, plane, column_unit,
            reinterpret_cast<double*>(static_cast<unsigned char*>(storage) +
                                      sizeof(GeometryScratch)),
            poll);
#if defined(__x86_64__) && defined(__clang__)
      else
        write_forward(out, h, w, plane, poll);
#endif
    } else {
      write_forward(out, h, w, plane, poll);
    }
    poll(w);
    buckets.prepare(
        buckets.key(plane.x, grid.phase_scale), w, h,
        (grid.error + rounding) * grid.phase_scale,
        reinterpret_cast<std::uint64_t*>(static_cast<unsigned char*>(storage) +
                                         sizeof(GeometryScratch)));
    const double slope = plane.x.high + plane.x.low;
    const double margin =
        grid.min_abs + grid.error +
        8 * std::numeric_limits<double>::epsilon() * magnitude;
    const double inverse_slope = slope != 0 ? 1 / slope : 0;
    const double radius = margin * std::abs(inverse_slope);
    const double root0 = -(plane.bias.high + plane.bias.low) * inverse_slope;
    const double rootstep = -(plane.y.high + plane.y.low) * inverse_slope;
    const double root_error =
        radius + 32 * std::numeric_limits<double>::epsilon() *
                     (1 + std::abs(root0) + h * std::abs(rootstep));
    const bool sparse_roots =
        std::isfinite(root_error) && slope != 0 && root_error < .49;
    const auto root_radius =
        sparse_roots
            ? static_cast<std::uint64_t>(root_error * 0x1p64) + 8 * (h + 1)
            : 0;
    auto root_phase = sparse_roots ? buckets.phase(root0) : 0;
    const auto root_delta = sparse_roots ? buckets.phase(rootstep) : 0;
    for (std::uint64_t y = 0; y < h;
         ++y, phase_start += phase_y, root_phase += root_delta) {
      if ((y & 63) == 0)
        poll(std::min<std::uint64_t>(64, h - y));
      const auto resolve = [&](std::uint64_t x) {
        const auto row = plane.row(y);
        const auto q = plane.point(row, x);
        // Directly compare the split value to the binary32 rounding cell.
        // This also distinguishes true midpoints from binary64 double rounds.
        if constexpr (sizeof(T) == 4) {
          const double value = q.high + q.low;
          const double guard_band =
              rounding + 2 * grid.error +
              std::numeric_limits<double>::epsilon() * std::abs(value);
          if (static_cast<float>(value - guard_band) ==
              static_cast<float>(value + guard_band))
            return;
          const auto sum = two_sum(q.high, q.low);
          const T v = static_cast<T>(sum.high);
          std::uint32_t bits;
          std::memcpy(&bits, &v, sizeof(bits));
          const auto exponent = (bits >> 23) & 255;
          const auto half =
              generation::number(static_cast<std::uint64_t>(
                                     std::max(1u, exponent) + (1023 - 127 - 24))
                                 << 52);
          const auto inner =
              exponent > 1 && !(bits & 0x7fffff) ? half * .5 : half;
          const auto down = v < 0 ? half : inner, up = v < 0 ? inner : half;
          const double residual = (sum.high - static_cast<double>(v)) + sum.low;
          const double guard =
              grid.error +
              4 * std::numeric_limits<double>::epsilon() * std::abs(residual);
          if (residual - guard > -down && residual + guard < up) {
            out.put(y, x, v);
            return;
          }
          if (residual - guard > up) {
            out.put(y, x,
                    std::nextafter(v, std::numeric_limits<T>::infinity()));
            return;
          }
          if (residual + guard < -down) {
            out.put(y, x,
                    std::nextafter(v, -std::numeric_limits<T>::infinity()));
            return;
          }
        } else {
          const double guard = 2 * grid.error;
          if (q.high + (q.low - guard) == q.high + (q.low + guard))
            return;
        }
        out.put(y, x, exact(x, y));
      };
      buckets.visit(phase_start, w, resolve, poll);
      if (sparse_roots && root_phase + root_radius > 2 * root_radius)
        continue;
      const auto row = plane.row(y);
      const double begin = row.high + row.low, end = begin + (w - 1) * slope;
      if (std::min(begin, end) <= margin && std::max(begin, end) >= -margin) {
        if (radius < .49 && slope != 0) {
          const double at = -begin * inverse_slope;
          if (at >= -.5 && at < w - .5) {
            const auto x = static_cast<std::uint64_t>(std::max(0., at + .5));
            const auto q = plane.point(row, x);
            if (std::abs(q.high + q.low) <= margin)
              resolve(x);
          }
          continue;
        }
        std::uint64_t first = 0, past = w;
        if (slope != 0) {
          const double root = -begin * inverse_slope;
          first = static_cast<std::uint64_t>(std::clamp(
              std::floor(root - radius) - 1, 0., static_cast<double>(w)));
          past = static_cast<std::uint64_t>(std::clamp(
              std::ceil(root + radius) + 2, 0., static_cast<double>(w)));
        }
        if (past > first)
          poll(past - first);
        for (std::uint64_t x = first; x < past; ++x) {
          const auto q = plane.point(row, x);
          if (std::abs(q.high + q.low) <= margin)
            resolve(x);
        }
      }
    }
  }
  if (validity)
    fill_affine_mask(mask, h, w, poll);
}
}  // namespace ps::plugin_internal::transform::affine_detail
