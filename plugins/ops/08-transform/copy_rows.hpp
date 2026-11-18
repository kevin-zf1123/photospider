// Copyright 2026 Photospider Authors
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
#if __has_include(<arm_sme.h>) && !__is_identifier(__arm_locally_streaming)
#include <arm_sme.h>
#include <sys/sysctl.h>
#define PS_GEO_SME2_COPY 1
#endif
#elif defined(__x86_64__) && defined(__clang__)
#include <immintrin.h>
#define PS_GEO_AVX2_COPY 1
#endif

namespace ps::plugin_internal::transform {
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
#if defined(PS_GEO_AVX2_COPY)
inline bool stream_copy_rows(std::uint64_t rows, std::uint64_t bytes) {
  return bytes >= 1024 && rows > (1024 * 1024 - 1) / bytes;
}
#endif
inline bool use_vector_copy(std::uint64_t rows, std::uint64_t row_bytes,
                            [[maybe_unused]] std::uint64_t min_bytes = 32768) {
#if defined(PS_GEO_SME2_COPY)
  if (row_bytes < 256 || rows <= (min_bytes - 1) / row_bytes)
    return false;
  static const bool available = [] {
    int supported = 0;
    std::size_t size = sizeof(supported);
    return sysctlbyname("hw.optional.arm.FEAT_SME2", &supported, &size, nullptr,
                        0) == 0 &&
           size == sizeof(supported) && supported;
  }();
  return available;
#else
  return row_bytes >= 32 &&
         (row_bytes >= 1024 || rows <= (1536 * 1024 - 1) / row_bytes) &&
         __builtin_cpu_supports("avx2");
#endif
}

#if defined(PS_GEO_SME2_COPY)
// Copy exactly the selected interval, including the predicated last vector.
template <bool NonTemporal, bool StreamInput = false>
__attribute__((target("sme2"), always_inline)) inline void copy_stream_line(
    const unsigned char* src, unsigned char* dst,
    std::uint64_t bytes) __arm_streaming {
  const auto group = 4 * svcntb();
  const auto all = svptrue_c8();
  std::uint64_t x = 0;
  // Ordinary loads can reuse input cache lines. Align the non-temporal
  // destination stores without reading or overwriting bytes outside the row.
  if constexpr (NonTemporal) {
    const auto head = std::min<std::uint64_t>(
        bytes, (-reinterpret_cast<std::uintptr_t>(dst)) & 63);
    while (x < head) {
      const auto count = std::min<std::uint64_t>(svcntb(), head - x);
      const auto active = svwhilelt_b8_u64(0, count);
      svst1_u8(active, dst + x, svld1_u8(active, src + x));
      x += count;
    }
  }
  for (; bytes - x >= group; x += group) {
    if constexpr (StreamInput) {
      static_assert(NonTemporal);
      svstnt1_u8_x4(all, dst + x, svldnt1_u8_x4(all, src + x));
    } else if constexpr (NonTemporal) {
      svstnt1_u8_x4(all, dst + x, svld1_u8_x4(all, src + x));
    } else {
      svst1_u8_x4(all, dst + x, svld1_u8_x4(all, src + x));
    }
  }
  for (; x < bytes; x += svcntb()) {
    const auto active = svwhilelt_b8_u64(x, bytes);
    svst1_u8(active, dst + x, svld1_u8(active, src + x));
  }
}
// Enter streaming mode once for a strip. Predication keeps the final load
// and store inside the row even when the two row pitches differ.
template <bool NonTemporal, bool Indexed>
__attribute__((target("sme2"), noinline)) __arm_locally_streaming void
vector_copy_rows(const unsigned char* input, std::ptrdiff_t input_pitch,
                 unsigned char* output, std::ptrdiff_t output_pitch,
                 std::uint64_t rows, std::uint64_t bytes,
                 const std::int64_t* indices, std::int64_t origin,
                 std::ptrdiff_t offset) {
  // Long crop rows separated by at most one cache line form a nearly
  // continuous read stream. Bypass source allocation on alternate rows.
  const bool alternate_loads =
      NonTemporal && !Indexed && rows >= 2 && bytes >= 4096 &&
      output_pitch > 0 && static_cast<std::uint64_t>(output_pitch) == bytes &&
      input_pitch > output_pitch && input_pitch - output_pitch <= 128;
  for (std::uint64_t y = 0; y < rows; ++y) {
    std::ptrdiff_t row = static_cast<std::ptrdiff_t>(y);
    if constexpr (Indexed) {
      if (indices[y] < 0)
        continue;
      row = indices[y] - origin;
    }
    const auto* src = input + row * input_pitch + offset;
    auto* dst = output + static_cast<std::ptrdiff_t>(y) * output_pitch;
    if (alternate_loads && (y & 1) == 0)
      copy_stream_line<true, true>(src, dst, bytes);
    else
      copy_stream_line<NonTemporal>(src, dst, bytes);
  }
}
template <class T>
__attribute__((target("sme2"), always_inline)) inline svuint8_t splat_pixel(
    T border) __arm_streaming {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &border, sizeof(T));
  if constexpr (sizeof(T) == 8)
    return svreinterpret_u8(svdup_u64(bits));
  else if constexpr (sizeof(T) == 4)
    return svreinterpret_u8(svdup_u32(static_cast<std::uint32_t>(bits)));
  else if constexpr (sizeof(T) == 2)
    return svreinterpret_u8(svdup_u16(static_cast<std::uint16_t>(bits)));
  else
    return svdup_u8(static_cast<std::uint8_t>(bits));
}
// Source is the first byte of the last selected element. Its preceding
// count-1 elements form the entire accessible interval.
template <class T>
__attribute__((target("sme2"), always_inline)) inline void reverse_partial(
    const unsigned char* last, unsigned char* out,
    std::uint64_t count) __arm_streaming {
  const auto active = svwhilelt_b8_u64(0, count * sizeof(T));
  const auto input = svld1_u8(active, last - (count - 1) * sizeof(T));
  svuint8_t reversed;
  if constexpr (sizeof(T) == 8)
    reversed = svreinterpret_u8(
        svtbl_u64(svreinterpret_u64(input), svindex_u64(count - 1, -1)));
  else if constexpr (sizeof(T) == 4)
    reversed = svreinterpret_u8(
        svtbl_u32(svreinterpret_u32(input), svindex_u32(count - 1, -1)));
  else if constexpr (sizeof(T) == 2)
    reversed = svreinterpret_u8(
        svtbl_u16(svreinterpret_u16(input), svindex_u16(count - 1, -1)));
  else
    reversed = svtbl_u8(input, svindex_u8(count - 1, -1));
  svst1_u8(active, out, reversed);
}
template <class T>
__attribute__((target("sme2"), always_inline)) inline void reflected_edge(
    const unsigned char* last, unsigned char* out,
    std::uint64_t count) __arm_streaming {
  const auto lanes = svcntb() / sizeof(T);
  for (std::uint64_t done = 0; done < count; done += lanes)
    reverse_partial<T>(last - done * sizeof(T), out + done * sizeof(T),
                       std::min(lanes, count - done));
}
// Each output element selects its bytes in their original order while the
// element indices descend from the reflected edge's first source element.
template <class T>
__attribute__((target("sme2"), always_inline)) inline svuint8_t
reflected_byte_indices(svuint8_t lane, std::uint8_t first) __arm_streaming {
  const auto all = svptrue_b8();
  const auto element =
      svand_n_u8_x(all, lane, static_cast<std::uint8_t>(~(sizeof(T) - 1)));
  const auto byte = svand_n_u8_x(all, lane, sizeof(T) - 1);
  return svadd_u8_x(all, svsub_u8_x(all, svdup_u8(first), element), byte);
}
template <class T, bool Constant, bool NonTemporal, bool PackEdges = false>
__attribute__((target("sme2"), noinline)) __arm_locally_streaming void
fused_padding(const unsigned char* input, std::ptrdiff_t pitch,
              std::int64_t origin, std::ptrdiff_t middle,
              std::ptrdiff_t left_offset, std::ptrdiff_t right_offset,
              const std::int64_t* rows, unsigned char* output,
              std::ptrdiff_t stride, std::uint64_t h, std::uint64_t left,
              std::uint64_t right, std::uint64_t inner, T border) {
  const auto bytes = (left + right) * sizeof(T) + inner;
  const auto fill = splat_pixel(border);
  const auto vl = svcntb();
  bool packed = false;
  svuint8_t first_indices = svdup_u8(0), last_indices = svdup_u8(0);
  if constexpr (PackEdges) {
    static_assert(!Constant);
    const auto lbytes = left * sizeof(T), rbytes = right * sizeof(T);
    const auto first = static_cast<__int128>(left_offset) - middle;
    const auto last = static_cast<__int128>(right_offset) - middle - inner + vl;
    const auto fits = [vl](__int128 start, std::uint64_t count) {
      return !count ||
             (start >= static_cast<__int128>((count - 1) * sizeof(T)) &&
              start <= static_cast<__int128>(vl - sizeof(T)));
    };
    packed = inner >= 2 * vl && lbytes <= vl && rbytes <= vl &&
             fits(first, left) && fits(last, right);
    if (packed) {
      const auto all = svptrue_b8();
      const auto lane = svindex_u8(0, 1);
      const auto right_lane = svsub_n_u8_x(all, lane, vl - rbytes);
      first_indices = svsel_u8(
          svwhilelt_b8_u64(0, lbytes),
          reflected_byte_indices<T>(lane, static_cast<std::uint8_t>(first)),
          svsub_n_u8_x(all, lane, lbytes));
      last_indices = svsel_u8(svwhilelt_b8_u64(0, vl - rbytes),
                              svadd_n_u8_x(all, lane, rbytes),
                              reflected_byte_indices<T>(
                                  right_lane, static_cast<std::uint8_t>(last)));
    }
  }
  for (std::uint64_t y = 0; y < h; ++y) {
    auto* out = output + static_cast<std::ptrdiff_t>(y) * stride;
    if (rows[y] < 0) {
      auto full = svcreate4_u8(fill, fill, fill, fill);
      for (std::uint64_t x = 0; x < bytes; x += 4 * svcntb())
        svst1_u8_x4(svwhilelt_c8_u64(x, bytes, 4), out + x, full);
      continue;
    }
    const auto* line = input + (rows[y] - origin) * pitch;
    if constexpr (PackEdges) {
      if (packed) {
        // Both table loads are inside the selected contiguous interior. Each
        // store combines a border with the adjacent interior bytes.
        const auto* src = line + middle;
        const auto all = svptrue_b8();
        const auto head = svtbl_u8(svld1_u8(all, src), first_indices);
        const auto tail =
            svtbl_u8(svld1_u8(all, src + inner - vl), last_indices);
        svst1_u8(all, out, head);
        copy_stream_line<NonTemporal>(src + vl - left * sizeof(T), out + vl,
                                      bytes - 2 * vl);
        svst1_u8(all, out + bytes - vl, tail);
        continue;
      }
    }
    copy_stream_line<NonTemporal>(line + middle, out + left * sizeof(T), inner);
    if constexpr (Constant) {
      for (std::uint64_t x = 0; x < left * sizeof(T); x += svcntb())
        svst1_u8(svwhilelt_b8_u64(x, left * sizeof(T)), out + x, fill);
      for (std::uint64_t x = 0; x < right * sizeof(T); x += svcntb())
        svst1_u8(svwhilelt_b8_u64(x, right * sizeof(T)),
                 out + bytes - right * sizeof(T) + x, fill);
    } else {
      reflected_edge<T>(line + left_offset, out, left);
      reflected_edge<T>(line + right_offset, out + bytes - right * sizeof(T),
                        right);
    }
  }
}
#else
__attribute__((target("avx2"), always_inline)) inline void copy_32_bytes(
    const unsigned char* src, unsigned char* dst) {
  _mm256_storeu_si256(
      reinterpret_cast<__m256i*>(dst),
      _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src)));
}
__attribute__((target("avx2"), always_inline)) inline void stream_cache_line(
    const unsigned char* src, unsigned char* dst) {
  for (unsigned j = 0; j < 64; j += 32) {
    const auto value =
        _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + j));
    _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + j), value);
  }
}
// The first and last stores may overlap another store in this row. Both
// copy the same source bytes, and all stores lie within the destination.
template <bool Indexed, bool NonTemporal, bool ReverseRows = false>
__attribute__((target("avx2"))) inline void vector_copy_rows(
    const unsigned char* input, std::ptrdiff_t input_pitch,
    unsigned char* output, std::ptrdiff_t output_pitch, std::uint64_t rows,
    std::uint64_t bytes, const std::int64_t* indices, std::int64_t origin,
    std::ptrdiff_t offset) {
  for (std::uint64_t i = 0; i < rows; ++i) {
    const auto y = ReverseRows ? rows - 1 - i : i;
    std::ptrdiff_t row = static_cast<std::ptrdiff_t>(y);
    if constexpr (Indexed) {
      if (indices[y] < 0)
        continue;
      row = indices[y] - origin;
    }
    const auto* src = input + row * input_pitch + offset;
    auto* dst = output + static_cast<std::ptrdiff_t>(y) * output_pitch;
    if constexpr (NonTemporal) {
      // Only complete, aligned cache lines bypass write allocation.
      const auto head = std::min<std::uint64_t>(
          bytes, (-reinterpret_cast<std::uintptr_t>(dst)) & 63);
      std::memcpy(dst, src, head);
      auto k = head;
      for (; bytes - k >= 128; k += 128) {
        stream_cache_line(src + k, dst + k);
        stream_cache_line(src + k + 64, dst + k + 64);
      }
      if (bytes - k >= 64) {
        stream_cache_line(src + k, dst + k);
        k += 64;
      }
      if (k < bytes)
        std::memcpy(dst + k, src + k, bytes - k);
    } else {
      copy_32_bytes(src, dst);
      std::uint64_t x = 32 - (reinterpret_cast<std::uintptr_t>(dst) & 31);
      for (; bytes - x >= 128; x += 128)
        for (unsigned k = 0; k < 128; k += 32)
          copy_32_bytes(src + x + k, dst + x + k);
      for (; bytes - x >= 32; x += 32)
        copy_32_bytes(src + x, dst + x);
      if (x < bytes)
        copy_32_bytes(src + bytes - 32, dst + bytes - 32);
    }
  }
  if constexpr (NonTemporal)
    _mm_sfence();
}
#endif
template <bool Indexed = false>
inline void copy_row_strip(const unsigned char* src, std::ptrdiff_t src_pitch,
                           unsigned char* dst, std::ptrdiff_t dst_pitch,
                           std::uint64_t rows, std::uint64_t bytes,
                           [[maybe_unused]] std::uint64_t image_rows,
                           const std::int64_t* indices = nullptr,
                           std::int64_t origin = 0, std::ptrdiff_t offset = 0) {
#if defined(PS_GEO_SME2_COPY)
  // Keep planes of up to 4 MiB cacheable, including the boundary.
  if (image_rows > (4 * 1024 * 1024) / bytes)
    vector_copy_rows<true, Indexed>(src, src_pitch, dst, dst_pitch, rows, bytes,
                                    indices, origin, offset);
  else
    vector_copy_rows<false, Indexed>(src, src_pitch, dst, dst_pitch, rows,
                                     bytes, indices, origin, offset);
#else
  if (stream_copy_rows(image_rows, bytes))
    vector_copy_rows<Indexed, true>(src, src_pitch, dst, dst_pitch, rows, bytes,
                                    indices, origin, offset);
  else
    vector_copy_rows<Indexed, false>(src, src_pitch, dst, dst_pitch, rows,
                                     bytes, indices, origin, offset);
#endif
}
#endif
// Each selected element has one intervening element in the source. A full
// vector load also reads the skipped element following its final selection.
// The last packet reads only up to and including the last selected element.
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
#if defined(PS_GEO_SME2_COPY)
#define PS_GEO_SCAN_TARGET \
  __attribute__((target("sme2"), noinline)) __arm_locally_streaming
#else
#define PS_GEO_SCAN_TARGET __attribute__((target("avx2"), noinline))
#endif
template <class T, bool NonTemporal = false>
PS_GEO_SCAN_TARGET void decimate_strip(
    const unsigned char* input, std::ptrdiff_t pitch, unsigned char* output,
    std::ptrdiff_t output_pitch, const std::int64_t* indices,
    std::int64_t origin, std::uint64_t h, std::uint64_t width) {
  for (std::uint64_t y = 0; y < h; ++y) {
    const auto* src = input + (indices[y] - origin) * pitch;
    auto* dst = output + static_cast<std::ptrdiff_t>(y) * output_pitch;
    std::uint64_t x = 0;
#if defined(PS_GEO_SME2_COPY)
    const auto lanes = svcntb() / sizeof(T);
    for (; width - x > 2 * lanes; x += 2 * lanes) {
      const auto v = svld1_u8_x4(svptrue_c8(), src + 2 * x * sizeof(T));
      if constexpr (sizeof(T) == 4) {
        const auto a = svuzp1_u32(svreinterpret_u32(svget4_u8(v, 0)),
                                  svreinterpret_u32(svget4_u8(v, 1)));
        const auto b = svuzp1_u32(svreinterpret_u32(svget4_u8(v, 2)),
                                  svreinterpret_u32(svget4_u8(v, 3)));
        svst1_u8_x2(svptrue_c8(), dst + x * sizeof(T),
                    svcreate2_u8(svreinterpret_u8(a), svreinterpret_u8(b)));
      } else {
        const auto a = svuzp1_u64(svreinterpret_u64(svget4_u8(v, 0)),
                                  svreinterpret_u64(svget4_u8(v, 1)));
        const auto b = svuzp1_u64(svreinterpret_u64(svget4_u8(v, 2)),
                                  svreinterpret_u64(svget4_u8(v, 3)));
        svst1_u8_x2(svptrue_c8(), dst + x * sizeof(T),
                    svcreate2_u8(svreinterpret_u8(a), svreinterpret_u8(b)));
      }
    }
    for (; x < width; x += lanes) {
      const auto bytes = (2 * (width - x) - 1) * sizeof(T);
      const auto* p = src + 2 * x * sizeof(T);
      const auto lo = svld1_u8(svwhilelt_b8_u64(0, bytes), p);
      auto hi = svdup_n_u8(0);
      if (bytes > svcntb())
        hi = svld1_u8(svwhilelt_b8_u64(svcntb(), bytes), p + svcntb());
      const auto active = svwhilelt_b8_u64(0, (width - x) * sizeof(T));
      if constexpr (sizeof(T) == 4)
        svst1_u8(active, dst + x * 4,
                 svreinterpret_u8(
                     svuzp1_u32(svreinterpret_u32(lo), svreinterpret_u32(hi))));
      else
        svst1_u8(active, dst + x * 8,
                 svreinterpret_u8(
                     svuzp1_u64(svreinterpret_u64(lo), svreinterpret_u64(hi))));
    }
#else
    constexpr auto lanes = 32 / sizeof(T);
    if constexpr (NonTemporal) {
      while (x < width &&
             (reinterpret_cast<std::uintptr_t>(dst + x * sizeof(T)) & 31)) {
        std::memcpy(dst + x * sizeof(T), src + 2 * x * sizeof(T), sizeof(T));
        ++x;
      }
    }
    for (; width - x > lanes; x += lanes) {
      const auto* p = src + 2 * x * sizeof(T);
      const auto a = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
      const auto b =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p + 32));
      __m256i v;
      if constexpr (sizeof(T) == 4)
        v = _mm256_castps_si256(_mm256_shuffle_ps(_mm256_castsi256_ps(a),
                                                  _mm256_castsi256_ps(b),
                                                  _MM_SHUFFLE(2, 0, 2, 0)));
      else
        v = _mm256_unpacklo_epi64(a, b);
      const auto packed = _mm256_permute4x64_epi64(v, _MM_SHUFFLE(3, 1, 2, 0));
      auto* out = reinterpret_cast<__m256i*>(dst + x * sizeof(T));
      if constexpr (NonTemporal)
        _mm256_stream_si256(out, packed);
      else
        _mm256_storeu_si256(out, packed);
    }
    for (; x < width; ++x)
      std::memcpy(dst + x * sizeof(T), src + 2 * x * sizeof(T), sizeof(T));
#endif
  }
#if defined(PS_GEO_AVX2_COPY)
  if constexpr (NonTemporal)
    _mm_sfence();
#endif
}
#endif
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
#if defined(PS_GEO_AVX2_COPY)
template <bool Streaming>
__attribute__((target("avx2"), always_inline)) inline void store_expanded_pair(
    unsigned char* out, __m256i first, __m256i second) {
  auto* dst = reinterpret_cast<__m256i*>(out);
  if constexpr (Streaming) {
    _mm256_stream_si256(dst, first);
    _mm256_stream_si256(dst + 1, second);
  } else {
    _mm256_storeu_si256(dst, first);
    _mm256_storeu_si256(dst + 1, second);
  }
}
#endif
template <class T, bool Streaming = false>
PS_GEO_SCAN_TARGET void expand_rows(const unsigned char* src,
                                    unsigned char* out, std::ptrdiff_t row,
                                    const std::int64_t* indices,
                                    std::int64_t source_y,
                                    std::ptrdiff_t input_row, std::uint64_t h,
                                    std::uint64_t pairs) {
  for (std::uint64_t y = 0; y < h;) {
    const auto sy = indices[y];
    const auto* line = src + (sy - source_y) * input_row;
    auto* first = out + static_cast<std::ptrdiff_t>(y) * row;
    const bool twice = y + 1 < h && indices[y + 1] == sy;
    auto* second = twice ? first + row : first;
    const auto copy_pair = [&](std::uint64_t i) {
      T value;
      std::memcpy(&value, line + i * sizeof(T), sizeof(value));
      const T pair[2] = {value, value};
      std::memcpy(first + 2 * i * sizeof(T), pair, sizeof(pair));
      if (twice)
        std::memcpy(second + 2 * i * sizeof(T), pair, sizeof(pair));
    };
    std::uint64_t i = 0;
#if defined(PS_GEO_AVX2_COPY)
    constexpr auto lanes = 32 / sizeof(T);
    if constexpr (Streaming) {
      // Start each 64-byte store pair on a cache line in the first row.
      // The row pitch guarantees at least 32-byte alignment in the second.
      while (
          i < pairs &&
          (reinterpret_cast<std::uintptr_t>(first + 2 * i * sizeof(T)) & 63)) {
        copy_pair(i);
        ++i;
      }
    }
    for (; pairs - i >= lanes; i += lanes) {
      const auto v = _mm256_loadu_si256(
          reinterpret_cast<const __m256i*>(line + i * sizeof(T)));
      __m256i lo, hi;
      if constexpr (sizeof(T) == 4) {
        lo = _mm256_unpacklo_epi32(v, v);
        hi = _mm256_unpackhi_epi32(v, v);
      } else {
        lo = _mm256_unpacklo_epi64(v, v);
        hi = _mm256_unpackhi_epi64(v, v);
      }
      const auto a = _mm256_permute2x128_si256(lo, hi, 0x20);
      const auto b = _mm256_permute2x128_si256(lo, hi, 0x31);
      auto* p = first + 2 * i * sizeof(T);
      auto* q = second + 2 * i * sizeof(T);
      store_expanded_pair<Streaming>(p, a, b);
      if (twice)
        store_expanded_pair<Streaming>(q, a, b);
    }
#else
    const auto lanes = svcntb() / sizeof(T);
    for (; pairs - i >= lanes; i += lanes) {
      const auto v = svld1_u8(svptrue_b8(), line + i * sizeof(T));
      svuint8x2_t result;
      if constexpr (sizeof(T) == 4) {
        const auto x = svreinterpret_u32(v);
        result = svcreate2_u8(svreinterpret_u8(svzip1_u32(x, x)),
                              svreinterpret_u8(svzip2_u32(x, x)));
      } else {
        const auto x = svreinterpret_u64(v);
        result = svcreate2_u8(svreinterpret_u8(svzip1_u64(x, x)),
                              svreinterpret_u8(svzip2_u64(x, x)));
      }
      svst1_u8_x2(svptrue_c8(), first + 2 * i * sizeof(T), result);
      if (twice)
        svst1_u8_x2(svptrue_c8(), second + 2 * i * sizeof(T), result);
    }
#endif
    for (; i < pairs; ++i)
      copy_pair(i);
    y += 1 + twice;
  }
#if defined(PS_GEO_AVX2_COPY)
  // Publish the whole strip before the caller can poll or return its output.
  if constexpr (Streaming)
    _mm_sfence();
#endif
}
#endif
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
#if defined(PS_GEO_SME2_COPY)
template <unsigned Bytes>
__attribute__((target("sme2"), always_inline)) inline svuint8_t reverse_vector(
    svuint8_t v) __arm_streaming {
  if constexpr (Bytes == 8)
    return svreinterpret_u8(svrev_u64(svreinterpret_u64(v)));
  else if constexpr (Bytes == 4)
    return svreinterpret_u8(svrev_u32(svreinterpret_u32(v)));
  else if constexpr (Bytes == 2)
    return svreinterpret_u8(svrev_u16(svreinterpret_u16(v)));
  else
    return svrev_u8(v);
}
#endif
template <class T, bool NonTemporal, bool ForwardInput = false>
PS_GEO_SCAN_TARGET void reverse_strip(const unsigned char* input,
                                      std::ptrdiff_t in_stride,
                                      unsigned char* output,
                                      std::ptrdiff_t out_stride,
                                      std::uint64_t h, std::uint64_t bytes) {
#if defined(PS_GEO_SME2_COPY)
  const auto vl = svcntb(), group = vl * 4;
  const auto all = svptrue_c8();
#endif
  for (std::uint64_t y = 0; y < h; ++y) {
    const auto* end =
        input + static_cast<std::ptrdiff_t>(y) * in_stride + sizeof(T);
    auto* out = output + static_cast<std::ptrdiff_t>(y) * out_stride;
    std::uint64_t x = 0;
#if defined(PS_GEO_SME2_COPY)
    for (; bytes - x >= group; x += group) {
      const auto v = svld1_u8_x4(all, end - x - group);
      const auto value =
          svcreate4_u8(reverse_vector<sizeof(T)>(svget4_u8(v, 3)),
                       reverse_vector<sizeof(T)>(svget4_u8(v, 2)),
                       reverse_vector<sizeof(T)>(svget4_u8(v, 1)),
                       reverse_vector<sizeof(T)>(svget4_u8(v, 0)));
      if constexpr (NonTemporal)
        svstnt1_u8_x4(all, out + x, value);
      else
        svst1_u8_x4(all, out + x, value);
    }
    for (; bytes - x >= vl; x += vl)
      svst1_u8(svptrue_b8(), out + x,
               reverse_vector<sizeof(T)>(svld1_u8(svptrue_b8(), end - x - vl)));
    if (x < bytes)
      reverse_partial<T>(end - x - sizeof(T), out + x, (bytes - x) / sizeof(T));
#else
    // The output is element-aligned. Peel complete pixels until the
    // subsequent streaming stores can write aligned 32-byte vectors.
    while (x < bytes && (reinterpret_cast<std::uintptr_t>(out + x) & 31)) {
      std::memcpy(out + x, end - x - sizeof(T), sizeof(T));
      x += sizeof(T);
    }
    const auto bulk = (bytes - x) & ~std::uint64_t{31};
    for (std::uint64_t k = 0; k < bulk; k += 32) {
      const auto i = x + (ForwardInput ? bulk - 32 - k : k);
      const auto v =
          _mm256_loadu_si256(reinterpret_cast<const __m256i*>(end - i - 32));
      __m256i reversed;
      if constexpr (sizeof(T) == 8)
        reversed = _mm256_permute4x64_epi64(v, _MM_SHUFFLE(0, 1, 2, 3));
      else
        reversed = _mm256_permutevar8x32_epi32(
            v, _mm256_setr_epi32(7, 6, 5, 4, 3, 2, 1, 0));
      _mm256_stream_si256(reinterpret_cast<__m256i*>(out + i), reversed);
    }
    x += bulk;
    for (; x < bytes; x += sizeof(T))
      std::memcpy(out + x, end - x - sizeof(T), sizeof(T));
#endif
  }
#if defined(PS_GEO_AVX2_COPY)
  _mm_sfence();
#endif
}

#endif
#undef PS_GEO_SCAN_TARGET
}  // namespace ps::plugin_internal::transform
