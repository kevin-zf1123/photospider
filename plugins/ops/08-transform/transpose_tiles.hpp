// Copyright 2026 Photospider Authors
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#if defined(__x86_64__) && defined(__clang__)
#include <immintrin.h>
#endif
#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
#if __has_include(<arm_sme.h>) && !__is_identifier(__arm_locally_streaming) && !__is_identifier(__arm_new)
#include <arm_sme.h>
#include <sys/sysctl.h>
#define PS_GEO_SME_TRANSPOSE 1
#endif
#endif
namespace ps::plugin_internal::transform {
#if defined(__aarch64__)
template <bool Streaming>
inline void store_transposed_pair(unsigned char* out, uint64x2x2_t pair) {
#if defined(__APPLE__) && defined(__clang__)
  // Output rows have independent alignment. Write the two vectors together
  // with a non-temporal hint as each transposed row segment is completed.
  if constexpr (Streaming) {
    using Words = std::uint64_t __attribute__((vector_size(32), aligned(1)));
    Words words;
    std::memcpy(&words, &pair, sizeof(words));
    __builtin_nontemporal_store(words, reinterpret_cast<Words*>(out));
    return;
  }
#endif
  vst1q_u64_x2(reinterpret_cast<std::uint64_t*>(out), pair);
}
template <unsigned Bytes, bool Streaming = false>
__attribute__((noinline)) void transpose_neon_rows(
    const unsigned char* source, std::ptrdiff_t stride, unsigned char* dest,
    std::ptrdiff_t pitch, std::uint64_t count, bool reverse) {
  if (reverse) {
    dest += 3 * pitch;
    pitch = -pitch;
  }
  auto* d0 = dest;
  auto* d1 = dest + pitch;
  auto* d2 = dest + 2 * pitch;
  auto* d3 = dest + 3 * pitch;
  for (std::uint64_t x = 0; x < count; x += 4) {
    const auto* p = source + static_cast<std::ptrdiff_t>(x) * stride;
    if constexpr (Bytes == 8) {
      const auto a = vld1q_u64_x2(reinterpret_cast<const std::uint64_t*>(p));
      const auto b =
          vld1q_u64_x2(reinterpret_cast<const std::uint64_t*>(p + stride));
      const auto c =
          vld1q_u64_x2(reinterpret_cast<const std::uint64_t*>(p + 2 * stride));
      const auto d =
          vld1q_u64_x2(reinterpret_cast<const std::uint64_t*>(p + 3 * stride));
      store_transposed_pair<Streaming>(
          d0 + x * 8, (uint64x2x2_t{vzip1q_u64(a.val[0], b.val[0]),
                                    vzip1q_u64(c.val[0], d.val[0])}));
      store_transposed_pair<Streaming>(
          d1 + x * 8, (uint64x2x2_t{vzip2q_u64(a.val[0], b.val[0]),
                                    vzip2q_u64(c.val[0], d.val[0])}));
      store_transposed_pair<Streaming>(
          d2 + x * 8, (uint64x2x2_t{vzip1q_u64(a.val[1], b.val[1]),
                                    vzip1q_u64(c.val[1], d.val[1])}));
      store_transposed_pair<Streaming>(
          d3 + x * 8, (uint64x2x2_t{vzip2q_u64(a.val[1], b.val[1]),
                                    vzip2q_u64(c.val[1], d.val[1])}));
    } else {
      const auto a = vld1q_u32(reinterpret_cast<const std::uint32_t*>(p));
      const auto b =
          vld1q_u32(reinterpret_cast<const std::uint32_t*>(p + stride));
      const auto c =
          vld1q_u32(reinterpret_cast<const std::uint32_t*>(p + 2 * stride));
      const auto d =
          vld1q_u32(reinterpret_cast<const std::uint32_t*>(p + 3 * stride));
      const auto ab0 = vtrn1q_u32(a, b), ab1 = vtrn2q_u32(a, b),
                 cd0 = vtrn1q_u32(c, d), cd1 = vtrn2q_u32(c, d);
      vst1q_u32(reinterpret_cast<std::uint32_t*>(d0 + x * 4),
                vcombine_u32(vget_low_u32(ab0), vget_low_u32(cd0)));
      vst1q_u32(reinterpret_cast<std::uint32_t*>(d1 + x * 4),
                vcombine_u32(vget_low_u32(ab1), vget_low_u32(cd1)));
      vst1q_u32(reinterpret_cast<std::uint32_t*>(d2 + x * 4),
                vcombine_u32(vget_high_u32(ab0), vget_high_u32(cd0)));
      vst1q_u32(reinterpret_cast<std::uint32_t*>(d3 + x * 4),
                vcombine_u32(vget_high_u32(ab1), vget_high_u32(cd1)));
    }
  }
}
#endif

#if defined(__x86_64__) && defined(__clang__)
template <bool Streaming = false>
__attribute__((target("avx2"))) inline void transpose32_span_avx2(
    const unsigned char* in, std::ptrdiff_t source_row, unsigned char* out,
    std::ptrdiff_t dest_row, std::uint64_t width, bool reverse) {
  if (reverse) {
    out += 3 * dest_row;
    dest_row = -dest_row;
  }
  for (std::uint64_t x = 0; x < width; x += 8) {
    const auto* p = in + static_cast<std::ptrdiff_t>(x) * source_row;
    __m256i rows[4];
    for (unsigned i = 0; i < 4; ++i) {
      const auto a =
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + i * source_row));
      const auto b = _mm_loadu_si128(
          reinterpret_cast<const __m128i*>(p + (i + 4) * source_row));
      rows[i] = _mm256_inserti128_si256(_mm256_castsi128_si256(a), b, 1);
    }
    const auto a = _mm256_unpacklo_epi32(rows[0], rows[1]),
               b = _mm256_unpackhi_epi32(rows[0], rows[1]);
    const auto c = _mm256_unpacklo_epi32(rows[2], rows[3]),
               d = _mm256_unpackhi_epi32(rows[2], rows[3]);
    auto* q = out + x * 4;
    const __m256i cols[4] = {
        _mm256_unpacklo_epi64(a, c), _mm256_unpackhi_epi64(a, c),
        _mm256_unpacklo_epi64(b, d), _mm256_unpackhi_epi64(b, d)};
    for (unsigned r = 0; r < 4; ++r) {
      auto* dest = reinterpret_cast<__m256i*>(q + r * dest_row);
      if constexpr (Streaming)
        _mm256_stream_si256(dest, cols[r]);
      else
        _mm256_storeu_si256(dest, cols[r]);
    }
  }
}
// Stream complete destination cache lines. A 128x128 rectangle bounds the
// source pages revisited between successive 16-row bands. The destination
// pitch is a multiple of the cache-line size.
template <class Poll>
__attribute__((target("avx2"))) void transpose32_stream_rows(
    const unsigned char* input, std::ptrdiff_t source_row,
    unsigned char* output, std::ptrdiff_t dest_row, std::uint64_t h,
    std::uint64_t w, bool reverse, Poll& poll) {
  const std::ptrdiff_t step = reverse ? -4 : 4;
  // All destination rows have the same cache-line phase. Align once for
  // the entire width, so neighbouring rectangles do not repeat edge writes.
  const auto head = std::min<std::uint64_t>(
      w, ((-reinterpret_cast<std::uintptr_t>(output)) & 63) / 4);
  const auto bulk = w - (w - head) % 16;
  const auto copy_edge = [&](std::uint64_t y, std::uint64_t begin,
                             std::uint64_t end) {
    const auto* src = input + static_cast<std::ptrdiff_t>(y) * step;
    auto* dst = output + static_cast<std::ptrdiff_t>(y) * dest_row;
    for (auto x = begin; x < end; ++x)
      std::memcpy(dst + x * 4,
                  src + static_cast<std::ptrdiff_t>(x) * source_row, 4);
  };
  for (std::uint64_t by = 0; by < h; by += 128) {
    const auto end_y = std::min(by + 128, h);
    const auto bulk_y = end_y - (end_y - by) % 4;
    for (std::uint64_t first = 0; first < w;) {
      const auto bx = std::max(first, head);
      const auto end_x = std::min(bx + 128, bulk);
      const auto last = end_x == bulk ? w : end_x;
      poll((end_y - by) * (last - first));
      if (first != bx || last != end_x) {
        for (auto y = by; y < bulk_y; ++y) {
          copy_edge(y, first, bx);
          copy_edge(y, end_x, last);
        }
      }
      for (auto y = bulk_y; y < end_y; ++y)
        copy_edge(y, first, last);
      for (auto band = by; band < bulk_y; band += 16) {
        const auto band_end = std::min(band + 16, bulk_y);
        for (auto x = bx; x < end_x; x += 32) {
          const auto n = std::min<std::uint64_t>(32, end_x - x);
          for (auto y = band; y < band_end; y += 4) {
            const auto* src =
                input + static_cast<std::ptrdiff_t>(x) * source_row +
                static_cast<std::ptrdiff_t>(y + (reverse ? 3 : 0)) * step;
            transpose32_span_avx2<true>(
                src, source_row,
                output + static_cast<std::ptrdiff_t>(y) * dest_row + x * 4,
                dest_row, n, reverse);
          }
        }
      }
      // Publish each rectangle before a cancellation check or return.
      _mm_sfence();
      first = last;
    }
  }
}
__attribute__((target("avx2"))) inline void transpose64_span_avx2(
    const unsigned char* input, std::ptrdiff_t source_row,
    unsigned char* output, std::ptrdiff_t dest_row, std::uint64_t width,
    bool reverse, bool gather_rows);

// Both pitches are multiples of a cache line. Peeling the two axes
// independently aligns reads and writes throughout the 4x4 interior.
template <bool VectorTiles, class Poll>
void transpose64_aligned_tiles(const unsigned char* input,
                               std::ptrdiff_t source_row, unsigned char* output,
                               std::ptrdiff_t dest_row, std::uint64_t h,
                               std::uint64_t w, Poll& poll) {
  const auto first_y = ((-reinterpret_cast<std::uintptr_t>(input)) & 63) / 8;
  const auto first_x = ((-reinterpret_cast<std::uintptr_t>(output)) & 63) / 8;
  const auto end_y = h - (h - first_y) % 4;
  const auto end_x = w - (w - first_x) % 4;
  const auto copy_edge = [&](std::uint64_t y, std::uint64_t first,
                             std::uint64_t end) {
    const auto* src = input + y * 8;
    auto* dst = output + static_cast<std::ptrdiff_t>(y) * dest_row;
    for (auto x = first; x < end; ++x)
      std::memcpy(dst + x * 8,
                  src + static_cast<std::ptrdiff_t>(x) * source_row, 8);
  };
  for (std::uint64_t y = 0; y < first_y; ++y) {
    poll(w);
    copy_edge(y, 0, w);
  }
  for (auto by = first_y; by < end_y; by += 16) {
    const auto limit_y = std::min<std::uint64_t>(end_y, by + 16);
    poll((limit_y - by) * w);
    for (auto y = by; y < limit_y; ++y) {
      copy_edge(y, 0, first_x);
      copy_edge(y, end_x, w);
    }
    for (auto bx = first_x; bx < end_x; bx += 16) {
      const auto limit_x = std::min<std::uint64_t>(end_x, bx + 16);
      for (auto y = by; y < limit_y; y += 4) {
        if constexpr (VectorTiles) {
          const auto* src =
              input + static_cast<std::ptrdiff_t>(bx) * source_row + y * 8;
          auto* dst =
              output + static_cast<std::ptrdiff_t>(y) * dest_row + bx * 8;
          transpose64_span_avx2(src, source_row, dst, dest_row, limit_x - bx,
                                false, false);
          continue;
        }
        for (auto x = bx; x < limit_x; x += 4) {
          const auto* src =
              input + static_cast<std::ptrdiff_t>(x) * source_row + y * 8;
          auto* dst =
              output + static_cast<std::ptrdiff_t>(y) * dest_row + x * 8;
          for (unsigned r = 0; r < 4; ++r)
            for (unsigned c = 0; c < 4; ++c)
              std::memcpy(dst + r * dest_row + c * 8,
                          src + c * source_row + r * 8, 8);
        }
      }
    }
  }
  for (auto y = end_y; y < h; ++y) {
    poll(w);
    copy_edge(y, 0, w);
  }
}
// Gather along source rows and write consecutive output elements. The input
// pitch is a whole number of words and the output is at least four words wide.
// The final four-word store may overlap its predecessor inside the view.
template <unsigned PanelRows, unsigned PanelColumns>
__attribute__((target("avx2"))) inline void transpose64_gather_panel(
    const unsigned char* input, std::ptrdiff_t source_row,
    std::ptrdiff_t source_step, unsigned char* output, std::ptrdiff_t dest_row,
    std::uint64_t height, std::uint64_t width) {
  const auto step = static_cast<int>(source_row / 8);
  const auto offsets = _mm_setr_epi32(0, step, 2 * step, 3 * step);
  for (std::uint64_t by = 0; by < height; by += PanelRows) {
    const auto end_y = std::min<std::uint64_t>(height, by + PanelRows);
    for (std::uint64_t bx = 0; bx < width; bx += PanelColumns) {
      const auto end_x = std::min<std::uint64_t>(width, bx + PanelColumns);
      for (auto y = by; y < end_y; ++y) {
        const auto* src = input + static_cast<std::ptrdiff_t>(y) * source_step;
        auto* dst = output + static_cast<std::ptrdiff_t>(y) * dest_row;
        const auto copy_four = [&](std::uint64_t x) __attribute__((
                                   target("avx2"), always_inline)) {
          const auto* p = src + static_cast<std::ptrdiff_t>(x) * source_row;
          const auto values = _mm256_i32gather_pd(
              reinterpret_cast<const double*>(p), offsets, 8);
          _mm256_storeu_pd(reinterpret_cast<double*>(dst + 8 * x), values);
        };  // NOLINT(readability/braces)
        auto x = bx;
        for (; end_x - x >= 4; x += 4)
          copy_four(x);
        if (x < end_x)
          copy_four(end_x - 4);
      }
    }
  }
}
__attribute__((target("avx2"))) inline void transpose64_span_avx2(
    const unsigned char* input, std::ptrdiff_t source_row,
    unsigned char* output, std::ptrdiff_t dest_row, std::uint64_t width,
    bool reverse, bool gather_rows) {
  if (gather_rows && width >= 64) {
    transpose64_gather_panel<4, 32>(input, source_row, 8,
                                    reverse ? output + 3 * dest_row : output,
                                    reverse ? -dest_row : dest_row, 4, width);
    return;
  }
  for (std::uint64_t x = 0; x < width; x += 4) {
    const auto* src = input + static_cast<std::ptrdiff_t>(x) * source_row;
    const auto a = _mm256_loadu_pd(reinterpret_cast<const double*>(src));
    const auto b =
        _mm256_loadu_pd(reinterpret_cast<const double*>(src + 1 * source_row));
    const auto c =
        _mm256_loadu_pd(reinterpret_cast<const double*>(src + 2 * source_row));
    const auto d =
        _mm256_loadu_pd(reinterpret_cast<const double*>(src + 3 * source_row));
    const auto lo = _mm256_unpacklo_pd(a, b), hi = _mm256_unpackhi_pd(a, b);
    const auto lo2 = _mm256_unpacklo_pd(c, d), hi2 = _mm256_unpackhi_pd(c, d);
    const __m256d cols[] = {_mm256_permute2f128_pd(lo, lo2, 0x20),
                            _mm256_permute2f128_pd(hi, hi2, 0x20),
                            _mm256_permute2f128_pd(lo, lo2, 0x31),
                            _mm256_permute2f128_pd(hi, hi2, 0x31)};
    for (unsigned r = 0; r < 4; ++r) {
      auto* out = output + x * sizeof(double) + r * dest_row;
      _mm256_storeu_pd(reinterpret_cast<double*>(out),
                       cols[reverse ? 3 - r : r]);
    }
  }
}
#endif
#if defined(PS_GEO_SME_TRANSPOSE)
inline bool transpose_sme_available() {
  static const bool enabled = [] {
    int value = 0;
    std::size_t bytes = sizeof(value);
    return sysctlbyname("hw.optional.arm.FEAT_SME", &value, &bytes, nullptr,
                        0) == 0 &&
           bytes == sizeof(value) && value != 0;
  }();
  return enabled;
}
template <unsigned Bytes, unsigned Tile>
__attribute__((target("sme"), always_inline)) inline void load_transpose_slice(
    unsigned slice, svbool_t active,
    const unsigned char* source) __arm_streaming __arm_inout("za") {
  if constexpr (Bytes == 4)
    svld1_hor_za32(Tile, slice, active, source);
  else
    svld1_hor_za64(Tile, slice, active, source);
}
template <unsigned Bytes, unsigned Tile>
__attribute__((target("sme"), always_inline)) inline void store_transpose_slice(
    unsigned slice, svbool_t active,
    unsigned char* dest) __arm_streaming __arm_in("za") {
  if constexpr (Bytes == 4)
    svst1_ver_za32(Tile, slice, active, dest);
  else
    svst1_ver_za64(Tile, slice, active, dest);
}
template <unsigned Bytes, bool FourTiles>
__attribute__((target("sme"), always_inline)) inline void transpose_sme_columns(
    const unsigned char* input, std::ptrdiff_t source_row,
    unsigned char* output, std::ptrdiff_t dest_row, std::uint64_t h,
    std::uint64_t cols, std::uint64_t lanes,
    bool reverse) __arm_streaming __arm_inout("za") {
  const std::ptrdiff_t step =
      reverse ? -static_cast<std::ptrdiff_t>(Bytes) : Bytes;
  const auto pg_x =
      Bytes == 4 ? svwhilelt_b32_u64(0, cols) : svwhilelt_b64_u64(0, cols);
  for (std::uint64_t by = 0; by < h; by += lanes) {
    const auto rows = std::min(h - by, lanes);
    const auto pg_y =
        Bytes == 4 ? svwhilelt_b32_u64(0, rows) : svwhilelt_b64_u64(0, rows);
    const auto* edge =
        input +
        static_cast<std::ptrdiff_t>(by + (reverse ? rows - 1 : 0)) * step;
    for (unsigned j = 0; j < cols; ++j) {
      const auto* source = edge + static_cast<std::ptrdiff_t>(j) * source_row;
      load_transpose_slice<Bytes, 0>(j, pg_y, source);
      if constexpr (FourTiles) {
        const auto pitch = static_cast<std::ptrdiff_t>(lanes) * source_row;
        load_transpose_slice<Bytes, 1>(j, pg_y, source + pitch);
        load_transpose_slice<Bytes, 2>(j, pg_y, source + 2 * pitch);
        load_transpose_slice<Bytes, 3>(j, pg_y, source + 3 * pitch);
      }
    }
    for (unsigned j = 0; j < rows; ++j) {
      auto* dest = output + static_cast<std::ptrdiff_t>(
                                by + (reverse ? rows - j - 1 : j)) *
                                dest_row;
      store_transpose_slice<Bytes, 0>(j, pg_x, dest);
      if constexpr (FourTiles) {
        store_transpose_slice<Bytes, 1>(j, pg_x, dest + lanes * Bytes);
        store_transpose_slice<Bytes, 2>(j, pg_x, dest + 2 * lanes * Bytes);
        store_transpose_slice<Bytes, 3>(j, pg_x, dest + 3 * lanes * Bytes);
      }
    }
  }
}
template <unsigned Bytes>
__attribute__((target("sme"), noinline)) __arm_new(
    "za") __arm_locally_streaming void transpose_sme(const unsigned char* in,
                                                     std::ptrdiff_t source_row,
                                                     unsigned char* out,
                                                     std::ptrdiff_t dest_row,
                                                     std::uint64_t h,
                                                     std::uint64_t w,
                                                     bool reverse) {
  const auto lanes = Bytes == 4 ? svcntw() : svcntd();
  std::uint64_t bx = 0;
  // For non-cache-line row pitches, place four transposed slices next to
  // each other before advancing the destination row.
  if (source_row % 64 || dest_row % 64) {
    for (; w - bx >= 4 * lanes; bx += 4 * lanes) {
      transpose_sme_columns<Bytes, true>(
          in + static_cast<std::ptrdiff_t>(bx) * source_row, source_row,
          out + bx * Bytes, dest_row, h, lanes, lanes, reverse);
    }
  }
  for (; bx < w; bx += lanes) {
    transpose_sme_columns<Bytes, false>(
        in + static_cast<std::ptrdiff_t>(bx) * source_row, source_row,
        out + bx * Bytes, dest_row, h, std::min(w - bx, lanes), lanes, reverse);
  }
}
#endif

}  // namespace ps::plugin_internal::transform
