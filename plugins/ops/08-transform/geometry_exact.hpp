// Copyright 2026 Photospider Authors
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

#include "01-numeric/exact_ratio.hpp"
#include "08-transform/common.hpp"

namespace ps::plugin_internal::transform {
using GeometryRatio = numeric_ops::RatioWorkspace;
using GeometryInteger = GeometryRatio::Integer;
inline std::uint64_t geometry_raw_bits(double value) {
  std::uint64_t bits;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}
inline numeric_ops::BinaryParts geometry_parts(double value) {
  return numeric_ops::BinaryParts::decode(geometry_raw_bits(value), false);
}
inline void geometry_multiply(GeometryInteger* value, std::uint64_t factor) {
  unsigned __int128 carry = 0;
  for (auto& word : value->words) {
    const auto product = static_cast<unsigned __int128>(word) * factor + carry;
    word = static_cast<std::uint64_t>(product);
    carry = product >> 64;
  }
  require(carry == 0, "geometry exact capacity");
}
inline GeometryInteger geometry_integer(double value, std::uint64_t factor) {
  GeometryInteger result;
  result.set(geometry_parts(value), 2148);
  geometry_multiply(&result, factor);
  return result;
}
inline unsigned geometry_trailing(const GeometryInteger& value) {
  for (unsigned i = 0; i < value.words.size(); ++i)
    if (value.words[i])
      return 64 * i + static_cast<unsigned>(__builtin_ctzll(value.words[i]));
  return static_cast<unsigned>(64 * value.words.size());
}
inline bool geometry_compact(const GeometryInteger& value, unsigned shift,
                             std::uint64_t* output) {
  const int top = GeometryRatio::top(value);
  if (top < 0) {
    *output = 0;
    return true;
  }
  if (top < static_cast<int>(shift) || top - static_cast<int>(shift) > 53)
    return false;
  const auto word = shift / 64, tail = shift % 64;
  auto result = value.words[word] >> tail;
  if (tail && word + 1 < value.words.size())
    result |= value.words[word + 1] << (64 - tail);
  if (result > (UINT64_C(1) << 53))
    return false;
  *output = result;
  return true;
}
struct GeometryScratch {
  GeometryRatio ratio{numeric_ops::SequenceProfile::Strict};
  GeometryInteger determinant;
  bool determinant_negative = false;
};
inline bool exact_affine_needed(const std::array<double, 6>& a, std::int64_t x,
                                std::int64_t y, std::uint64_t ox,
                                std::uint64_t oy, std::uint64_t w,
                                std::uint64_t h) {
  const auto large = [](__int128 v) {
    return v <= -(static_cast<__int128>(1) << 50) ||
           v >= (static_cast<__int128>(1) << 50);
  };
  if (large(x) || large(y) || large(ox) || large(oy) ||
      large(static_cast<__int128>(x) + ox) ||
      large(static_cast<__int128>(x) + ox + w - 1) ||
      large(static_cast<__int128>(y) + oy) ||
      large(static_cast<__int128>(y) + oy + h - 1))
    return true;
  for (const auto v : a)
    if (v != 0 && (std::abs(v) < 0x1p-450 || std::abs(v) > 0x1p450))
      return true;
  return false;
}
inline void exact_affine_determinant(const std::array<double, 6>& a,
                                     GeometryScratch* scratch) {
  auto& r = scratch->ratio;
  r.numerator.words.fill(0);
  r.negative = false;
  r.product_term(geometry_parts(a[0]), geometry_parts(a[4]));
  r.product_term(geometry_parts(a[1]), geometry_parts(a[3]), true);
  if (GeometryRatio::top(r.numerator) < 0)
    throw Status{ErrorCode::OperationFailed, "NotConverged: affine inverse"};
  scratch->determinant = r.numerator;
  scratch->determinant_negative = r.negative;
}
inline std::array<double, 2> split_pixel_center(std::int64_t origin,
                                                std::uint64_t index) {
  const auto whole = static_cast<__int128>(origin) + index;
  const auto high = static_cast<double>(whole);
  return {high, static_cast<double>(whole - static_cast<__int128>(high)) + .5};
}
template <class Poll>
double exact_affine_value(const std::array<double, 6>& a,
                          const std::array<double, 2>& x,
                          const std::array<double, 2>& y, unsigned component,
                          bool forward, bool narrow, GeometryScratch* scratch,
                          Poll poll) {
  auto& r = scratch->ratio;
  r.numerator.words.fill(0);
  r.negative = false;
  const auto product = [&](double left, double right, bool minus = false) {
    r.product_term(geometry_parts(left), geometry_parts(right), minus);
  };
  poll(1024);
  if (forward) {
    if (component == 0) {
      product(a[4], x[0]);
      product(a[4], x[1]);
      product(a[1], y[0], true);
      product(a[1], y[1], true);
      product(a[1], a[5]);
      product(a[4], a[2], true);
    } else {
      product(a[0], y[0]);
      product(a[0], y[1]);
      product(a[3], x[0], true);
      product(a[3], x[1], true);
      product(a[3], a[2]);
      product(a[0], a[5], true);
    }
    r.denominator = scratch->determinant;
    r.negative ^= scratch->determinant_negative;
  } else {
    const auto i = 3 * component;
    product(a[i], x[0]);
    product(a[i], x[1]);
    product(a[i + 1], y[0]);
    product(a[i + 1], y[1]);
    const auto bias = geometry_parts(a[i + 2]);
    r.term.set(bias, 2148);
    r.add_term(bias.negative);
    r.denominator.words.fill(0);
    r.denominator.words[0] = 1;
  }
  const auto bits = take(r.round(
      narrow,
      [&](std::uint64_t n) {
        poll(n);
        return Status::success();
      },
      forward ? 0 : -2148));
  if (!narrow)
    return generation::number(bits);
  const auto word = static_cast<std::uint32_t>(bits);
  float value;
  std::memcpy(&value, &word, sizeof(value));
  return value;
}

// Exact coefficients are dyadic integers in units 2^-2148. Aspect*alignment,
// three Int64 dimensions and an origin use fewer than 3400 bits; 4352 bits
// also cover quotient alignment and final binary32/binary64 rounding.
struct ReformatAxis {
  GeometryInteger step, bias, denominator, origin_term, upper;
  bool bias_negative = false, origin_negative = false;
  std::uint64_t first_valid = 0, past_valid = 0;
  double slope = 0, intercept = 0, slope_error = 0, intercept_error = 0;
  std::uint64_t compact_a = 0, compact_d = 0;
  std::int64_t compact_b = 0;
  void local_numerator(std::uint64_t i, GeometryRatio* r) const {
    r->numerator = step;
    geometry_multiply(&r->numerator, 2 * i + 1);
    r->negative = false;
    r->term = bias;
    r->add_term(bias_negative);
  }
  template <class Poll>
  double exact(std::uint64_t i, bool narrow, GeometryRatio* r,
               Poll poll) const {
    poll(512);
    local_numerator(i, r);
    r->term = origin_term;
    r->add_term(origin_negative);
    r->denominator = denominator;
    const auto bits = take(r->round(
        narrow,
        [&](std::uint64_t n) {
          poll(n);
          return Status::success();
        },
        0));
    if (!narrow)
      return generation::number(bits);
    const auto word = static_cast<std::uint32_t>(bits);
    float value;
    std::memcpy(&value, &word, sizeof(value));
    return value;
  }
  template <class T, class Poll>
  T coordinate(std::uint64_t i, GeometryRatio* r, Poll poll) const {
    if (compact_d != 0) {
      // These integers and their quotient operands are exactly representable.
      const auto numerator =
          static_cast<std::int64_t>(compact_a * i) + compact_b;
      const double value = static_cast<double>(numerator) / compact_d;
      if constexpr (sizeof(T) == 8) {
        return value;
      } else {
        // A binary64 result at a binary32 midpoint can double-round.
        if ((geometry_raw_bits(value) & UINT64_C(0x1fffffff)) !=
            UINT64_C(0x10000000))
          return static_cast<T>(value);
        return static_cast<T>(exact(i, true, r, poll));
      }
    }
    const double index = static_cast<double>(i);
    const double value = std::fma(slope, index, intercept);
    const double error =
        4 * (index * slope_error + intercept_error +
             std::abs(value) * std::numeric_limits<double>::epsilon() +
             std::numeric_limits<double>::denorm_min());
    if (i < UINT64_C(0x10000000000000) && std::isfinite(value) &&
        std::isfinite(error) && std::abs(value) < 0x1p50) {
      const auto low = static_cast<T>(std::nextafter(value - error, -INFINITY));
      const auto high = static_cast<T>(std::nextafter(value + error, INFINITY));
      if (std::floor(2 * static_cast<double>(low)) ==
          std::floor(2 * static_cast<double>(high)))
        return static_cast<T>(value);
    }
    return static_cast<T>(exact(i, sizeof(T) == 4, r, poll));
  }
  ReformatAxis(std::uint64_t source, std::uint64_t target, std::int64_t origin,
               double align, double u_factor, std::uint64_t u_extent,
               double v_factor, std::uint64_t v_extent, bool fit) {
    GeometryRatio r{numeric_ops::SequenceProfile::Strict};
    step = geometry_integer(u_factor, u_extent);
    denominator = geometry_integer(v_factor, v_extent);
    geometry_multiply(&denominator, 2);
    upper = denominator;
    geometry_multiply(&upper, source);
    origin_term = denominator;
    origin_negative = origin < 0;
    geometry_multiply(&origin_term,
                      origin < 0
                          ? UINT64_C(0) - static_cast<std::uint64_t>(origin)
                          : static_cast<std::uint64_t>(origin));
    r.numerator.set_product(geometry_parts(v_factor), geometry_parts(align));
    geometry_multiply(&r.numerator, v_extent);
    geometry_multiply(&r.numerator, source);
    geometry_multiply(&r.numerator, 2);
    r.term.set_product(geometry_parts(u_factor), geometry_parts(align));
    geometry_multiply(&r.term, u_extent);
    geometry_multiply(&r.term, target);
    geometry_multiply(&r.term, 2);
    r.negative = false;
    r.add_term(true);
    bias = r.numerator;
    bias_negative = r.negative;
    const auto lower_bound = [&](bool right) {
      std::uint64_t low = 0, high = target;
      while (low < high) {
        const auto mid = low + (high - low) / 2;
        local_numerator(mid, &r);
        const bool before =
            r.negative || (right && r.compare(r.numerator, upper) < 0);
        if (before)
          low = mid + 1;
        else
          high = mid;
      }
      return low;
    };
    first_valid = fit ? lower_bound(false) : 0;
    past_valid = fit ? lower_bound(true) : target;
    auto coefficient = step;
    geometry_multiply(&coefficient, 2);
    local_numerator(0, &r);
    r.term = origin_term;
    r.add_term(origin_negative);
    const auto shift = std::min({geometry_trailing(coefficient),
                                 geometry_trailing(r.numerator),
                                 geometry_trailing(denominator)});
    std::uint64_t a, b, d;
    if (geometry_compact(coefficient, shift, &a) &&
        geometry_compact(r.numerator, shift, &b) &&
        geometry_compact(denominator, shift, &d) && d != 0) {
      const auto signed_b = r.negative ? -static_cast<std::int64_t>(b)
                                       : static_cast<std::int64_t>(b);
      const __int128 last = static_cast<__int128>(a) * (target - 1) + signed_b;
      if (last >= -(static_cast<__int128>(1) << 53) &&
          last <= (static_cast<__int128>(1) << 53)) {
        compact_a = a;
        compact_b = signed_b;
        compact_d = d;
      }
    }
    r.numerator = step;
    geometry_multiply(&r.numerator, 2);
    r.denominator = denominator;
    r.negative = false;
    const auto consume = [](std::uint64_t) { return Status::success(); };
    slope = generation::number(take(r.round(false, consume, 0)));
    intercept = exact(0, false, &r, [](std::uint64_t) {});
    const auto error = [](double value) {
      return std::max(std::nextafter(value, INFINITY) - value,
                      value - std::nextafter(value, -INFINITY));
    };
    slope_error = error(slope);
    intercept_error = error(intercept);
  }
};
struct ReformatGeometry {
  ReformatAxis x, y;
  static bool width_limited(const Frame& source, const Frame& target,
                            bool fit) {
    auto left = geometry_integer(target.aspect, target.width);
    geometry_multiply(&left, source.height);
    auto right = geometry_integer(source.aspect, source.width);
    geometry_multiply(&right, target.height);
    GeometryRatio r{numeric_ops::SequenceProfile::Strict};
    const auto order = r.compare(left, right);
    return fit ? order <= 0 : order >= 0;
  }
  ReformatGeometry(const Frame& s, const Frame& t, bool fit, bool stretch,
                   double ax, double ay)
      : ReformatGeometry(s, t, fit, stretch, ax, ay,
                         stretch || width_limited(s, t, fit)) {}

 private:
  ReformatGeometry(const Frame& s, const Frame& t, bool fit, bool stretch,
                   double ax, double ay, bool width)
      : x(s.width, t.width, s.x, stretch ? 0 : ax, width ? 1 : t.aspect,
          width ? s.width : s.height, width ? 1 : s.aspect,
          width ? t.width : t.height, fit),
        y(s.height, t.height, s.y, stretch ? 0 : ay,
          stretch || !width ? 1 : s.aspect,
          stretch || !width ? s.height : s.width,
          stretch || !width ? 1 : t.aspect,
          stretch || !width ? t.height : t.width, fit) {}
};
}  // namespace ps::plugin_internal::transform
