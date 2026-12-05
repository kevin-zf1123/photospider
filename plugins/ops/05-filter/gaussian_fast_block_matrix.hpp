// Copyright 2026 Photospider contributors
#pragma once

#if defined(PHOTOSPIDER_HAS_ACCELERATE) && defined(__APPLE__) && \
    defined(__aarch64__)
#ifndef ACCELERATE_NEW_LAPACK
#define ACCELERATE_NEW_LAPACK
#endif
#include <Accelerate/Accelerate.h>
#if __MAC_OS_X_VERSION_MAX_ALLOWED >= 150000
#define PS_GAUSSIAN_BLOCK_MATRIX 1
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

#include "05-filter/common.hpp"

namespace ps::plugin_internal::filter::native_gaussian::block_matrix {
using Size = std::uint64_t;
constexpr Size kBlock = 64;
// One leading dimension and one GEMM shape per global block. A partial
// invocation changes only the gathered samples and the published rectangle.
inline Size stripe_width(Size width, Size ry) {
  return std::min<Size>(2 * ry == kBlock ? 512 : 1024, (width + 63) / 64 * 64);
}
inline bool eligible(Size width, Size height, Size rx, Size ry) {
  return rx > 8 && ry > 8 && rx <= 64 && ry <= 64 && width >= 128 &&
         height >= 8 && width <= 8192 && height <= 8192 &&
         (height >= kBlock || height * (rx + ry) > 1536);
}
inline Size scratch_samples(Size width, Size height, Size rx, Size ry) {
  if (!eligible(width, height, rx, ry))
    return 0;
  const Size cols = kBlock + 2 * rx, rows = kBlock + 2 * ry;
  const Size stripe = stripe_width(width, ry);
  return kBlock * (cols + rows) + 2 * rows * (stripe + 2 * rx) + rows * stripe +
         kBlock * stripe;
}
template <class T>
void multiply(Size m, Size n, Size k, const T* a, Size lda, const T* b,
              Size ldb, T* c, Size ldc) {
  if constexpr (sizeof(T) == 8)
    cblas_dgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, m, n, k, 1., a, lda,
                b, ldb, 0., c, ldc);
  else
    cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, m, n, k, 1.f, a, lda,
                b, ldb, 0.f, c, ldc);
}
// Structural zeros in the Toeplitz matrix must never multiply nonfinite
// samples. Subnormal products and overflow-prone inputs use the native FIR.
template <class T>
inline bool safe(T v, T minimum, T maximum) {
  const auto mag = std::abs(v);
  return mag <= maximum && (mag >= minimum || mag == T(0));
}
template <class T>
const T* sanitized(const T* padded, T* safe_copy, Size n, T minimum,
                   T maximum) {
  bool valid = true;
  for (Size i = 0; i < n; ++i)
    valid &= safe(padded[i], minimum, maximum);
  if (valid)
    return padded;
  for (Size i = 0; i < n; ++i)
    safe_copy[i] = safe(padded[i], minimum, maximum) ? padded[i] : T(0);
  return safe_copy;
}
// BLAS reads only these columns of each row. Partial tiles retain the same
// physical pitch and multiply shapes as the full plane.
template <class T>
const T* sanitized_rows(const T* input, T* replacement, Size rows, Size stride,
                        Size first, Size end, T minimum, T maximum) {
  if (first == 0 && end == stride)
    return sanitized(input, replacement, rows * stride, minimum, maximum);
  bool valid = true;
  for (Size j = 0; j < rows && valid; ++j) {
    const T* row = input + j * stride;
    bool clean = true;
    for (Size i = first; i < end; ++i)
      clean &= safe(row[i], minimum, maximum);
    valid = clean;
  }
  if (valid)
    return input;
  for (Size j = 0; j < rows; ++j) {
    const T* row = input + j * stride;
    T* filtered = replacement + j * stride;
    for (Size i = first; i < end; ++i)
      filtered[i] = safe(row[i], minimum, maximum) ? row[i] : T(0);
  }
  return replacement;
}
template <class T>
inline T canonical_zero(T v) {
  return v == T(0) ? T(0) : v;
}
// Horizontal strips reuse the input halo across adjacent 64-column products.
// Vertical products use groups of 256 columns within the same strip.
template <class T, class Plane>
bool apply(const Geometry& geometry, Size rx, Size ry, const T* x_weights,
           const T* y_weights, Size x0, Size y0, Size width, Size height,
           Plane plane, T* scratch, const Work* work,
           const T* complete_input = nullptr) {
  if (!eligible(geometry.w, geometry.h, rx, ry))
    return false;
  if (__builtin_available(macOS 15.0, *)) {
    const auto previous = BLASGetThreading();
    if (BLASSetThreading(BLAS_THREADING_SINGLE_THREADED))
      throw Status{ErrorCode::OperationFailed,
                   "cannot set Gaussian BLAS worker policy"};
    struct Restore {
      BLAS_THREADING previous;
      bool active = true;
      void finish() {
        if (BLASSetThreading(previous))
          throw Status{ErrorCode::Internal,
                       "cannot restore Gaussian BLAS worker policy"};
        active = false;
      }
      ~Restore() {
        if (active)
          BLASSetThreading(previous);
      }
    } restore{previous};
    // Toeplitz matrices express each separable FIR pass as native-dtype GEMM.
    // Global tile origins, row pitches and GEMM sizes stay fixed even if the
    // invocation asks for only one output. Only its actual halo is gathered.
    constexpr Size block = kBlock;
    const Size stripe = stripe_width(geometry.w, ry);
    const Size cols = block + 2 * rx, rows = block + 2 * ry,
               pitch = stripe + 2 * rx;
    auto* horizontal_kernel = scratch;
    auto* vertical_kernel = horizontal_kernel + cols * block;
    auto* padded = vertical_kernel + block * rows;
    auto* safe_copy = padded + rows * pitch;
    auto* horizontal = safe_copy + rows * pitch;
    auto* filtered = horizontal + rows * stripe;
    if (work)
      work->poll((cols + rows) * block);
    std::fill_n(horizontal_kernel, cols * block, T(0));
    std::fill_n(vertical_kernel, rows * block, T(0));
    for (Size p = 0; p < block; ++p) {
      for (Size j = 0; j <= 2 * rx; ++j)
        horizontal_kernel[(p + j) * block + p] =
            x_weights[j < rx ? rx - j : j - rx];
      for (Size j = 0; j <= 2 * ry; ++j)
        vertical_kernel[p * rows + p + j] = y_weights[j < ry ? ry - j : j - ry];
    }
    const T maximum = std::numeric_limits<T>::max() / 4;
    const T min_horizontal = std::numeric_limits<T>::min() / x_weights[rx];
    const T min_vertical = std::numeric_limits<T>::min() / y_weights[ry];
    // A complete dense plane can establish this once rather than rescanning
    // its overlapping halos. The correction below remains local in either case.
    bool checked_dense_input =
        complete_input &&
        safe(static_cast<T>(geometry.cval), min_horizontal, maximum);
    if (checked_dense_input) {
      if (work)
        work->poll(geometry.w * geometry.h);
      for (Size i = 0; i < geometry.w * geometry.h && checked_dense_input;
           i += 4096) {
        if (work)
          work->poll(0);
        const Size end = std::min<Size>(geometry.w * geometry.h, i + 4096);
        bool valid = true;
        for (Size j = i; j < end; ++j)
          valid &= safe(complete_input[j], min_horizontal, maximum);
        checked_dense_input = valid;
      }
    }
    for (Size bx = x0 / stripe * stripe; bx < x0 + width; bx += stripe) {
      for (Size by = y0 / block * block; by < y0 + height; by += block) {
        const Size y_begin = std::max(by, y0) - by,
                   y_end = std::min(by + block, y0 + height) - by;
        std::int64_t mapped_y[192];
        for (Size j = y_begin; j < y_end + 2 * ry; ++j)
          mapped_y[j] = geometry.map(
              static_cast<std::int64_t>(by + j) - static_cast<std::int64_t>(ry),
              geometry.h);
        const Size x_begin = std::max(bx, x0) - bx,
                   x_end = std::min(bx + stripe, x0 + width) - bx;
        const Size first_horizontal = x_begin / block * block;
        const Size past_horizontal = (x_end + block - 1) / block * block;
        const Size first_vertical = x_begin / 256 * 256;
        const Size past_vertical = std::min(stripe, (x_end + 255) / 256 * 256);
        const Size past_input = past_horizontal + 2 * rx;
        if (work)
          work->poll(rows * cols * (past_horizontal - first_horizontal + 4) +
                     (past_vertical - first_vertical) * rows * (block + 4));
        // A 32-tap halo on each side spans exactly one 64-row product.
        // Adjacent output strips can carry its already filtered rows forward.
        const bool half_products = 2 * ry == block;
        const bool carry = half_products && by != y0 / block * block;
        const Size produced_begin = carry ? block : 0;
        const Size gather_begin = std::max(y_begin, produced_begin);
        if (carry) {
          for (Size j = 0; j < block; ++j)
            std::copy(horizontal + (j + block) * stripe + first_vertical,
                      horizontal + (j + block) * stripe + past_vertical,
                      horizontal + j * stripe + first_vertical);
        }
        const Size begin = x_begin, end = x_end + 2 * rx;
        const auto first_source_x =
            static_cast<std::int64_t>(bx) - static_cast<std::int64_t>(rx);
        const Size first_mapped = bx < rx ? std::min(pitch, rx - bx) : 0;
        const Size past_last_mapped = std::min<Size>(
            pitch, rx + geometry.w > bx ? rx + geometry.w - bx : 0);
        const auto direct_begin = std::clamp(first_mapped, begin, end);
        const auto direct_end = std::clamp(past_last_mapped, direct_begin, end);
        std::int64_t left[64], right[64];
        for (Size i = begin; i < direct_begin; ++i)
          left[i - begin] = geometry.map(
              first_source_x + static_cast<std::int64_t>(i), geometry.w);
        for (Size i = direct_end; i < end; ++i)
          right[i - direct_end] = geometry.map(
              first_source_x + static_cast<std::int64_t>(i), geometry.w);
        if (y_begin || y_end < block) {
          for (Size j = produced_begin; j < y_begin; ++j)
            std::fill(padded + j * pitch + first_horizontal,
                      padded + j * pitch + past_input, T(0));
          for (Size j = y_end + 2 * ry; j < rows; ++j)
            std::fill(padded + j * pitch + first_horizontal,
                      padded + j * pitch + past_input, T(0));
        }
        if (first_horizontal != begin || past_input != end) {
          for (Size j = gather_begin; j < y_end + 2 * ry; ++j) {
            auto* row = padded + j * pitch;
            std::fill(row + first_horizontal, row + begin, T(0));
            std::fill(row + end, row + past_input, T(0));
          }
        }
        for (Size j = gather_begin; j < y_end + 2 * ry; ++j) {
          if (work && (j & 15) == 0)
            work->poll(0);
          auto* row = padded + j * pitch;
          const auto y = mapped_y[j];
          if (y < 0) {
            std::fill(row + begin, row + end, static_cast<T>(geometry.cval));
            continue;
          }
          for (Size i = begin; i < direct_begin; ++i) {
            if (left[i - begin] < 0)
              row[i] = static_cast<T>(geometry.cval);
            else
              plane.gather(y, left[i - begin], 1, row + i);
          }
          if (direct_begin < direct_end)
            plane.gather(y, first_source_x + direct_begin,
                         direct_end - direct_begin, row + direct_begin);
          for (Size i = direct_end; i < end; ++i) {
            if (right[i - direct_end] < 0)
              row[i] = static_cast<T>(geometry.cval);
            else
              plane.gather(y, right[i - direct_end], 1, row + i);
          }
        }
        const Size skip = produced_begin * pitch;
        const auto* matrix_input =
            checked_dense_input
                ? padded
                : sanitized_rows(padded + skip, safe_copy + skip,
                                 rows - produced_begin, pitch, first_horizontal,
                                 past_input, min_horizontal, maximum) -
                      skip;
        if (first_vertical != first_horizontal ||
            past_vertical != past_horizontal) {
          for (Size j = 0; j < rows; ++j) {
            auto* row = horizontal + j * stripe;
            std::fill(row + first_vertical, row + first_horizontal, T(0));
            std::fill(row + past_horizontal, row + past_vertical, T(0));
          }
        }
        const Size product_rows = half_products ? block : rows;
        for (Size jr = produced_begin; jr < rows; jr += product_rows) {
          for (Size off = first_horizontal; off < x_end; off += block)
            multiply(product_rows, block, cols, matrix_input + jr * pitch + off,
                     pitch, horizontal_kernel, block,
                     horizontal + jr * stripe + off, stripe);
        }
        if (matrix_input != padded) {
          // Only positive-weight support participates in exceptional
          // arithmetic.
          for (Size j = gather_begin; j < y_end + 2 * ry; ++j) {
            if (work)
              work->poll(0);
            if (mapped_y[j] < 0)
              continue;
            const T* row = padded + j * pitch;
            unsigned exception_count = 0;
            for (Size i = x_begin; i < x_begin + 2 * rx; ++i)
              exception_count += !safe(row[i], min_horizontal, maximum);
            for (Size p = x_begin; p < x_end; ++p) {
              exception_count +=
                  !safe(row[p + 2 * rx], min_horizontal, maximum);
              if (exception_count) {
                if (work)
                  work->poll(2 * rx + 1);
                T total = 0;
                for (Size k = 0; k <= 2 * rx; ++k)
                  total = std::fma(row[p + k],
                                   x_weights[k < rx ? rx - k : k - rx], total);
                horizontal[j * stripe + p] = total;
              }
              exception_count -= !safe(row[p], min_horizontal, maximum);
            }
          }
        }
        for (Size j = gather_begin; j < y_end + 2 * ry; ++j)
          if (mapped_y[j] < 0)
            std::fill(horizontal + j * stripe + first_vertical,
                      horizontal + j * stripe + past_vertical,
                      static_cast<T>(geometry.cval));
        matrix_input =
            sanitized_rows(horizontal, safe_copy, rows, stripe, first_vertical,
                           past_vertical, min_vertical, maximum);
        for (Size part = (x_begin / 256) * 256; part < x_end; part += 256)
          multiply(block, std::min<Size>(256, stripe - part), rows,
                   vertical_kernel, rows, matrix_input + part, stripe,
                   filtered + part, stripe);
        if (matrix_input != horizontal) {
          for (Size p = x_begin; p < x_end; ++p) {
            if (work)
              work->poll(0);
            unsigned exception_count = 0;
            for (Size j = y_begin; j < y_begin + 2 * ry; ++j)
              exception_count +=
                  !safe(horizontal[j * stripe + p], min_vertical, maximum);
            for (Size j = y_begin; j < y_end; ++j) {
              exception_count += !safe(horizontal[(j + 2 * ry) * stripe + p],
                                       min_vertical, maximum);
              if (exception_count) {
                if (work)
                  work->poll(2 * ry + 1);
                T total = 0;
                for (Size k = 0; k <= 2 * ry; ++k)
                  total = std::fma(horizontal[(j + k) * stripe + p],
                                   y_weights[k < ry ? ry - k : k - ry], total);
                filtered[j * stripe + p] = total;
              }
              exception_count -=
                  !safe(horizontal[j * stripe + p], min_vertical, maximum);
            }
          }
        }
        for (Size j = y_begin; j < y_end; ++j) {
          auto* row = filtered + j * stripe + x_begin;
          auto* dest = plane.destination(by + j, bx + x_begin);
          if (dest) {
            for (Size i = 0; i < x_end - x_begin; ++i)
              dest[i] = canonical_zero(row[i]);
          } else {
            for (Size i = 0; i < x_end - x_begin; ++i)
              row[i] = canonical_zero(row[i]);
            plane.scatter(by + j, bx + x_begin, x_end - x_begin, row);
          }
        }
      }
    }
    if (work)
      work->poll(0);
    restore.finish();
    return true;
  }
  return false;
}
}  // namespace ps::plugin_internal::filter::native_gaussian::block_matrix
#endif
#endif
