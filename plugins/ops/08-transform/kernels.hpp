// Copyright 2026 Photospider Authors
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <memory_resource>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(__SSE2__)
#include <immintrin.h>
#endif

#include "08-transform/common.hpp"
#include "08-transform/copy_rows.hpp"
#include "08-transform/resize_runs.hpp"
#include "08-transform/transpose_tiles.hpp"

namespace ps::plugin_internal::transform {
template <class T>
struct Plane {
  using Byte = std::conditional_t<std::is_const_v<T>, const unsigned char,
                                  unsigned char>;
  Byte* data = nullptr;
  std::ptrdiff_t row = 0, column = sizeof(T);
  std::int64_t origin_y = 0, origin_x = 0;
  std::remove_const_t<T> get(std::int64_t y, std::int64_t x) const {
    std::remove_const_t<T> value;
    std::memcpy(&value, data + (y - origin_y) * row + (x - origin_x) * column,
                sizeof(T));
    return value;
  }
  void put(std::uint64_t y, std::uint64_t x, T value) const {
    std::memcpy(data + static_cast<std::ptrdiff_t>(y) * row +
                    static_cast<std::ptrdiff_t>(x) * column,
                &value, sizeof(T));
  }
};
template <class T>
struct ImageReader {
  const Kernel& kernel;
  const ps_kernel_invocation_v8& invocation;
  unsigned port, member;
  std::uint64_t channel;
  const generation::ReadGroup& group;
  const bool regular, complete, single;
  const std::uint64_t extent, columns;
  const unsigned shift;
  mutable TileIndex previous = UINT64_MAX;
  mutable const unsigned char* data = nullptr;
  mutable std::ptrdiff_t row = 0, column = 0;
  mutable std::int64_t origin_y = 0, origin_x = 0;
  ImageReader(const Kernel& k, const ps_kernel_invocation_v8& inv, unsigned p,
              unsigned m, std::uint64_t c)
      : kernel(k),
        invocation(inv),
        port(p),
        member(m),
        channel(c),
        group(k.groups[k.input_base[p] + m]),
        regular(group.grid.height_axis() == 0 && group.grid.width_axis() == 1 &&
                group.grid.batch_axis_mask() == 0),
        complete(group.slots.size() == group.grid.tile_count()),
        single(group.slots.size() == 1),
        extent(group.grid.tile_extent()),
        columns(group.grid.tile_columns()),
        shift(static_cast<unsigned>(__builtin_ctzll(extent))) {
    if (single)
      select(0, group.slots.front().first);
  }
  void select(std::size_t index, TileIndex tile) const {
    const auto& view = invocation.inputs[group.slots[index].second];
    const auto& layout = *view.layout;
    const Coordinate first{layout.origin[0], layout.origin[1], channel};
    data = static_cast<const unsigned char*>(view.allocation) +
           generation::offset(layout, view.byte_offset, first);
    row = layout.strides[0];
    column = layout.strides[1];
    origin_y = layout.origin[0];
    origin_x = layout.origin[1];
    previous = tile;
  }
  void locate(std::int64_t y, std::int64_t x) const {
    if (single)
      return;
    const Coordinate at{static_cast<std::uint64_t>(y),
                        static_cast<std::uint64_t>(x), channel};
    const auto tile = regular
                          ? (static_cast<std::uint64_t>(y) >> shift) * columns +
                                (static_cast<std::uint64_t>(x) >> shift)
                          : fixed_tensor::input_tile(group.grid, at);
    if (tile != previous) {
      const auto index =
          complete ? static_cast<std::size_t>(tile)
                   : static_cast<std::size_t>(
                         std::lower_bound(group.slots.begin(),
                                          group.slots.end(), tile,
                                          [](const auto& a, TileIndex b) {
                                            return a.first < b;
                                          }) -
                         group.slots.begin());
      select(index, tile);
    }
  }
  T get(std::int64_t y, std::int64_t x) const {
    locate(y, x);
    T result;
    std::memcpy(&result, data + (y - origin_y) * row + (x - origin_x) * column,
                sizeof(T));
    return result;
  }
};
template <class T>
std::array<T, 4> source_quad(const Plane<const T>& source, std::int64_t y,
                             std::int64_t x, unsigned mask) {
  const auto* base = source.data + (y - source.origin_y) * source.row +
                     (x - source.origin_x) * source.column;
  std::array<T, 4> result{};
  if (mask & 1)
    std::memcpy(&result[0], base, sizeof(T));
  if (mask & 2)
    std::memcpy(&result[1], base + source.column, sizeof(T));
  if (mask & 4)
    std::memcpy(&result[2], base + source.row, sizeof(T));
  if (mask & 8)
    std::memcpy(&result[3], base + source.row + source.column, sizeof(T));
  return result;
}
template <class T>
std::array<T, 4> source_quad(const ImageReader<T>& source, std::int64_t y,
                             std::int64_t x, unsigned mask) {
  // A neighborhood wholly inside one source tile needs one tile lookup.
  if (source.single ||
      (source.regular &&
       ((static_cast<std::uint64_t>(x) & (source.extent - 1)) + 1 <
            source.extent ||
        !(mask & 10)) &&
       ((static_cast<std::uint64_t>(y) & (source.extent - 1)) + 1 <
            source.extent ||
        !(mask & 12)))) {
    // Locate a required sample without loading it twice.
    if (mask & 1)
      source.locate(y, x);
    else if (mask & 2)
      source.locate(y, x + 1);
    else if (mask & 4)
      source.locate(y + 1, x);
    else
      source.locate(y + 1, x + 1);
    const Plane<const T> view{source.data, source.row, source.column,
                              source.origin_y, source.origin_x};
    return source_quad(view, y, x, mask);
  }
  std::array<T, 4> result{};
  if (mask & 1)
    result[0] = source.get(y, x);
  if (mask & 2)
    result[1] = source.get(y, x + 1);
  if (mask & 4)
    result[2] = source.get(y + 1, x);
  if (mask & 8)
    result[3] = source.get(y + 1, x + 1);
  return result;
}
template <class T>
struct PlaneRow {
  const unsigned char* data;
  std::ptrdiff_t column;
  std::int64_t origin;
  T get(std::int64_t x) const {
    T value;
    std::memcpy(&value, data + (x - origin) * column, sizeof(T));
    return value;
  }
};
template <class T>
PlaneRow<T> source_row(const Plane<const T>& source, std::uint64_t y) {
  return {source.data +
              (static_cast<std::int64_t>(y) - source.origin_y) * source.row,
          source.column, source.origin_x};
}
template <class T>
struct TiledRow {
  const ImageReader<T>& source;
  std::uint64_t y, tile_row;
  mutable std::uint64_t previous = UINT64_MAX;
  mutable const unsigned char* data = nullptr;
  mutable std::ptrdiff_t column = 0;
  mutable std::int64_t origin = 0;
  void locate(std::int64_t x) const {
    const auto tile =
        tile_row + (static_cast<std::uint64_t>(x) >> source.shift);
    if (tile != previous) {
      const auto& group = source.group;
      const auto index =
          source.complete
              ? static_cast<std::size_t>(tile)
              : static_cast<std::size_t>(
                    std::lower_bound(group.slots.begin(), group.slots.end(),
                                     tile,
                                     [](const auto& a, TileIndex b) {
                                       return a.first < b;
                                     }) -
                    group.slots.begin());
      const auto& view = source.invocation.inputs[group.slots[index].second];
      const auto& l = *view.layout;
      data = static_cast<const unsigned char*>(view.allocation) +
             generation::offset(l, view.byte_offset,
                                Coordinate{y, l.origin[1], source.channel});
      column = l.strides[1];
      origin = l.origin[1];
      previous = tile;
    }
  }
  T get(std::int64_t x) const {
    if (!source.regular)
      return source.get(y, x);
    locate(x);
    T value;
    std::memcpy(&value, data + (x - origin) * column, sizeof(T));
    return value;
  }
};
template <class T>
TiledRow<T> source_row(const ImageReader<T>& source, std::uint64_t y) {
  return {source, y, (y >> source.shift) * source.columns};
}
template <class T, class F>
void with_row_range(const PlaneRow<T>& source, std::uint64_t, std::uint64_t,
                    F fn) {
  fn(source);
}
template <class T, class F>
void with_row_range(const TiledRow<T>& source, std::uint64_t first,
                    std::uint64_t last, F fn) {
  if (source.source.regular &&
      (first >> source.source.shift) == (last >> source.source.shift)) {
    source.locate(first);
    fn(PlaneRow<T>{source.data, source.column, source.origin});
  } else {
    fn(source);
  }
}
template <class T, class F>
void with_image(const Kernel& kernel, const ps_kernel_invocation_v8& invocation,
                unsigned port, unsigned member, std::uint64_t channel, F fn) {
  const auto& group = kernel.groups[kernel.input_base[port] + member];
  if (group.slots.size() == 1) {
    const auto& view = invocation.inputs[group.slots[0].second];
    const auto& l = *view.layout;
    const Coordinate at{l.origin[0], l.origin[1], channel};
    Plane<const T> plane{static_cast<const unsigned char*>(view.allocation) +
                             generation::offset(l, view.byte_offset, at),
                         l.strides[0], l.strides[1],
                         static_cast<std::int64_t>(l.origin[0]),
                         static_cast<std::int64_t>(l.origin[1])};
    fn(plane);
  } else {
    fn(ImageReader<T>{kernel, invocation, port, member, channel});
  }
}
template <class T>
Plane<T> output_plane(const ps_kernel_mutable_view_v8& view,
                      std::uint64_t channel = 0) {
  const auto& l = *view.layout;
  const Coordinate at{l.origin[0], l.origin[1], channel};
  return {static_cast<unsigned char*>(view.allocation) +
              generation::offset(l, view.byte_offset, at),
          l.strides[0], l.strides[1]};
}
struct AxisPlan {
  struct Span {
    std::size_t first, count;
    std::uint64_t minimum, maximum;
  };
  struct Run {
    std::uint64_t first, count;
    std::int64_t index, step;
  };
  struct Pair {
    std::int64_t first, second;
    double a, b;
  };
  struct Packet {
    std::size_t count;
    std::uint64_t minimum, maximum;
    std::uint8_t pair_step = 0;
    std::uint16_t linear_run = 0;
    // Number of adjacent four-tap packets, starting at the run head.
    std::uint16_t cubic_run = 0;
    std::uint8_t source_step = 0, odd_offset = 0;
    std::uint8_t phase_count[2]{};
    std::size_t weights = 0;
  };
  struct RowWindow {
    std::uint64_t first = UINT64_MAX, past = 0, mask = 7;
    void include(std::uint64_t minimum, std::uint64_t maximum) {
      if (minimum == UINT64_MAX) {
        mask = UINT64_MAX;
        return;
      }
      first = std::min(first, minimum);
      past = std::max(past, maximum + 1);
      // The lowest live row must survive computing the highest row so far,
      // including at reflected or wrapped boundaries.
      if (past - 1 - minimum >= 8)
        mask = UINT64_MAX;
    }
    std::uint64_t slot(std::uint64_t index) const {
      return (index - first) & mask;
    }
  };
  RowWindow full_window;
  // Adjacent unit and two-tap phases can share both source rows.
  std::array<AreaRun, 8> area_runs;
  unsigned area_run_count = 0;
  std::uint64_t area_packets = 0, mixed_y_pairs = 0;
  std::size_t cubic_first = 0;
  bool area_runs_complete = true;
  std::uint64_t linear_row_pairs = 0;
  std::uint64_t decimating_packets = 0;
  bool exact_right_products = true;
  static int pair_distance(const Pair& a, const Pair& b) {
    if (a.b == 0 || b.b == 0 || a.first < 0 || b.first < a.first ||
        b.first - a.first > 2 || a.second <= a.first || b.second <= b.first ||
        a.second - a.first != 1 || b.second - b.first != 1)
      return -1;
    return static_cast<int>(b.first - a.first);
  }
  static bool mixed_pair(const Pair& a, const Pair& b) {
    if ((a.b == 0) == (b.b == 0))
      return false;
    const auto& pair = a.b == 0 ? b : a;
    const auto unit = a.b == 0 ? a.first : b.first;
    return pair.first >= 0 && pair.second > pair.first &&
           pair.second - pair.first == 1 &&
           (unit == pair.first || unit == pair.second);
  }
  void record_area_packet(const Packet& p, std::uint64_t x) {
    if (!area_runs_complete || p.source_step != 1 ||
        p.phase_count[0] + p.phase_count[1] != 3)
      return;
    const bool unit_first = p.phase_count[0] == 1;
    const auto source =
        static_cast<std::int64_t>(p.minimum + (unit_first ? p.odd_offset : 0));
    const auto unit =
        static_cast<std::int64_t>(p.minimum + (unit_first ? 0 : p.odd_offset));
    if (unit < source || unit - source > 1)
      return;
    const bool right = unit != source;
    const auto weights = p.weights + (unit_first ? 4 : 0);
    ++area_packets;
    if (area_run_count) {
      auto& previous = area_runs[area_run_count - 1];
      if (previous.x + previous.groups * 8 == x &&
          previous.unit_first == unit_first && previous.unit_right == right &&
          previous.source + static_cast<std::int64_t>(4 * previous.groups) ==
              source &&
          previous.weights + 12 * previous.groups == weights) {
        ++previous.groups;
        return;
      }
    }
    if (area_run_count == area_runs.size()) {
      area_runs_complete = false;
      return;
    }
    area_runs[area_run_count++] = {x, 1, source, weights, unit_first, right};
  }
  std::uint64_t linear_packets = 0;
  bool pack_weights = true;
  std::size_t longest_span = 0;
  std::pmr::vector<double> packet_weights;
  std::pmr::vector<Packet> packets;
  std::pmr::vector<Pair> pairs;
  // Nearest upsampling can repeat each index twice, with one extra sample
  // at an odd-size boundary. Recognize the full sequence during preparation.
  bool duplicate_prefix = true;
  std::uint64_t extra_duplicate = UINT64_MAX;
  bool all_pairs = true, half_pairs = true, all_unit = true;
  bool pairs_or_unit = true, quarter_pairs = true;
  bool all_taps_nonzero = true, has_constant = false, has_pair_packets = false;
  std::pmr::vector<std::int64_t> indices;
  std::pmr::vector<Run> runs;
  std::pmr::vector<Tap> taps;
  std::pmr::vector<Span> spans;
  explicit AxisPlan(
      std::pmr::memory_resource* memory = std::pmr::get_default_resource())
      : packet_weights(memory),
        packets(memory),
        pairs(memory),
        indices(memory),
        runs(memory),
        taps(memory),
        spans(memory) {}
  static unsigned __int128 storage_bytes(std::uint64_t count,
                                         std::uint64_t tap_count,
                                         bool pack = false) {
    return static_cast<unsigned __int128>(count) *
               (sizeof(Pair) + sizeof(std::int64_t) + sizeof(Run) +
                sizeof(Span)) +
           static_cast<unsigned __int128>(tap_count) * sizeof(Tap) +
           (pack ? std::min<unsigned __int128>(
                       tap_count,
                       static_cast<unsigned __int128>(count / 8) * 96) *
                       sizeof(double)
                 : 0) +
           static_cast<unsigned __int128>(count / 8) * sizeof(Packet);
  }
  void reserve(std::uint64_t count, std::uint64_t tap_count,
               bool pack = false) {
    pack_weights = pack;
    if (pack)
      packet_weights.reserve(std::min<unsigned __int128>(
          tap_count, static_cast<unsigned __int128>(count / 8) * 96));
    packets.reserve(count / 8);
    pairs.reserve(count);
    indices.reserve(count);
    runs.reserve(count);
    taps.reserve(tap_count);
    spans.reserve(count);
  }
  template <class Values>
  void append(const Values& values) {
    const auto first = taps.size();
    taps.insert(taps.end(), values.begin(), values.end());
    finish_span(first);
  }
  void append(std::initializer_list<Tap> values) {
    const auto first = taps.size();
    taps.insert(taps.end(), values.begin(), values.end());
    finish_span(first);
  }
  void finish_span(std::size_t first) {
    const auto* values = taps.data() + first;
    const auto count = taps.size() - first;
    longest_span = std::max(longest_span, count);
    std::uint64_t minimum = UINT64_MAX, maximum = 0;
    for (auto i = first; i < taps.size(); ++i) {
      const auto& tap = taps[i];
      all_taps_nonzero &= tap.weight != 0;
      has_constant |= tap.constant;
      if (!tap.constant) {
        minimum = std::min(minimum, tap.index);
        maximum = std::max(maximum, tap.index);
      }
    }
    const bool pair =
        count == 2 && values[0].weight != 0 && values[1].weight != 0;
    if (pair && exact_right_products) {
      std::uint64_t bits;
      std::memcpy(&bits, &values[1].weight, sizeof(bits));
      exact_right_products = values[1].weight >= 0x1p-128 &&
                             values[1].weight <= 1. &&
                             !(bits & UINT64_C(0xffffff));
    }
    const bool half =
        pair && !values[0].constant && !values[1].constant &&
        values[0].weight == .5 && values[1].weight == .5 &&
        values[1].index == values[0].index + 1 &&
        (pairs.empty() ||
         values[0].index == static_cast<std::uint64_t>(pairs.back().first + 2));
    const bool unit = count == 1 && values[0].weight == 1;
    const bool endpoint =
        pair && !values[0].constant && !values[1].constant &&
        values[0].index == values[1].index &&
        (values[0].weight == .25 || values[0].weight == .75) &&
        values[1].weight == 1 - values[0].weight;
    bool quarter = false;
    if (pair && !values[0].constant && !values[1].constant &&
        values[1].index == values[0].index + 1 &&
        (values[0].weight == .25 || values[0].weight == .75) &&
        values[1].weight == 1 - values[0].weight) {
      quarter = true;
      if (!pairs.empty()) {
        const auto& previous = pairs.back();
        if (previous.b == 0 || previous.first == previous.second)
          quarter =
              pairs.size() == 1 && previous.first >= 0 &&
              (previous.b == 0 || previous.a == .25) &&
              values[0].index == static_cast<std::uint64_t>(previous.first) &&
              values[0].weight == .75;
        else
          quarter = previous.first >= 0 && values[0].weight == 1 - previous.a &&
                    values[0].index ==
                        static_cast<unsigned __int128>(previous.first) +
                            (previous.a == .25);
      }
    } else if ((unit || endpoint) && !values[0].constant) {
      quarter = pairs.empty() ||
                (pairs.back().a == .25 && pairs.back().first >= 0 &&
                 pairs.back().first != pairs.back().second &&
                 (!endpoint || values[0].weight == .75) &&
                 values[0].index ==
                     static_cast<unsigned __int128>(pairs.back().first) + 1);
    }
    quarter_pairs &= quarter;
    all_pairs &= pair;
    pairs_or_unit &= pair || unit;
    half_pairs &= half;
    all_unit &= unit;
    pairs.push_back(
        pair ? Pair{values[0].constant
                        ? -1
                        : static_cast<std::int64_t>(values[0].index),
                    values[1].constant
                        ? -1
                        : static_cast<std::int64_t>(values[1].index),
                    values[0].weight, values[1].weight}
        : unit ? Pair{values[0].constant
                          ? -1
                          : static_cast<std::int64_t>(values[0].index),
                      0, 1, 0}
               : Pair{});
    const std::int64_t index = count == 1 && !values[0].constant
                                   ? static_cast<std::int64_t>(values[0].index)
                                   : -1;
    if (duplicate_prefix) {
      const auto position = indices.size();
      if (!position) {
        duplicate_prefix = index >= 0;
      } else {
        const auto shift = extra_duplicate != UINT64_MAX;
        const auto offset = (position - shift) / 2;
        const auto diff = index >= 0
                              ? static_cast<std::uint64_t>(index) -
                                    static_cast<std::uint64_t>(indices.front())
                              : UINT64_MAX;
        if (diff != offset) {
          if (!shift && !(position % 2) && diff == offset - 1)
            extra_duplicate = position - 2;
          else
            duplicate_prefix = false;
        }
      }
    }
    bool added = false;
    if (!runs.empty()) {
      auto& last = runs.back();
      if (index < 0 && last.index < 0) {
        ++last.count;
        added = true;
      } else if (index >= 0 && last.index >= 0) {
        const auto delta = index - last.index;
        if (last.count == 1) {
          last.step = delta;
          ++last.count;
          added = true;
        } else if (delta == static_cast<__int128>(last.step) * last.count) {
          ++last.count;
          added = true;
        }
      }
    }
    if (!added)
      runs.push_back({indices.size(), 1, index, 0});
    full_window.include(minimum, maximum);
    if (pairs_or_unit && pairs.size() % 2 == 0) {
      mixed_y_pairs += mixed_pair(pairs[pairs.size() - 2], pairs.back());
      linear_row_pairs +=
          pair_distance(pairs[pairs.size() - 2], pairs.back()) >= 0;
    }
    indices.push_back(index);
    spans.push_back({first, count, minimum, maximum});
    if (spans.size() % 8 == 0) {
      const auto begin = spans.size() - 8;
      Packet packet{spans[begin].count, UINT64_MAX, 0};
      for (unsigned lane = 0; lane < 8; ++lane) {
        const auto& span = spans[begin + lane];
        if (span.count != packet.count)
          packet.count = 0;
        packet.minimum = std::min(packet.minimum, span.minimum);
        packet.maximum = std::max(packet.maximum, span.maximum);
      }
      const auto base = indices[begin];
      const auto step = static_cast<__int128>(indices[begin + 1]) - base;
      if (base >= 0 && (step == 1 || step == 2)) {
        bool matches = true;
        for (unsigned lane = 0; lane < 8; ++lane)
          matches &= indices[begin + lane] == static_cast<__int128>(base) +
                                                  3 * (lane / 2) +
                                                  (lane % 2) * step;
        if (matches) {
          packet.pair_step = static_cast<unsigned>(step);
          has_pair_packets = true;
        }
      }
      // Consecutive taps and a regular source step per pair of outputs let
      // the horizontal pass reuse source addresses across all filter taps.
      const std::size_t counts[2] = {spans[begin].count,
                                     spans[begin + 1].count};
      if (pack_weights && std::min(counts[0], counts[1]) >= 1 &&
          std::max(counts[0], counts[1]) <= 12 &&
          std::max(counts[0], counts[1]) >= 2 && !has_constant &&
          all_taps_nonzero) {
        const auto source = this->begin(begin)[0].index;
        const auto odd = this->begin(begin + 1)[0].index - source;
        const auto step = this->begin(begin + 2)[0].index - source;
        bool regular = step >= 1 && step <= 4 && odd <= step;
        for (unsigned lane = 0; regular && lane < 8; ++lane) {
          const auto* samples = this->begin(begin + lane);
          if (spans[begin + lane].count != counts[lane % 2]) {
            regular = false;
            break;
          }
          const auto base = source + step * (lane / 2) + odd * (lane % 2);
          for (std::size_t j = 0; j < counts[lane % 2]; ++j)
            regular &= samples[j].index == base + j;
        }
        if (regular) {
          packet.source_step = static_cast<std::uint8_t>(step);
          packet.odd_offset = static_cast<std::uint8_t>(odd);
          packet.weights = packet_weights.size();
          for (unsigned phase = 0; phase < 2; ++phase) {
            packet.phase_count[phase] =
                static_cast<std::uint8_t>(counts[phase]);
            for (std::size_t j = 0; j < counts[phase]; ++j)
              for (unsigned lane = phase; lane < 8; lane += 2)
                packet_weights.push_back(this->begin(begin + lane)[j].weight);
          }
        }
      }
      if (packet.phase_count[0] == 2 && packet.phase_count[1] == 2 &&
          ((packet.source_step == 1 && packet.odd_offset <= 1) ||
           (packet.source_step == 3 &&
            (packet.odd_offset == 1 || packet.odd_offset == 2)))) {
        packet.linear_run = 1;
        if (!packets.empty()) {
          const auto& prev = packets.back();
          if (prev.linear_run && prev.source_step == packet.source_step &&
              prev.odd_offset == packet.odd_offset &&
              prev.minimum + 4 * prev.source_step == packet.minimum &&
              prev.weights + 16 == packet.weights &&
              prev.linear_run < UINT16_MAX)
            packet.linear_run = prev.linear_run + 1;
        }
        ++linear_packets;
        if (packet.source_step == 3)
          ++decimating_packets;
      }
      if (packet.source_step == 3 &&
          (packet.odd_offset == 1 || packet.odd_offset == 2) &&
          packet.phase_count[0] == 4 && packet.phase_count[1] == 4) {
        packet.cubic_run = 1;
        if (!packets.empty() && packets.back().cubic_run &&
            packets.back().odd_offset == packet.odd_offset &&
            packets.back().minimum + 12 == packet.minimum &&
            packets.back().weights + 32 == packet.weights &&
            packets[cubic_first].cubic_run < UINT16_MAX)
          ++packets[cubic_first].cubic_run;
        else
          cubic_first = packets.size();
      }
      record_area_packet(packet, begin);
      packets.push_back(packet);
    }
  }
  const Tap* begin(std::uint64_t i) const {
    return taps.data() + spans[i].first;
  }
  RowWindow row_window(std::uint64_t first_output, std::uint64_t count) const {
    RowWindow window;
    if (first_output == 0 && count == spans.size()) {
      window = full_window;
    } else {
      for (std::uint64_t i = 0; i < count; ++i) {
        const auto& span = spans[first_output + i];
        window.include(span.minimum, span.maximum);
      }
    }
    window.first = std::min(window.first, window.past);
    if (count < 4 || longest_span > 8 || has_constant)
      window.mask = UINT64_MAX;
    return window;
  }
};

template <class T>
void reverse_row(const unsigned char* src, unsigned char* dst,
                 std::uint64_t n) {
  if (!n)
    return;
  const auto* end = src + sizeof(T);
  auto* out = dst;
#if defined(__aarch64__)
  alignas(16) static const auto lookup = [] {
    std::array<std::uint8_t, 16> a{};
    for (unsigned i = 0; i < 16; ++i)
      a[i] = (16 / sizeof(T) - 1 - i / sizeof(T)) * sizeof(T) + i % sizeof(T);
    return a;
  }();
  const auto order = vld1q_u8(lookup.data());
  const auto reverse = [&](uint8x16_t v) {
    if constexpr (sizeof(T) == 8)
      return vextq_u8(v, v, 8);
    else
      return vqtbl1q_u8(v, order);
  };
#if defined(__clang__)
#pragma clang loop unroll_count(4)
#endif
  for (; n >= 64 / sizeof(T); n -= 64 / sizeof(T), out += 64) {
    end -= 64;
    const auto a = vld1q_u8(end + 48), b = vld1q_u8(end + 32),
               c = vld1q_u8(end + 16), d = vld1q_u8(end);
    vst1q_u8(out, reverse(a));
    vst1q_u8(out + 16, reverse(b));
    vst1q_u8(out + 32, reverse(c));
    vst1q_u8(out + 48, reverse(d));
  }
  for (; n >= 16 / sizeof(T); n -= 16 / sizeof(T), out += 16) {
    end -= 16;
    vst1q_u8(out, reverse(vld1q_u8(end)));
  }
#elif defined(__SSE2__)
  if constexpr (sizeof(T) == 4 || sizeof(T) == 8) {
    const auto reverse = [](const unsigned char* input) {
      const auto v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(input));
      if constexpr (sizeof(T) == 4)
        return _mm_shuffle_epi32(v, _MM_SHUFFLE(0, 1, 2, 3));
      else
        return _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 0, 3, 2));
    };
    for (; n >= 64 / sizeof(T); n -= 64 / sizeof(T), out += 64) {
      end -= 64;
      const auto a = reverse(end + 48), b = reverse(end + 32),
                 c = reverse(end + 16), d = reverse(end);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out), a);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16), b);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 32), c);
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 48), d);
    }
    for (; n >= 16 / sizeof(T); n -= 16 / sizeof(T), out += 16) {
      end -= 16;
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out), reverse(end));
    }
  }
#endif
  // Decrement before each read so the final pointer stays at the first byte,
  // never before the selected source run.
  for (; n; --n, out += sizeof(T)) {
    end -= sizeof(T);
    std::memcpy(out, end, sizeof(T));
  }
}
#if defined(__SSE2__)
inline void transpose64_block(const unsigned char* source,
                              std::ptrdiff_t source_row, unsigned char* out,
                              std::ptrdiff_t output_row, bool reverse) {
  __m128i lo[4], hi[4];
  for (unsigned r = 0; r < 4; ++r) {
    const auto* row = source + static_cast<std::ptrdiff_t>(r) * source_row;
    const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row));
    const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + 16));
    lo[r] = reverse ? _mm_shuffle_epi32(b, _MM_SHUFFLE(1, 0, 3, 2)) : a;
    hi[r] = reverse ? _mm_shuffle_epi32(a, _MM_SHUFFLE(1, 0, 3, 2)) : b;
  }
  const __m128i rows[8] = {
      _mm_unpacklo_epi64(lo[0], lo[1]), _mm_unpacklo_epi64(lo[2], lo[3]),
      _mm_unpackhi_epi64(lo[0], lo[1]), _mm_unpackhi_epi64(lo[2], lo[3]),
      _mm_unpacklo_epi64(hi[0], hi[1]), _mm_unpacklo_epi64(hi[2], hi[3]),
      _mm_unpackhi_epi64(hi[0], hi[1]), _mm_unpackhi_epi64(hi[2], hi[3])};
  for (unsigned r = 0; r < 4; ++r) {
    auto* row = out + static_cast<std::ptrdiff_t>(r) * output_row;
    _mm_storeu_si128(reinterpret_cast<__m128i*>(row), rows[2 * r]);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(row + 16), rows[2 * r + 1]);
  }
}
#endif
// Whole cache lines can bypass write allocation on large strided copies.
// Fence once before publication, including cancellation or a budget failure.
struct ImageRowCopy {
  const bool streaming;
  static bool use_streaming(std::uint64_t rows, std::size_t bytes,
                            [[maybe_unused]] std::ptrdiff_t pitch) {
    if (bytes < 1024)
      return false;
    constexpr std::size_t min_bytes = 1536 * 1024;
#if defined(__aarch64__)
    // Aligned, densely packed scanlines already use an efficient libc path.
    if (pitch % 64 == 0) {
      if (pitch == static_cast<std::ptrdiff_t>(bytes) ||
          pitch == -static_cast<std::ptrdiff_t>(bytes))
        return false;
      return rows >= (3 * 1024 * 1024 + bytes - 1) / bytes;
    }
#elif !defined(__SSE2__)
    return false;
#endif
    return rows >= (min_bytes + bytes - 1) / bytes;
  }
  ImageRowCopy(std::uint64_t rows, std::size_t bytes, std::ptrdiff_t pitch)
      : streaming(use_streaming(rows, bytes, pitch)) {}
  ~ImageRowCopy() {
#if defined(__SSE2__)
    if (streaming)
      _mm_sfence();
#endif
  }
  void copy(unsigned char* out, const unsigned char* in,
            std::size_t bytes) const {
    if (!streaming) {
      std::memcpy(out, in, bytes);
      return;
    }
    const auto head = std::min<std::size_t>(
        bytes, (-reinterpret_cast<std::uintptr_t>(out)) & 63);
    if (head)
      std::memcpy(out, in, head);
    auto i = head;
    for (; bytes - i >= 64; i += 64) {
#if defined(__SSE2__)
      for (unsigned j = 0; j < 4; ++j)
        _mm_stream_si128(
            reinterpret_cast<__m128i*>(out + i + 16 * j),
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + i + 16 * j)));
#elif defined(__aarch64__)
      uint8x16_t a, b, c, d;
      asm volatile("ldnp %q0, %q1, [%4]\n\tldnp %q2, %q3, [%4, #32]"
                   : "=&w"(a), "=&w"(b), "=&w"(c), "=&w"(d)
                   : "r"(in + i)
                   : "memory");
      asm volatile("stnp %q0, %q1, [%4]\n\tstnp %q2, %q3, [%4, #32]" ::"w"(a),
                   "w"(b), "w"(c), "w"(d), "r"(out + i)
                   : "memory");
#else
      std::memcpy(out + i, in + i, 64);
#endif
    }
    if (i < bytes)
      std::memcpy(out + i, in + i, bytes - i);
  }
};
template <class T, class Read, class Poll>
void copy_transform_rectangle(Read src, Plane<T> dst, std::uint64_t h,
                              std::uint64_t w, std::int64_t ox, std::int64_t oy,
                              int xx, int xy, int yx, int yy, std::int64_t tx,
                              std::int64_t ty, Poll poll);
template <class T, class Read, class Poll>
__attribute__((always_inline)) inline void copy_transform(
    Read src, Plane<T> dst, std::uint64_t h, std::uint64_t w, std::int64_t ox,
    std::int64_t oy, int xx, int xy, int yx, int yy, std::int64_t tx,
    std::int64_t ty, Poll poll) {
  // A single contiguous scanline needs no rectangle traversal or tile
  // state. Keep it outside the larger dispatcher's stack frame.
  if constexpr (std::is_same_v<Read, Plane<const T>>) {
#if defined(__aarch64__)
    if (xy == 0 && yx == 0 && src.column == sizeof(T) &&
        dst.column == sizeof(T)) {
      const bool short_reverse =
          xx == -1 &&
          ((sizeof(T) == 8 && w <= 64 && h <= 64) ||
           (h == 1 && w >= 8192 / sizeof(T) && w <= 16384 / sizeof(T)));
      const bool short_vertical = xx == 1 && yy == -1 && h >= 2 && h <= 64 &&
                                  w >= 16 / sizeof(T) && w <= 256 / sizeof(T);
      if (short_reverse || short_vertical) {
        // These short rows can be reversed or copied directly without a
        // streaming-mode transition or the rectangle dispatcher's tile state.
        const auto* first = src.data + (yy * oy + ty - src.origin_y) * src.row +
                            (xx * ox + tx - src.origin_x) * src.column;
        for (std::uint64_t y = 0; y < h; ++y) {
          poll(w);
          const auto* row =
              first + static_cast<std::ptrdiff_t>(y) * yy * src.row;
          auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
          if (short_reverse)
            reverse_row<T>(row, out, w);
          else
            std::memcpy(out, row, w * sizeof(T));
        }
        return;
      }
    }
#endif
    if (h == 1 && dst.column == sizeof(T) &&
        xx * src.column + yx * src.row ==
            static_cast<std::ptrdiff_t>(sizeof(T))) {
      poll(w);
      const auto sx = xx * ox + xy * oy + tx - src.origin_x;
      const auto sy = yx * ox + yy * oy + ty - src.origin_y;
      const auto* input = src.data + sy * src.row + sx * src.column;
      const auto bytes = w * sizeof(T);
#if defined(PS_GEO_SME2_COPY)
      // For short scanlines, ordinary SIMD stores keep the result ready for
      // an immediate consumer without a streaming-mode transition.
      if (bytes >= 8192 && bytes <= 16384) {
        std::uint64_t x = 0;
        for (; bytes - x >= 128; x += 128) {
          const auto a = vld1q_u8_x2(input + x);
          const auto b = vld1q_u8_x2(input + x + 32);
          const auto c = vld1q_u8_x2(input + x + 64);
          const auto d = vld1q_u8_x2(input + x + 96);
          vst1q_u8_x2(dst.data + x, a);
          vst1q_u8_x2(dst.data + x + 32, b);
          vst1q_u8_x2(dst.data + x + 64, c);
          vst1q_u8_x2(dst.data + x + 96, d);
        }
        if (x < bytes)
          std::memcpy(dst.data + x, input + x, bytes - x);
        return;
      }
      if (use_vector_copy(1, bytes, 16385)) {
        copy_row_strip(input, 0, dst.data, 0, 1, bytes, 1);
        return;
      }
#endif
      std::memcpy(dst.data, input, bytes);
      return;
    }
  }
  copy_transform_rectangle(src, dst, h, w, ox, oy, xx, xy, yx, yy, tx, ty,
                           poll);
}
template <class T, class Read, class Poll>
__attribute__((noinline)) void copy_transform_rectangle(
    Read src, Plane<T> dst, std::uint64_t h, std::uint64_t w, std::int64_t ox,
    std::int64_t oy, int xx, int xy, int yx, int yy, std::int64_t tx,
    std::int64_t ty, Poll poll) {
  if constexpr (std::is_same_v<Read, Plane<const T>>) {
    const auto x_step = xx * src.column + yx * src.row;
    const auto y_step = xy * src.column + yy * src.row;
    if (dst.column == sizeof(T) &&
        (x_step == static_cast<std::ptrdiff_t>(sizeof(T)) ||
         x_step == -static_cast<std::ptrdiff_t>(sizeof(T)))) {
      const auto sx = xx * ox + xy * oy + tx - src.origin_x;
      const auto sy = yx * ox + yy * oy + ty - src.origin_y;
      const auto* data = src.data + sy * src.row + sx * src.column;
      const auto row_bytes = w * sizeof(T);
#if defined(PS_GEO_AVX2_COPY)
      // Large reflected planes benefit from different write policies on the
      // two Intel hybrid core types. Sample once per plane, outside the strips.
      auto core = IntelCoreType::Other;
      if ((x_step < 0 || y_step < 0) && row_bytes >= 32 &&
          h > (4 * 1024 * 1024 - 1) / row_bytes &&
          __builtin_cpu_supports("avx2"))
        core = current_intel_core_type();
#endif
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
      if (x_step < 0 &&
#if defined(PS_GEO_SME2_COPY)
          use_vector_copy(h, row_bytes, h == 1 ? 8192 : 65536)
#else
          (sizeof(T) == 4 || sizeof(T) == 8) && row_bytes >= 32 &&
          (core == IntelCoreType::Performance ||
           (core == IntelCoreType::Other &&
            h > (8 * 1024 * 1024 - 1) / row_bytes)) &&
          dst.row % static_cast<std::ptrdiff_t>(sizeof(T)) == 0 &&
          reinterpret_cast<std::uintptr_t>(dst.data) % sizeof(T) == 0 &&
          __builtin_cpu_supports("avx2")
#endif
      ) {
        const auto rows = std::max<std::uint64_t>(1, 262144 / row_bytes);
        for (std::uint64_t y = 0; y < h; y += rows) {
          const auto n = std::min(rows, h - y);
          poll(n * w);
          const auto* srcrow = data + static_cast<std::ptrdiff_t>(y) * y_step;
          auto* dest = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
#if defined(PS_GEO_SME2_COPY)
          if (h <= (1048576 - 1) / row_bytes) {
            reverse_strip<T, false>(srcrow, y_step, dest, dst.row, n,
                                    row_bytes);
            continue;
          }
#else
          if (core == IntelCoreType::Performance) {
            reverse_strip<T, true, true>(srcrow, y_step, dest, dst.row, n,
                                         row_bytes);
            continue;
          }
#endif
          reverse_strip<T, true>(srcrow, y_step, dest, dst.row, n, row_bytes);
        }
        return;
      }
      if (x_step > 0 && use_vector_copy(h, row_bytes)
#if defined(PS_GEO_AVX2_COPY)
          && !(stream_copy_rows(h, row_bytes) &&
               y_step == static_cast<std::ptrdiff_t>(row_bytes) &&
               dst.row == y_step)
#endif
      ) {
        const auto rows = std::max<std::uint64_t>(1, 262144 / row_bytes);
        for (std::uint64_t y = 0; y < h; y += rows) {
          const auto count = std::min(rows, h - y);
          poll(count * w);
          const auto* srcrow = data + static_cast<std::ptrdiff_t>(y) * y_step;
          auto* dest = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
#if defined(PS_GEO_AVX2_COPY)
          if (y_step < 0 && row_bytes >= 1024) {
            if (core == IntelCoreType::Performance) {
              // Visiting output rows backwards reads the source rows forwards.
              vector_copy_rows<false, true, true>(srcrow, y_step, dest, dst.row,
                                                  count, row_bytes, nullptr, 0,
                                                  0);
              continue;
            }
            if (core == IntelCoreType::Efficiency) {
              vector_copy_rows<false, false>(srcrow, y_step, dest, dst.row,
                                             count, row_bytes, nullptr, 0, 0);
              continue;
            }
          }
#endif
          copy_row_strip(srcrow, y_step, dest, dst.row, count, row_bytes, h);
        }
        return;
      }
#endif
      if (x_step > 0 && y_step == static_cast<std::ptrdiff_t>(row_bytes) &&
          dst.row == static_cast<std::ptrdiff_t>(row_bytes)) {
        const auto rows = std::max<std::uint64_t>(1, 262144 / row_bytes);
        for (std::uint64_t y = 0; y < h; y += rows) {
          const auto count = std::min(rows, h - y);
          poll(count * w);
          std::memcpy(dst.data + y * row_bytes, data + y * row_bytes,
                      count * row_bytes);
        }
      } else {
        const ImageRowCopy copy(x_step > 0 ? h : 0, row_bytes, dst.row);
        for (std::uint64_t y = 0; y < h; ++y) {
          poll(w);
          const auto* in = data + static_cast<std::ptrdiff_t>(y) * y_step;
          auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
          if (x_step > 0)
            copy.copy(out, in, row_bytes);
          else
            reverse_row<T>(in, out, w);
        }
      }
      return;
    }
#if defined(__aarch64__) || defined(__SSE2__)
    if constexpr (sizeof(T) == 4 || sizeof(T) == 8) {
      if (src.column == sizeof(T) && dst.column == sizeof(T) && xx == 0 &&
          yy == 0) {
#if defined(__x86_64__) && defined(__clang__)
        // Limit the span of source and destination pages touched before
        // returning to adjacent columns in large single-plane transposes.
        constexpr std::uint64_t tile = 128;
        if (h >= tile && w >= tile &&
            h > (2 * 1024 * 1024 - 1) / (w * sizeof(T)) &&
            __builtin_cpu_supports("avx2")) {
          if constexpr (sizeof(T) == 4) {
            const auto pitch = yx * src.row;
            if (pitch > 0 && dst.row % 64 == 0 &&
                reinterpret_cast<std::uintptr_t>(dst.data) % 4 == 0 &&
                current_intel_core_type() == IntelCoreType::Performance) {
              const auto* first = src.data +
                                  (yx * ox + ty - src.origin_y) * src.row +
                                  (xy * oy + tx - src.origin_x) * src.column;
              transpose32_stream_rows(first, pitch, dst.data, dst.row, h, w,
                                      xy < 0, poll);
              return;
            }
          }
          for (std::uint64_t y = 0; y < h; y += tile) {
            for (std::uint64_t x = 0; x < w; x += tile) {
              auto part = dst;
              part.data += static_cast<std::ptrdiff_t>(y) * dst.row +
                           static_cast<std::ptrdiff_t>(x) * dst.column;
              copy_transform(src, part, std::min(tile, h - y),
                             std::min(tile, w - x),
                             ox + static_cast<std::int64_t>(x),
                             oy + static_cast<std::int64_t>(y), xx, xy, yx, yy,
                             tx, ty, poll);
            }
          }
          return;
        }
#endif
        constexpr std::uint64_t block = 4;
        const auto full_h = h - h % block, full_w = w - w % block;
        const auto in_row = yx * src.row;
        const auto* first = src.data + (yx * ox + ty - src.origin_y) * src.row +
                            (xy * oy + tx - src.origin_x) * src.column;
#if defined(__x86_64__) && defined(__clang__)
        if constexpr (sizeof(T) == 8) {
          // Power-of-two row pitches put many strided accesses in the
          // same cache sets. Keep both axes of a small tile resident.
          if (xy == 1 && h >= 64 && w >= 64 && in_row % 1024 == 0 &&
              dst.row % 1024 == 0 && in_row >= -4096 && in_row <= 4096 &&
              dst.row >= -4096 && dst.row <= 4096 &&
              (reinterpret_cast<std::uintptr_t>(first) % 8) == 0 &&
              (reinterpret_cast<std::uintptr_t>(dst.data) % 8) == 0) {
            // Sub-page pitches on a performance core favour the packed 4x4
            // transpose; leave the aligned edge handling common to both.
            if (in_row % 4096 && dst.row % 4096 &&
                __builtin_cpu_supports("avx2") &&
                current_intel_core_type() == IntelCoreType::Performance)
              transpose64_aligned_tiles<true>(first, in_row, dst.data, dst.row,
                                              h, w, poll);
            else
              transpose64_aligned_tiles<false>(first, in_row, dst.data, dst.row,
                                               h, w, poll);
            return;
          }
        }
#endif
#if defined(PS_GEO_SME_TRANSPOSE)
        // Amortize the streaming-mode transition over a full-width row band.
        if (h >= 32 && w >= 256 && h >= (128 * 1024 + w - 1) / w &&
            transpose_sme_available()) {
          for (std::uint64_t by = 0; by < h; by += 32) {
            const auto rows = std::min<std::uint64_t>(32, h - by);
            poll(rows * w);
            transpose_sme<sizeof(T)>(
                first + static_cast<std::ptrdiff_t>(by) * xy * src.column,
                in_row, dst.data + static_cast<std::ptrdiff_t>(by) * dst.row,
                dst.row, rows, w, xy < 0);
          }
          return;
        }
#endif
#if defined(__x86_64__) && defined(__clang__)
        bool gather_rows = false;
        if constexpr (sizeof(T) == 8) {
          // A short nonaligned pitch can benefit from gathering four rows on
          // performance cores. Efficiency cores transpose contiguous loads.
          if (w >= 64 && in_row % 8 == 0 && in_row % 64 != 0 &&
              in_row >= -4096 && in_row <= 4096) {
            const auto core = current_intel_core_type();
            if (core == IntelCoreType::Performance && w <= 512 &&
                h <= 1024 * 1024 / (sizeof(T) * w) &&
                __builtin_cpu_supports("avx2")) {
              const auto step = xy * src.column;
              for (std::uint64_t by = 0; by < h; by += 32) {
                const auto count = std::min<std::uint64_t>(32, h - by);
                poll(count * w);
                transpose64_gather_panel<16, 128>(
                    first + static_cast<std::ptrdiff_t>(by) * step, in_row,
                    step, dst.data + static_cast<std::ptrdiff_t>(by) * dst.row,
                    dst.row, count, w);
              }
              return;
            }
            gather_rows = core != IntelCoreType::Efficiency;
          }
        }
#endif
#if defined(__aarch64__)
        auto transpose_rows = transpose_neon_rows<sizeof(T)>;
#if defined(__APPLE__) && defined(__clang__)
        if constexpr (sizeof(T) == 8) {
          if (h >= 32 && w >= 64)
            transpose_rows = transpose_neon_rows<sizeof(T), true>;
        }
#endif
#endif
        for (std::uint64_t by = 0; by < h; by += 32) {
          poll(std::min<std::uint64_t>(32, h - by) * w);
#if defined(__APPLE__) && defined(__aarch64__) && defined(__clang__)
          if constexpr (sizeof(T) == 8) {
            if (h >= 32 && w >= 64 && w <= 512 &&
                h <= 1024 * 1024 / (sizeof(T) * w) &&
                (in_row % 64 || dst.row % 64) && (h != full_h || w != full_w)) {
              // Anchor the last 4x4 block at each partial edge. Its overlap
              // writes the same pixel bits and stays inside the requested view.
              const auto end = std::min(by + 32, h);
              for (auto i = by; i < end; i += 4) {
                const auto y = std::min(i, h - 4);
                const auto sx =
                    xy * static_cast<std::int64_t>(y) - (xy < 0 ? 3 : 0);
                const auto* in = first + sx * src.column;
                auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
                transpose_neon_rows<8, true>(in, in_row, out, dst.row, full_w,
                                             xy < 0);
                if (w != full_w) {
                  const auto x = static_cast<std::ptrdiff_t>(w - 4);
                  transpose_neon_rows<8, true>(in + x * in_row, in_row,
                                               out + x * dst.column, dst.row, 4,
                                               xy < 0);
                }
              }
              continue;
            }
          }
#endif
          const auto eh = std::min(by + 32, full_h);
          std::uint64_t columns = 32;
#if defined(__x86_64__) && defined(__clang__)
          if (w <= 512 && h <= 1024 * 1024 / (sizeof(T) * w))
            columns = full_w;
#elif defined(__aarch64__)
          // Cache-sized strided rows can traverse the whole output scanline.
          // Densely aligned rows benefit from the existing 32-column block.
          if ((in_row % 64 || dst.row % 64) && w <= 512 &&
              h <= 1024 * 1024 / (sizeof(T) * w))
            columns = full_w;
#endif
          for (std::uint64_t bx = 0; bx < full_w; bx += columns) {
            const auto ew = std::min(bx + columns, full_w);
            for (auto y = by; y < eh; y += block) {
              const auto sx =
                  xy * static_cast<std::int64_t>(y) - (xy < 0 ? 3 : 0);
#if defined(__SSE2__)
              auto x = bx;
#endif
#if defined(__x86_64__) && defined(__clang__)
              if constexpr (sizeof(T) == 8) {
                if (__builtin_cpu_supports("avx2")) {
                  transpose64_span_avx2(
                      first + static_cast<std::ptrdiff_t>(bx) * in_row +
                          sx * src.column,
                      in_row,
                      dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                          bx * sizeof(T),
                      dst.row, ew - bx, xy < 0, gather_rows);
                  continue;
                }
              }
              if constexpr (sizeof(T) == 4) {
                if (__builtin_cpu_supports("avx2")) {
                  const auto count = (ew - bx) / 8 * 8;
                  transpose32_span_avx2(
                      first + static_cast<std::ptrdiff_t>(bx) * in_row +
                          sx * src.column,
                      in_row,
                      dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                          bx * sizeof(T),
                      dst.row, count, xy < 0);
                  x += count;
                }
              }
#endif
#if defined(__aarch64__)
              transpose_rows(first + static_cast<std::ptrdiff_t>(bx) * in_row +
                                 sx * src.column,
                             in_row,
                             dst.data +
                                 static_cast<std::ptrdiff_t>(y) * dst.row +
                                 bx * sizeof(T),
                             dst.row, ew - bx, xy < 0);
#else
              for (; x < ew; x += block) {
                const auto* in = first +
                                 static_cast<std::ptrdiff_t>(x) * in_row +
                                 sx * src.column;
                auto* out = dst.data +
                            static_cast<std::ptrdiff_t>(y) * dst.row +
                            x * sizeof(T);
                auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in));
                auto b = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(in + yx * src.row));
                if constexpr (sizeof(T) == 8) {
                  transpose64_block(in, yx * src.row, out, dst.row, xy < 0);
                } else {
                  auto c = _mm_loadu_si128(
                      reinterpret_cast<const __m128i*>(in + 2 * yx * src.row));
                  auto d = _mm_loadu_si128(
                      reinterpret_cast<const __m128i*>(in + 3 * yx * src.row));
                  if (xy < 0) {
                    a = _mm_shuffle_epi32(a, _MM_SHUFFLE(0, 1, 2, 3));
                    b = _mm_shuffle_epi32(b, _MM_SHUFFLE(0, 1, 2, 3));
                    c = _mm_shuffle_epi32(c, _MM_SHUFFLE(0, 1, 2, 3));
                    d = _mm_shuffle_epi32(d, _MM_SHUFFLE(0, 1, 2, 3));
                  }
                  auto t0 = _mm_unpacklo_epi32(a, b),
                       t1 = _mm_unpackhi_epi32(a, b),
                       t2 = _mm_unpacklo_epi32(c, d),
                       t3 = _mm_unpackhi_epi32(c, d);
                  _mm_storeu_si128(reinterpret_cast<__m128i*>(out),
                                   _mm_unpacklo_epi64(t0, t2));
                  _mm_storeu_si128(reinterpret_cast<__m128i*>(out + dst.row),
                                   _mm_unpackhi_epi64(t0, t2));
                  _mm_storeu_si128(
                      reinterpret_cast<__m128i*>(out + 2 * dst.row),
                      _mm_unpacklo_epi64(t1, t3));
                  _mm_storeu_si128(
                      reinterpret_cast<__m128i*>(out + 3 * dst.row),
                      _mm_unpackhi_epi64(t1, t3));
                }
              }
#endif
            }
          }
          // Finish the partial right edge with contiguous source columns.
          // Remaining output rows span the full width of the rectangle.
          const auto end_y = std::min(by + 32, h);
          const auto step = xy * src.column;
          for (auto x = full_w; x < w; ++x) {
            const auto* p = first + static_cast<std::ptrdiff_t>(x) * in_row;
            auto* q = dst.data + x * sizeof(T);
            for (auto y = by; y < eh; ++y)
              std::memcpy(q + static_cast<std::ptrdiff_t>(y) * dst.row,
                          p + static_cast<std::ptrdiff_t>(y) * step, sizeof(T));
          }
          for (auto y = eh; y < end_y; ++y) {
            const auto* p = first + static_cast<std::ptrdiff_t>(y) * step;
            auto* q = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
            for (std::uint64_t x = 0; x < w; ++x)
              std::memcpy(q + x * sizeof(T),
                          p + static_cast<std::ptrdiff_t>(x) * in_row,
                          sizeof(T));
          }
        }
        return;
      }
    }
#endif
  }
  if constexpr (std::is_same_v<Read, ImageReader<T>>) {
    const bool swapped =
        xx == 0 && yy == 0 && (xy == 1 || xy == -1) && (yx == 1 || yx == -1);
    const bool aligned =
        xy == 0 && yx == 0 && (xx == 1 || xx == -1) && (yy == 1 || yy == -1);
    if (src.regular && (swapped || aligned)) {
      // A signed axis permutation maps each rectangle to one source tile.
      const auto tile_span = [&](std::int64_t coordinate, int step) {
        const auto within =
            static_cast<std::uint64_t>(coordinate) & (src.extent - 1);
        return step > 0 ? src.extent - within : within + 1;
      };
      const auto row_step = swapped ? xy : yy;
      const auto column_step = swapped ? yx : xx;
      for (std::uint64_t y = 0; y < h;) {
        const auto gy = oy + static_cast<std::int64_t>(y);
        const auto row_source = row_step * gy + (swapped ? tx : ty);
        const auto rows = std::min(h - y, tile_span(row_source, row_step));
        for (std::uint64_t x = 0; x < w;) {
          const auto gx = ox + static_cast<std::int64_t>(x);
          const auto col_source = column_step * gx + (swapped ? ty : tx);
          const auto cols = std::min(w - x, tile_span(col_source, column_step));
          src.locate(swapped ? col_source : row_source,
                     swapped ? row_source : col_source);
          const Plane<const T> view{src.data, src.row, src.column, src.origin_y,
                                    src.origin_x};
          auto part = dst;
          part.data += static_cast<std::ptrdiff_t>(y) * part.row +
                       static_cast<std::ptrdiff_t>(x) * part.column;
          copy_transform(view, part, rows, cols, gx, gy, xx, xy, yx, yy, tx, ty,
                         poll);
          x += cols;
        }
        y += rows;
      }
      return;
    }
    if (src.regular && yx == 0 && (xx == 1 || xx == -1) &&
        dst.column == sizeof(T)) {
      for (std::uint64_t y = 0; y < h; ++y) {
        poll(w);
        const auto sy = yy * (static_cast<std::int64_t>(y) + oy) + ty;
        for (std::uint64_t x = 0; x < w;) {
          poll(0);
          const auto sx = xx * (static_cast<std::int64_t>(x) + ox) +
                          xy * (static_cast<std::int64_t>(y) + oy) + tx;
          src.locate(sy, sx);
          const auto within = static_cast<std::uint64_t>(sx) & (src.extent - 1);
          const auto count =
              std::min({w - x, xx > 0 ? src.extent - within : within + 1,
                        UINT64_C(16384)});
          auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                      x * sizeof(T);
          const auto* in = src.data + (sy - src.origin_y) * src.row +
                           (sx - src.origin_x) * src.column;
          if (src.column == sizeof(T)) {
            if (xx > 0)
              std::memcpy(out, in, count * sizeof(T));
            else
              reverse_row<T>(in, out, count);
          } else {
            for (std::uint64_t j = 0; j < count; ++j)
              std::memcpy(out + j * sizeof(T),
                          in + xx * static_cast<std::ptrdiff_t>(j) * src.column,
                          sizeof(T));
          }
          x += count;
        }
      }
      return;
    }
  }
  for (std::uint64_t by = 0; by < h; by += 32) {
    poll(std::min<std::uint64_t>(32, h - by) * w);
    for (std::uint64_t bx = 0; bx < w; bx += 32)
      for (auto y = by; y < std::min<std::uint64_t>(by + 32, h); ++y)
        for (auto x = bx; x < std::min<std::uint64_t>(bx + 32, w); ++x)
          dst.put(y, x,
                  src.get(yx * (static_cast<std::int64_t>(x) + ox) +
                              yy * (static_cast<std::int64_t>(y) + oy) + ty,
                          xx * (static_cast<std::int64_t>(x) + ox) +
                              xy * (static_cast<std::int64_t>(y) + oy) + tx));
  }
}
template <class T>
void duplicate_row(const unsigned char* src, unsigned char* dst,
                   std::uint64_t n) {
  std::uint64_t x = 0;
#if defined(__aarch64__)
  alignas(16) static const auto low = [] {
    std::array<std::uint8_t, 16> a{};
    for (unsigned i = 0; i < 16; ++i)
      a[i] = (i / sizeof(T) / 2) * sizeof(T) + i % sizeof(T);
    return a;
  }();
  const auto a = vld1q_u8(low.data()), b = vaddq_u8(a, vdupq_n_u8(8));
  for (; x + 16 / sizeof(T) <= n; x += 16 / sizeof(T)) {
    const auto v = vld1q_u8(src + x * sizeof(T));
    vst1q_u8(dst + 2 * x * sizeof(T), vqtbl1q_u8(v, a));
    vst1q_u8(dst + 2 * x * sizeof(T) + 16, vqtbl1q_u8(v, b));
  }
#elif defined(__SSE2__)
  for (; x + 16 / sizeof(T) <= n; x += 16 / sizeof(T)) {
    const auto v =
        _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + x * sizeof(T)));
    __m128i a, b;
    if constexpr (sizeof(T) == 8) {
      a = _mm_unpacklo_epi64(v, v);
      b = _mm_unpackhi_epi64(v, v);
    } else if constexpr (sizeof(T) == 4) {
      a = _mm_unpacklo_epi32(v, v);
      b = _mm_unpackhi_epi32(v, v);
    } else if constexpr (sizeof(T) == 2) {
      a = _mm_unpacklo_epi16(v, v);
      b = _mm_unpackhi_epi16(v, v);
    } else {
      a = _mm_unpacklo_epi8(v, v);
      b = _mm_unpackhi_epi8(v, v);
    }
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 2 * x * sizeof(T)), a);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + 2 * x * sizeof(T) + 16),
                     b);
  }
#endif
  for (; x < n; ++x) {
    std::memcpy(dst + 2 * x * sizeof(T), src + x * sizeof(T), sizeof(T));
    std::memcpy(dst + (2 * x + 1) * sizeof(T), src + x * sizeof(T), sizeof(T));
  }
}
template <class T>
void decimate_row(const unsigned char* source, unsigned char* out,
                  std::uint64_t count) {
  std::uint64_t x = 0;
#if defined(__aarch64__)
  if constexpr (sizeof(T) == 4) {
    for (; x + 4 < count; x += 4) {
      const auto values =
          vld2q_u32(reinterpret_cast<const std::uint32_t*>(source + 2 * x * 4));
      vst1q_u32(reinterpret_cast<std::uint32_t*>(out + x * 4), values.val[0]);
    }
  } else if constexpr (sizeof(T) == 8) {
    for (; count - x > 4; x += 4) {
      const auto* p =
          reinterpret_cast<const std::uint64_t*>(source + 2 * x * 8);
      auto* q = reinterpret_cast<std::uint64_t*>(out + x * 8);
      const auto a = vld1q_u64(p), b = vld1q_u64(p + 2);
      const auto c = vld1q_u64(p + 4), d = vld1q_u64(p + 6);
      vst1q_u64(q, vuzp1q_u64(a, b));
      vst1q_u64(q + 2, vuzp1q_u64(c, d));
    }
  }
#elif defined(__SSE2__)
  if constexpr (sizeof(T) == 4 || sizeof(T) == 8) {
    constexpr std::uint64_t lanes = 16 / sizeof(T);
    for (; x + lanes < count; x += lanes) {
      const auto a = _mm_loadu_si128(
          reinterpret_cast<const __m128i*>(source + 2 * x * sizeof(T)));
      const auto b = _mm_loadu_si128(
          reinterpret_cast<const __m128i*>(source + 2 * x * sizeof(T) + 16));
      const auto result = [&] {
        if constexpr (sizeof(T) == 8)
          return _mm_unpacklo_epi64(a, b);
        else
          return _mm_castps_si128(_mm_shuffle_ps(_mm_castsi128_ps(a),
                                                 _mm_castsi128_ps(b),
                                                 _MM_SHUFFLE(2, 0, 2, 0)));
      }();
      _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x * sizeof(T)), result);
    }
  }
#endif
  // A wide read includes the unselected element after its final selected one.
  // Leave the last packet scalar so that no read crosses the declared run.
  for (; x < count; ++x)
    std::memcpy(out + x * sizeof(T), source + 2 * x * sizeof(T), sizeof(T));
}
// Eight selected elements at offsets 3*k and 3*k+Step. Wide loads end
// at the last selected element, including the final packet in a tile.
template <class T, unsigned Step>
__attribute__((always_inline)) void pair_step_copy(const unsigned char* source,
                                                   unsigned char* destination) {
  for (unsigned group = 0; group < 2; ++group) {
    const auto* src = source + group * 6 * sizeof(T);
    auto* out = destination + group * 4 * sizeof(T);
#if defined(__aarch64__)
    if constexpr (sizeof(T) == 4) {
      alignas(16) static const auto indices = [] {
        std::array<std::uint8_t, 16> order{};
        const unsigned elements[4] = {0, Step, 3, 7};
        for (unsigned i = 0; i < 16; ++i)
          order[i] = elements[i / 4] * 4 + i % 4;
        return order;
      }();
      uint8x16x2_t table;
      table.val[0] = vld1q_u8(src);
      table.val[1] = vld1q_u8(src + Step * sizeof(T));
      vst1q_u8(out, vqtbl2q_u8(table, vld1q_u8(indices.data())));
      continue;
    }
    if constexpr (sizeof(T) == 8) {
      const auto a = vld1q_u64(reinterpret_cast<const std::uint64_t*>(src));
      if constexpr (Step == 1) {
        vst1q_u64(reinterpret_cast<std::uint64_t*>(out), a);
        vst1q_u64(reinterpret_cast<std::uint64_t*>(out + 16),
                  vld1q_u64(reinterpret_cast<const std::uint64_t*>(src + 24)));
      } else {
        const auto b =
            vld1q_u64(reinterpret_cast<const std::uint64_t*>(src + 16));
        const auto c =
            vld1q_u64(reinterpret_cast<const std::uint64_t*>(src + 32));
        vst1q_u64(reinterpret_cast<std::uint64_t*>(out), vzip1q_u64(a, b));
        vst1q_u64(reinterpret_cast<std::uint64_t*>(out + 16), vzip2q_u64(b, c));
      }
      continue;
    }
#elif defined(__SSE2__)
    if constexpr (sizeof(T) == 4) {
      const auto a = _mm_loadu_ps(reinterpret_cast<const float*>(src));
      const auto b =
          _mm_loadu_ps(reinterpret_cast<const float*>(src + Step * sizeof(T)));
      _mm_storeu_ps(reinterpret_cast<float*>(out),
                    _mm_shuffle_ps(a, b, _MM_SHUFFLE(3, 3 - Step, Step, 0)));
      continue;
    }
    if constexpr (sizeof(T) == 8) {
      const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
      if constexpr (Step == 1) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out), a);
        _mm_storeu_si128(
            reinterpret_cast<__m128i*>(out + 16),
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 24)));
      } else {
        const auto b =
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16));
        const auto c =
            _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 32));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out),
                         _mm_unpacklo_epi64(a, b));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + 16),
                         _mm_unpackhi_epi64(b, c));
      }
      continue;
    }
#endif
    {
      for (unsigned j = 0; j < 4; ++j)
        std::memcpy(out + j * sizeof(T),
                    src + (3 * (j / 2) + (j % 2) * Step) * sizeof(T),
                    sizeof(T));
    }
  }
}
template <class T>
__attribute__((always_inline)) void indexed_packet(PlaneRow<T> scan,
                                                   unsigned char* out,
                                                   const AxisPlan& axis,
                                                   std::uint64_t first) {
  const auto& packet = axis.packets[first / 8];
  if (packet.pair_step && scan.column == sizeof(T)) {
    const auto* source =
        scan.data + (axis.indices[first] - scan.origin) * sizeof(T);
    if (packet.pair_step == 1)
      pair_step_copy<T, 1>(source, out);
    else
      pair_step_copy<T, 2>(source, out);
    return;
  }
  for (unsigned j = 0; j < 8; ++j) {
    const auto value = scan.get(axis.indices[first + j]);
    std::memcpy(out + j * sizeof(T), &value, sizeof(T));
  }
}
template <class T, class Row>
void indexed_packet(Row scan, unsigned char* out, const AxisPlan& axis,
                    std::uint64_t first) {
  const auto& packet = axis.packets[first / 8];
  with_row_range(scan, packet.minimum, packet.maximum,
                 [&](const auto& samples) {
                   if constexpr (std::is_same_v<std::decay_t<decltype(samples)>,
                                                PlaneRow<T>>) {
                     indexed_packet<T>(samples, out, axis, first);
                   } else {
                     for (unsigned j = 0; j < 8; ++j) {
                       const auto value = samples.get(axis.indices[first + j]);
                       std::memcpy(out + j * sizeof(T), &value, sizeof(T));
                     }
                   }
                 });
}
template <class T>
void reverse_short_edge(const unsigned char* last, unsigned char* out,
                        std::uint64_t count) {
  while (count >= 4) {
    std::array<T, 4> pixels;
    std::memcpy(pixels.data(), last - 3 * sizeof(T), sizeof(pixels));
    std::reverse(pixels.begin(), pixels.end());
    std::memcpy(out, pixels.data(), sizeof(pixels));
    count -= 4;
    if (!count)
      return;
    last -= 4 * sizeof(T);
    out += 4 * sizeof(T);
  }
  for (std::uint64_t i = 0; i < count; ++i)
    std::memcpy(out + i * sizeof(T), last - i * sizeof(T), sizeof(T));
}

template <class T>
inline void copy_constant_edge(unsigned char* out, const T* fill,
                               std::uint64_t n) {
  if (n == 16) {
    std::memcpy(out, fill, 16 * sizeof(T));
    return;
  }
  if (n & 8) {
    std::memcpy(out, fill, 8 * sizeof(T));
    out += 8 * sizeof(T);
  }
  if (n & 4) {
    std::memcpy(out, fill, 4 * sizeof(T));
    out += 4 * sizeof(T);
  }
  if (n & 2) {
    std::memcpy(out, fill, 2 * sizeof(T));
    out += 2 * sizeof(T);
  }
  if (n & 1)
    std::memcpy(out, fill, sizeof(T));
}
#if defined(__aarch64__) || defined(PS_GEO_AVX2_COPY)
template <class T, bool Constant, bool Four>
#if defined(PS_GEO_AVX2_COPY)
__attribute__((target("avx2")))
#endif
__attribute__((noinline)) void cached_pad_rows(
    const unsigned char* input, std::ptrdiff_t pitch, std::int64_t origin,
    std::ptrdiff_t mid, std::ptrdiff_t left_off, std::ptrdiff_t right_off,
    const std::int64_t* indices, unsigned char* output, std::ptrdiff_t stride,
    std::uint64_t h, std::uint64_t left, std::uint64_t right,
    std::uint64_t bytes, T border) {
  if constexpr (Four)
    left = right = 4;
  const auto total = bytes + (left + right) * sizeof(T);
  std::array<T, 16> fill;
  if constexpr (Constant)
    fill.fill(border);
  for (std::uint64_t y = 0; y < h; ++y) {
    auto* out = output + static_cast<std::ptrdiff_t>(y) * stride;
    if (indices[y] < 0) {
      for (std::uint64_t x = 0; x < total; x += sizeof(T))
        std::memcpy(out + x, &border, sizeof(T));
      continue;
    }
    const auto* row = input + (indices[y] - origin) * pitch;
    const auto* p = row + mid;
    auto* q = out + left * sizeof(T);
    if constexpr (Constant) {
      copy_constant_edge(out, fill.data(), left);
      copy_constant_edge(q + bytes, fill.data(), right);
    } else {
      reverse_short_edge<T>(row + left_off, out, left);
      reverse_short_edge<T>(row + right_off, q + bytes, right);
    }
#if defined(PS_GEO_AVX2_COPY)
    vector_copy_rows<false, false>(p, 0, q, 0, 1, bytes, nullptr, 0, 0);
#else
    std::uint64_t k = 0;
    std::memcpy(q, p, 16);
    k = 16 - (reinterpret_cast<std::uintptr_t>(q) & 15);
    for (; bytes - k >= 64; k += 64) {
      for (unsigned j = 0; j < 64; j += 16)
        vst1q_u8(q + k + j, vld1q_u8(p + k + j));
    }
    for (; bytes - k >= 16; k += 16)
      vst1q_u8(q + k, vld1q_u8(p + k));
    if (k < bytes)
      vst1q_u8(q + bytes - 16, vld1q_u8(p + bytes - 16));
#endif
  }
}
#endif
#if defined(PS_GEO_AVX2_COPY)
// Constant canvas padding consists of whole border rows and translated
// source rows. Run descriptors give the input pitch without an index load
// per row, including when a requested region clips either border.
template <class T, bool Four, class Poll>
__attribute__((target("avx2"))) void copy_constant_runs(
    Plane<const T> src, Plane<T> dst, const AxisPlan& ay, std::uint64_t oy,
    std::uint64_t h, std::uint64_t w, std::ptrdiff_t middle, std::uint64_t left,
    std::uint64_t right, T border, Poll& poll) {
  if constexpr (Four)
    left = right = 4;
  const auto total = w * sizeof(T), inner = (w - left - right) * sizeof(T);
  std::array<T, 16> fill;
  fill.fill(border);
  __m256i color;
  std::array<T, 32 / sizeof(T)> words;
  words.fill(border);
  std::memcpy(&color, words.data(), 32);
  const auto fill_line =
      [&](unsigned char* out, std::uint64_t bytes)
          __attribute__((target("avx2"), always_inline)) {
            std::uint64_t x = 0;
            for (; bytes - x >= 32; x += 32)
              _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + x), color);
            if (x < bytes)
              _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + bytes - 32),
                                  color);
          };  // NOLINT(readability/braces)
  for (const auto& run : ay.runs) {
    const auto begin = std::max(oy, run.first),
               end = std::min(oy + h, run.first + run.count);
    if (begin >= end)
      continue;
    const auto band =
        std::max<std::uint64_t>(1, (run.index < 0 ? 262144 : 8192) / total);
    for (auto y = begin; y < end; y += band) {
      const auto rows = std::min(band, end - y);
      poll(rows * w);
      auto* out = dst.data + static_cast<std::ptrdiff_t>(y - oy) * dst.row;
      if (run.index < 0) {
        if (dst.row == static_cast<std::ptrdiff_t>(total)) {
          fill_line(out, rows * total);
        } else {
          for (std::uint64_t j = 0; j < rows; ++j)
            fill_line(out + static_cast<std::ptrdiff_t>(j) * dst.row, total);
        }
        continue;
      }
      const auto* in =
          src.data + (ay.indices[y] - src.origin_y) * src.row + middle;
      if (dst.row == static_cast<std::ptrdiff_t>(total)) {
        // Adjacent packed rows share one contiguous constant border between
        // their translated interiors. Keep both writes in the same pass.
        copy_constant_edge(out, fill.data(), left);
        for (std::uint64_t j = 0; j < rows; ++j) {
          auto* interior = out + j * total + left * sizeof(T);
          vector_copy_rows<false, false>(
              in + static_cast<std::ptrdiff_t>(j) * src.row, 0, interior, 0, 1,
              inner, nullptr, 0, 0);
          if (j + 1 == rows)
            copy_constant_edge(interior + inner, fill.data(), right);
          else
            copy_constant_edge(interior + inner, fill.data(), right + left);
        }
        continue;
      }
      vector_copy_rows<false, false>(in, src.row, out + left * sizeof(T),
                                     dst.row, rows, inner, nullptr, 0, 0);
      for (std::uint64_t j = 0; j < rows; ++j) {
        auto* row = out + static_cast<std::ptrdiff_t>(j) * dst.row;
        copy_constant_edge(row, fill.data(), left);
        copy_constant_edge(row + total - right * sizeof(T), fill.data(), right);
      }
    }
  }
}
#endif
template <class T, class Poll>
bool copy_padded_plane(Plane<const T> src, Plane<T> dst, const AxisPlan& ax,
                       const AxisPlan& ay, std::uint64_t ox, std::uint64_t oy,
                       std::uint64_t h, std::uint64_t w, std::uint64_t first,
                       std::uint64_t past, T border, Poll poll) {
  if (src.column != sizeof(T))
    return false;
  // The preceding descending run can also contain the first interior pixel.
  if (first > ox && ax.indices[first] > 0 &&
      ax.indices[first - 1] == ax.indices[first] - 1)
    --first;
  const auto left = first - ox, right = ox + w - past;
  if (left + right > 16 || (!left && !right))
    return false;
  const auto edge_matches = [&](std::uint64_t begin, std::uint64_t n,
                                bool constant) {
    for (std::uint64_t i = 0; i < n; ++i) {
      const auto index = ax.indices[begin + i];
      if (constant ? index >= 0
                   : index < 0 || index != ax.indices[begin] -
                                               static_cast<std::int64_t>(i))
        return false;
    }
    return true;
  };
  const bool constant = ax.indices[left ? ox : past] < 0;
  if (!edge_matches(ox, left, constant) || !edge_matches(past, right, constant))
    return false;
  const auto offset = [&](std::uint64_t x) {
    return (ax.indices[x] - src.origin_x) * src.column;
  };
  const auto middle = offset(first);
  const auto left_offset = !constant && left ? offset(ox) : 0;
  const auto right_offset = !constant && right ? offset(past) : 0;
  const auto total_bytes = w * sizeof(T);
  const auto inner = (past - first) * sizeof(T);
#if defined(__aarch64__) || defined(PS_GEO_AVX2_COPY)
  const auto band_rows = std::max<std::uint64_t>(1, 262144 / total_bytes);
#if defined(PS_GEO_AVX2_COPY)
  // Separate edge and interior passes use L1-sized strips for cached writes.
  const auto strip = stream_copy_rows(h, inner)
                         ? band_rows
                         : std::max<std::uint64_t>(1, 8192 / total_bytes);
  const bool fused_cached =
      inner >= 64 && h > (32768 - 1) / total_bytes &&
      !stream_copy_rows(h, inner) && use_vector_copy(h, inner) &&
      current_intel_core_type() == IntelCoreType::Efficiency;
  if (constant && !fused_cached && inner >= 64 && h <= 1048576 / total_bytes &&
      ay.runs.size() <= 3 && __builtin_cpu_supports("avx2") &&
      std::all_of(ay.runs.begin(), ay.runs.end(), [](const auto& run) {
        return run.index < 0 || run.step == 1 || run.count == 1;
      })) {
    if (left == 4 && right == 4)
      copy_constant_runs<T, true>(src, dst, ay, oy, h, w, middle, left, right,
                                  border, poll);
    else
      copy_constant_runs<T, false>(src, dst, ay, oy, h, w, middle, left, right,
                                   border, poll);
    return true;
  }
#else
  const auto strip = band_rows;
  const bool fused_cached = inner >= 16 && h <= (96 * 1024) / total_bytes;
#endif
  const auto padded_strips = [&](auto copy) {
    for (std::uint64_t y = 0; y < h; y += band_rows) {
      const auto n = std::min(h - y, band_rows);
      poll(n * w);
      copy(src.data, src.row, src.origin_y, middle, left_offset, right_offset,
           ay.indices.data() + oy + y,
           dst.data + static_cast<std::ptrdiff_t>(y) * dst.row, dst.row, n,
           left, right, inner, border);
    }
  };
#if defined(PS_GEO_SME2_COPY)
  if (!constant && !fused_cached && h <= (4 * 1024 * 1024) / total_bytes &&
      use_vector_copy(h, inner, 16384)) {
    if (h > (1024 * 1024 - 1) / inner)
      padded_strips(fused_padding<T, false, true, true>);
    else
      padded_strips(fused_padding<T, false, false, true>);
    return true;
  }
#endif
  if (fused_cached) {
    const bool four = left == 4 && right == 4;
    if (constant)
      padded_strips(four ? cached_pad_rows<T, true, true>
                         : cached_pad_rows<T, true, false>);
    else
      padded_strips(four ? cached_pad_rows<T, false, true>
                         : cached_pad_rows<T, false, false>);
    return true;
  }
#if defined(PS_GEO_SME2_COPY)
  if (inner >= 1024 && use_vector_copy(h, inner, 65536)) {
    const bool streaming = h > (1024 * 1024 - 1) / inner;
    if (constant)
      padded_strips(streaming ? fused_padding<T, true, true>
                              : fused_padding<T, true, false>);
    else
      padded_strips(streaming ? fused_padding<T, false, true>
                              : fused_padding<T, false, false>);
    return true;
  }
#endif
#endif
  std::array<T, 16> fill;
  if (constant)
    fill.fill(border);
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
  // Process the interior and borders of each band before advancing.
  if (inner &&
#if defined(PS_GEO_SME2_COPY)
      h <= (3 * 1024 * 1024) / inner &&
#endif
      use_vector_copy(h, inner, 65536)) {
    for (std::uint64_t y = 0; y < h; y += strip) {
      const auto count = std::min(h - y, strip);
      const auto* indices = ay.indices.data() + oy + y;
      auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
      poll(count * w);
      copy_row_strip<true>(src.data, src.row, out + left * sizeof(T), dst.row,
                           count, inner, h, indices, src.origin_y, middle);
      for (std::uint64_t i = 0; i < count; ++i) {
        auto* edge = out + static_cast<std::ptrdiff_t>(i) * dst.row;
        if (indices[i] < 0) {
          for (std::uint64_t x = 0; x < w; ++x)
            std::memcpy(edge + x * sizeof(T), &border, sizeof(T));
          continue;
        }
        if (constant) {
          copy_constant_edge(edge, fill.data(), left);
          copy_constant_edge(edge + (w - right) * sizeof(T), fill.data(),
                             right);
        } else {
          const auto* source = src.data + (indices[i] - src.origin_y) * src.row;
          reverse_short_edge<T>(source + left_offset, edge, left);
          reverse_short_edge<T>(source + right_offset,
                                edge + (w - right) * sizeof(T), right);
        }
      }
    }
    return true;
  }
#endif
  const ImageRowCopy copy(h, inner, dst.row);
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w);
    auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
    const auto sy = ay.indices[oy + y];
    if (sy < 0) {
      if (y && ay.indices[oy + y - 1] < 0) {
        std::memcpy(out, out - dst.row, total_bytes);
      } else {
        for (std::uint64_t x = 0; x < w; ++x)
          std::memcpy(out + x * sizeof(T), &border, sizeof(T));
      }
      continue;
    }
    const auto* row = src.data + (sy - src.origin_y) * src.row;
    copy.copy(out + left * sizeof(T), row + middle, inner);
    if (constant) {
      copy_constant_edge(out, fill.data(), left);
      copy_constant_edge(out + (w - right) * sizeof(T), fill.data(), right);
    } else {
      reverse_short_edge<T>(row + left_offset, out, left);
      reverse_short_edge<T>(row + right_offset, out + (w - right) * sizeof(T),
                            right);
    }
  }
  return true;
}
struct NearestSpan {
  std::uint64_t first, count;
  std::int64_t source;
  unsigned phase;
};
#if defined(PS_GEO_SME2_COPY)
template <class T>
__attribute__((target("sme2"), noinline)) __arm_locally_streaming void
fractional_table_strip(Plane<const T> src, Plane<T> dst, std::uint64_t w,
                       std::uint64_t h, const std::int64_t* xindex,
                       const std::int64_t* yindex, const NearestSpan* spans,
                       unsigned count) {
  constexpr unsigned words = sizeof(T) / sizeof(std::uint32_t);
  static_assert(words == 1 || words == 2);
  const auto lanes = svcntw();
  const auto per_packet = 2 * lanes / words;
  // A pair of output pixels occupies two of every three source pixels.
  // Keep both 32-bit halves of a 64-bit pixel adjacent in the lookup.
  const auto lane = svindex_u32(0, 1);
  const auto pairs = svlsr_n_u32_x(svptrue_b32(), lane, words == 1 ? 1 : 2);
  const auto first = svmla_n_u32_x(svptrue_b32(), lane, pairs, words);
  const auto second = svadd_u32_x(svptrue_b32(), first,
                                  svand_n_u32_x(svptrue_b32(), lane, words));
  // Copy gaps and short packet tails across the strip first. Alternating
  // cached single-word stores and streaming packet stores on every row
  // stalls odd-width copies. The index plan owns every fringe selection.
  std::uint64_t first_unwritten = 0;
  for (unsigned j = 0; j <= count; ++j) {
    const auto end = j < count ? spans[j].first : w;
    if (first_unwritten < end) {
      for (std::uint64_t y = 0; y < h; ++y) {
        const auto* row = src.data + (yindex[y] - src.origin_y) * src.row;
        auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
        for (auto x = first_unwritten; x < end; ++x)
          std::memcpy(out + x * sizeof(T),
                      row + (xindex[x] - src.origin_x) * src.column, sizeof(T));
      }
    }
    if (j < count) {
      const auto span = spans[j];
      first_unwritten = span.first + span.count - span.count % per_packet;
    }
  }
  for (std::uint64_t y = 0; y < h; ++y) {
    const auto* row = src.data + (yindex[y] - src.origin_y) * src.row;
    auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
    for (unsigned j = 0; j < count; ++j) {
      const auto span = spans[j];
      const auto x = span.first;
      const auto* input = row + (span.source - src.origin_x) * src.column;
      const auto indices = span.phase == 1 ? first : second;
      const auto right = svadd_n_u32_x(svptrue_b32(), indices, lanes / 2);
      std::uint64_t k = 0;
      for (; span.count - k >= per_packet; k += per_packet) {
        const auto* p = reinterpret_cast<const std::uint32_t*>(
            input + 3 * (k / 2) * sizeof(T));
        const auto a = svld1_u32(svptrue_b32(), p);
        const auto b = svld1_u32(svptrue_b32(), p + lanes);
        // The final phase-one packet ends one pixel before its third
        // source vector ends. That pixel may lie outside the input view.
        const auto last_words =
            lanes -
            (span.count - k == per_packet && span.phase == 1 ? words : 0);
        const auto c =
            svld1_u32(svwhilelt_b32_u64(0, last_words), p + 2 * lanes);
        const auto lo = svtbl2_u32(svcreate2_u32(a, b), indices);
        const auto hi = svtbl2_u32(svcreate2_u32(b, c), right);
        svstnt1_u32_x2(
            svptrue_c32(),
            reinterpret_cast<std::uint32_t*>(out + (x + k) * sizeof(T)),
            svcreate2_u32(lo, hi));
      }
    }
  }
}
#endif
enum class NearestSpanCopy { Native, Cached, Streaming, PackedStreaming };
#if defined(PS_GEO_AVX2_COPY)
template <class T>
bool stream_nearest_plane(Plane<T> dst, std::uint64_t h, std::uint64_t w) {
  return w && h > (4 * 1024 * 1024 - 1) / (w * sizeof(T)) &&
         dst.row % static_cast<std::ptrdiff_t>(sizeof(T)) == 0 &&
         reinterpret_cast<std::uintptr_t>(dst.data) % sizeof(T) == 0;
}
template <unsigned Phase, class T>
__attribute__((target("avx2"), always_inline)) inline __m256i nearest_triplets(
    const unsigned char* src) {
  __m128i lo, hi;
  if constexpr (sizeof(T) == 8) {
    const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src));
    if constexpr (Phase == 1) {
      lo = a;
      hi = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 24));
    } else {
      const auto b =
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 16));
      const auto c =
          _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + 32));
      lo = _mm_unpacklo_epi64(a, b);
      hi = _mm_unpackhi_epi64(b, c);
    }
  } else {
    const auto* p = reinterpret_cast<const float*>(src);
    constexpr int select = _MM_SHUFFLE(3, 3 - Phase, Phase, 0);
    lo = _mm_castps_si128(
        _mm_shuffle_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + Phase), select));
    hi = _mm_castps_si128(_mm_shuffle_ps(_mm_loadu_ps(p + 6),
                                         _mm_loadu_ps(p + 6 + Phase), select));
  }
  return _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
}
// The streaming dispatch guarantees natural alignment for a single word.
// Keep scalar edges on the same store policy as the adjacent AVX2 packets.
template <class T, bool Streaming>
inline void store_nearest_word(unsigned char* out, const unsigned char* input) {
  static_assert(sizeof(T) == 4 || sizeof(T) == 8);
  if constexpr (!Streaming) {
    std::memcpy(out, input, sizeof(T));
  } else if constexpr (sizeof(T) == 8) {
    using Word = long long;  // NOLINT(runtime/int) Required by the intrinsic.
    Word bits;
    std::memcpy(&bits, input, sizeof(bits));
    _mm_stream_si64(reinterpret_cast<Word*>(out), bits);
  } else {
    std::int32_t bits;
    std::memcpy(&bits, input, sizeof(bits));
    _mm_stream_si32(reinterpret_cast<std::int32_t*>(out), bits);
  }
}
// Pack two eight-pixel intervals from three nonoverlapping vector loads.
template <unsigned Phase>
__attribute__((target("avx2"), always_inline)) inline void
stream_nearest_sixteen(const unsigned char* src, unsigned char* out) {
  const auto first = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src));
  const auto middle =
      _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + 32));
  const auto last =
      _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + 64));
  const auto a = _mm256_permute2x128_si256(first, middle, 0x30);
  const auto b = _mm256_permute2x128_si256(first, last, 0x21);
  const auto c = _mm256_permute2x128_si256(middle, last, 0x30);
  constexpr int select = _MM_SHUFFLE(3, 3 - Phase, Phase, 0);
  const auto right = _mm256_alignr_epi8(b, a, 4 * Phase);
  const auto high_left = _mm256_alignr_epi8(c, b, 8);
  const auto high_right = _mm256_alignr_epi8(c, b, 8 + 4 * Phase);
  const auto low = _mm256_castps_si256(_mm256_shuffle_ps(
      _mm256_castsi256_ps(a), _mm256_castsi256_ps(right), select));
  const auto high = _mm256_castps_si256(_mm256_shuffle_ps(
      _mm256_castsi256_ps(high_left), _mm256_castsi256_ps(high_right), select));
  _mm256_stream_si256(reinterpret_cast<__m256i*>(out),
                      _mm256_permute2x128_si256(low, high, 0x20));
  _mm256_stream_si256(reinterpret_cast<__m256i*>(out + 32),
                      _mm256_permute2x128_si256(low, high, 0x31));
}
template <class T, NearestSpanCopy Copy>
__attribute__((target("avx2"))) void fractional_span_avx2(
    const unsigned char* input, unsigned char* out, std::uint64_t count,
    unsigned phase) {
  constexpr auto lanes = 32 / sizeof(T);
  constexpr bool streaming = Copy != NearestSpanCopy::Cached;
  const auto source_index = [phase](std::uint64_t k) {
    return 3 * (k / 2) + (k % 2) * phase;
  };
  std::uint64_t k = 0;
  while (k < count &&
         (reinterpret_cast<std::uintptr_t>(out + k * sizeof(T)) & 31)) {
    store_nearest_word<T, streaming>(out + k * sizeof(T),
                                     input + source_index(k) * sizeof(T));
    ++k;
  }
  // Consuming an odd prefix swaps the distances to the next two samples.
  const auto step = k % 2 ? 3 - phase : phase;
  if constexpr (Copy == NearestSpanCopy::PackedStreaming && sizeof(T) == 4) {
    // A subsequent selection guarantees that all 24 source words are in
    // the view. The final eight-pixel packets read only selected extents.
    for (; count - k > 16; k += 16) {
      const auto* p = input + source_index(k) * sizeof(T);
      auto* dest = out + k * sizeof(T);
      if (step == 1)
        stream_nearest_sixteen<1>(p, dest);
      else
        stream_nearest_sixteen<2>(p, dest);
    }
  }
  for (; count - k >= lanes; k += lanes) {
    const auto* src = input + source_index(k) * sizeof(T);
    const auto packed =
        step == 1 ? nearest_triplets<1, T>(src) : nearest_triplets<2, T>(src);
    auto* dest = reinterpret_cast<__m256i*>(out + k * sizeof(T));
    if constexpr (streaming)
      _mm256_stream_si256(dest, packed);
    else
      _mm256_store_si256(dest, packed);
  }
  for (; k < count; ++k)
    store_nearest_word<T, streaming>(out + k * sizeof(T),
                                     input + source_index(k) * sizeof(T));
}
#endif
template <class T, NearestSpanCopy Copy = NearestSpanCopy::Native>
void fractional_strip(Plane<const T> src, Plane<T> dst, std::uint64_t w,
                      std::uint64_t h, const std::int64_t* xindex,
                      const std::int64_t* yindex, const NearestSpan* spans,
                      unsigned count) {
  for (std::uint64_t y = 0; y < h; ++y) {
    const auto* row = src.data + (yindex[y] - src.origin_y) * src.row;
    auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
    std::uint64_t x = 0;
    for (unsigned j = 0; j <= count; ++j) {
      const auto limit = j < count ? spans[j].first : w;
      for (; x < limit; ++x) {
        const auto* input = row + (xindex[x] - src.origin_x) * src.column;
#if defined(PS_GEO_AVX2_COPY)
        if constexpr (Copy == NearestSpanCopy::Streaming ||
                      Copy == NearestSpanCopy::PackedStreaming)
          store_nearest_word<T, true>(out + x * sizeof(T), input);
        else
#endif
          std::memcpy(out + x * sizeof(T), input, sizeof(T));
      }
      if (j == count)
        break;
      const auto span = spans[j];
      const auto* in = row + (span.source - src.origin_x) * src.column;
      auto* dest = out + x * sizeof(T);

#if defined(PS_GEO_AVX2_COPY)
      if constexpr (Copy != NearestSpanCopy::Native) {
        fractional_span_avx2<T, Copy>(in, dest, span.count, span.phase);
        x += span.count;
        continue;
      }
#endif
#if defined(__aarch64__)
      if constexpr (sizeof(T) == 8) {
        if (span.phase == 2) {
          // The first and third words of each source triplet are selected.
          // Two triplets end exactly at the fourth selected word.
          for (std::uint64_t k = 0; k < span.count; k += 4) {
            const auto* p = reinterpret_cast<const std::uint64_t*>(
                in + 3 * (k / 2) * sizeof(T));
            const auto words = vld3q_u64(p);
            vst2q_u64(reinterpret_cast<std::uint64_t*>(dest + k * sizeof(T)),
                      (uint64x2x2_t{words.val[0], words.val[2]}));
          }
          x += span.count;
          continue;
        }
      }
#endif
      // Phase one selects pairs at 3*k and 3*k+1. Phase two starts
      // with a singleton, then selects pairs at 3*k+2 and 3*k+3.
      const unsigned lead = span.phase == 2;
      if (lead)
        std::memcpy(dest, in, sizeof(T));
      const auto pairs = (span.count - lead) / 2;
      const auto* p = in + 2 * lead * sizeof(T);
      auto* q = dest + lead * sizeof(T);
      for (std::uint64_t k = 0; k < pairs; ++k)
        std::memcpy(q + 2 * k * sizeof(T), p + 3 * k * sizeof(T),
                    2 * sizeof(T));
      if (lead)
        std::memcpy(dest + (span.count - 1) * sizeof(T),
                    in + (3 * (span.count / 2 - 1) + 2) * sizeof(T), sizeof(T));

      x += span.count;
    }
  }
#if defined(PS_GEO_AVX2_COPY)
  if constexpr (Copy == NearestSpanCopy::Streaming ||
                Copy == NearestSpanCopy::PackedStreaming)
    _mm_sfence();
#endif
}
template <class T, class Read, class Poll>
void indexed_copy(Read src, Plane<T> dst, const AxisPlan& ax,
                  const AxisPlan& ay, std::uint64_t ox, std::uint64_t oy,
                  std::uint64_t h, std::uint64_t w, T border, Poll poll) {
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
  if constexpr (std::is_same_v<Read, ImageReader<T>> &&
                (sizeof(T) == 4 || sizeof(T) == 8)) {
    if (src.regular && dst.column == sizeof(T) && ax.runs.size() == 1 &&
        ay.runs.size() == 1 && ax.runs.front().step == 2 &&
        ay.runs.front().step == 2 && ax.runs.front().index >= 0 &&
        ay.runs.front().index >= 0) {
      // Count selected samples up to the next input tile on each axis.
      const auto tile_samples = [&](std::int64_t index) {
        const auto within =
            static_cast<std::uint64_t>(index) & (src.extent - 1);
        return (src.extent - within + 1) / 2;
      };
      for (std::uint64_t y = 0; y < h;) {
        const auto sy = ay.indices[oy + y];
        const auto rows = std::min(h - y, tile_samples(sy));
        for (std::uint64_t x = 0; x < w;) {
          const auto sx = ax.indices[ox + x];
          const auto cols = std::min(w - x, tile_samples(sx));
          src.locate(sy, sx);
          const Plane<const T> view{src.data, src.row, src.column, src.origin_y,
                                    src.origin_x};
          auto part = dst;
          part.data += static_cast<std::ptrdiff_t>(y) * part.row +
                       static_cast<std::ptrdiff_t>(x) * part.column;
          indexed_copy(view, part, ax, ay, ox + x, oy + y, rows, cols, border,
                       poll);
          x += cols;
        }
        y += rows;
      }
      return;
    }
  }
  if constexpr (std::is_same_v<Read, Plane<const T>> &&
                (sizeof(T) == 4 || sizeof(T) == 8)) {
    if (src.column == sizeof(T) && dst.column == sizeof(T) &&
        ax.runs.size() == 1 && ax.runs[0].step == 2 && ax.runs[0].index >= 0 &&
        ay.all_unit && !ay.has_constant
#if defined(PS_GEO_AVX2_COPY)
        && w >= 8 && __builtin_cpu_supports("avx2")
#endif
    ) {
      const auto* start =
          src.data + (ax.indices[ox] - src.origin_x) * src.column;
#if defined(PS_GEO_SME2_COPY)
      if (!use_vector_copy(h, w * sizeof(T))) {
        // The horizontal stride is known for the whole requested region.
        // Short rows can run directly without entering streaming mode.
        for (std::uint64_t y = 0; y < h; ++y) {
          poll(w);
          const auto* line =
              start + (ay.indices[oy + y] - src.origin_y) * src.row;
          decimate_row<T>(
              line, dst.data + static_cast<std::ptrdiff_t>(y) * dst.row, w);
        }
        return;
      }
#endif
      const auto rows = std::max<std::uint64_t>(1, 262144 / (w * sizeof(T)));
#if defined(PS_GEO_AVX2_COPY)
      const auto copy = stream_nearest_plane(dst, h, w)
                            ? decimate_strip<T, true>
                            : decimate_strip<T, false>;
#else
      const auto copy = decimate_strip<T>;
#endif
      for (std::uint64_t y = 0; y < h; y += rows) {
        const auto n = std::min(rows, h - y);
        poll(n * w);
        copy(start, src.row,
             dst.data + static_cast<std::ptrdiff_t>(y) * dst.row, dst.row,
             ay.indices.data() + oy + y, src.origin_y, n, w);
      }
      return;
    }
  }
#endif
  if constexpr (std::is_same_v<Read, Plane<const T>> &&
                (sizeof(T) == 4 || sizeof(T) == 8)) {
    if (ax.has_pair_packets && ax.all_unit && ay.all_unit && !ax.has_constant &&
        !ay.has_constant && dst.column == sizeof(T) &&
        src.column == sizeof(T) && ox % 8 == 0 && w >= 64 && w <= 16384 &&
        h >= 8) {
      std::array<NearestSpan, 8> segments{};
      unsigned n = 0;
      std::uint64_t covered = 0;
      for (std::uint64_t x = 0; x + 8 <= w; x += 8) {
        const auto step = ax.packets[(ox + x) / 8].pair_step;
        if (!step)
          continue;
        const auto base = ax.indices[ox + x];
        if (n && segments[n - 1].first + segments[n - 1].count == x &&
            segments[n - 1].phase == step &&
            base - segments[n - 1].source ==
                static_cast<std::int64_t>(3 * (segments[n - 1].count / 2))) {
          segments[n - 1].count += 8;
        } else {
          if (n == segments.size()) {
            covered = 0;
            break;
          }
          segments[n++] = {x, 8, base, step};
        }
        covered += 8;
      }
      if (covered >= w - w / 4) {
        const auto rows = std::max<std::uint64_t>(1, 262144 / (w * sizeof(T)));
#if defined(PS_GEO_AVX2_COPY)
        auto copy = fractional_strip<T>;
        if (stream_nearest_plane(dst, h, w) && __builtin_cpu_supports("avx2")) {
          copy = fractional_strip<T, NearestSpanCopy::Streaming>;
          if constexpr (sizeof(T) == 4) {
            const auto core = current_intel_core_type();
            if (core == IntelCoreType::Performance)
              copy = fractional_strip<T, NearestSpanCopy::PackedStreaming>;
            else if (core == IntelCoreType::Efficiency)
              copy = fractional_strip<T, NearestSpanCopy::Cached>;
          }
        }
#elif defined(PS_GEO_SME2_COPY)
        const auto copy = use_vector_copy(h, w * sizeof(T))
                              ? fractional_table_strip<T>
                              : fractional_strip<T>;
#else
        const auto copy = fractional_strip<T>;
#endif
        for (std::uint64_t y = 0; y < h; y += rows) {
          const auto height = std::min(rows, h - y);
          poll(height * w);
          auto part = dst;
          part.data += static_cast<std::ptrdiff_t>(y) * part.row;
          copy(src, part, w, height, ax.indices.data() + ox,
               ay.indices.data() + oy + y, segments.data(), n);
        }
        return;
      }
    }
  }
  // Most padded rows have one contiguous interior, also when the source
  // spans multiple tiles. Resolve each interior tile once, leaving only the
  // short border intervals to indexed sampling.
  if (dst.column == sizeof(T) && w >= 16 && ax.runs.size() <= 8) {
    for (const auto& run : ax.runs) {
      if (run.step != 1 || run.index < 0)
        continue;
      const auto first = std::max(run.first, ox);
      const auto past = std::min(run.first + run.count, ox + w);
      if (past <= first)
        continue;
      if constexpr (std::is_same_v<Read, Plane<const T>>) {
        if (copy_padded_plane(src, dst, ax, ay, ox, oy, h, w, first, past,
                              border, poll))
          return;
      }
      if (past - first < w - 8)
        continue;
      if constexpr (std::is_same_v<Read, ImageReader<T>>) {
        if (!src.regular)
          break;
      }
      const auto start =
          run.index + static_cast<std::int64_t>(first - run.first);
      for (std::uint64_t y = 0; y < h; ++y) {
        poll(w);
        auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
        const auto sy = ay.indices[oy + y];
        if (y && sy == ay.indices[oy + y - 1]) {
          std::memcpy(out, out - dst.row, w * sizeof(T));
          continue;
        }
        if (sy < 0) {
          for (std::uint64_t x = 0; x < w; ++x)
            std::memcpy(out + x * sizeof(T), &border, sizeof(T));
          continue;
        }
        const auto scan = source_row(src, sy);
        const auto edge = [&](std::uint64_t x) {
          const auto index = ax.indices[x];
          const auto value = index < 0 ? border : scan.get(index);
          std::memcpy(out + (x - ox) * sizeof(T), &value, sizeof(T));
        };
        for (auto x = ox; x < first; ++x)
          edge(x);
        for (auto x = first; x < past;) {
          const auto index = start + static_cast<std::int64_t>(x - first);
          auto count = past - x;
          if constexpr (std::is_same_v<Read, ImageReader<T>>)
            count = std::min(count,
                             src.extent - (static_cast<std::uint64_t>(index) &
                                           (src.extent - 1)));
          with_row_range(scan, index, index + count - 1, [&](const auto& row) {
            using Row = std::decay_t<decltype(row)>;
            if constexpr (std::is_same_v<Row, PlaneRow<T>>) {
              if (row.column == sizeof(T)) {
                std::memcpy(out + (x - ox) * sizeof(T),
                            row.data + (index - row.origin) * row.column,
                            count * sizeof(T));
                return;
              }
            }
            for (std::uint64_t j = 0; j < count; ++j) {
              const auto value = row.get(index + j);
              std::memcpy(out + (x - ox + j) * sizeof(T), &value, sizeof(T));
            }
          });
          x += count;
        }
        for (auto x = past; x < ox + w; ++x)
          edge(x);
      }
      return;
    }
  }
  if constexpr (std::is_same_v<Read, Plane<const T>>) {
    if (src.column == sizeof(T) && dst.column == sizeof(T)) {
      const auto* input = src.data;
      auto* output = dst.data;
      const auto input_row = src.row, output_row = dst.row;
      const auto tripled = ax.extra_duplicate;
      const bool duplicated = ax.duplicate_prefix && w >= 2 && !ox &&
                              w == ax.indices.size() &&
                              (w % 2) == (tripled != UINT64_MAX);
#if defined(PS_GEO_SME2_COPY) || defined(PS_GEO_AVX2_COPY)
      if constexpr (sizeof(T) == 4 || sizeof(T) == 8) {
        if (duplicated && tripled == UINT64_MAX && ay.all_unit &&
            !ay.has_constant &&
#if defined(PS_GEO_SME2_COPY)
            use_vector_copy(h, w * sizeof(T))
#else
            w >= 16 &&
            (h == 1 || h > (4 * 1024 * 1024 - 1) / (w * sizeof(T))) &&
            __builtin_cpu_supports("avx2")
#endif
        ) {
          const auto* start =
              input + (ax.indices.front() - src.origin_x) * src.column;
          const auto rows =
              std::max<std::uint64_t>(1, 262144 / (w * sizeof(T)));
          const auto expand = [&](auto streaming) {
            for (std::uint64_t y = 0; y < h; y += rows) {
              const auto n = std::min(rows, h - y);
              poll(n * w);
              expand_rows<T, decltype(streaming)::value>(
                  start, output + static_cast<std::ptrdiff_t>(y) * output_row,
                  output_row, ay.indices.data() + oy + y, src.origin_y,
                  input_row, n, w / 2);
            }
          };
#if defined(PS_GEO_AVX2_COPY)
          // A pair-sized prefix can reach a 32-byte boundary on both rows.
          if (h > 1 && output_row % 32 == 0 &&
              reinterpret_cast<std::uintptr_t>(output) % (2 * sizeof(T)) == 0) {
            expand(std::true_type{});
            return;
          }
#endif
          expand(std::false_type{});
          return;
        }
      }
#endif
      std::int64_t previous = INT64_MIN;
      for (std::uint64_t y = 0; y < h; ++y) {
        poll(w);
        const auto sy = ay.indices[y + oy];
        auto* out = output + static_cast<std::ptrdiff_t>(y) * output_row;
        if (y && sy == previous) {
          std::memcpy(out, out - output_row, w * sizeof(T));
          continue;
        }
        previous = sy;
        if (sy < 0) {
          for (std::uint64_t x = 0; x < w; ++x)
            std::memcpy(out + x * sizeof(T), &border, sizeof(T));
          continue;
        }
        const auto* line = input + (sy - src.origin_y) * input_row;
        if (duplicated) {
          const auto* begin =
              line + (ax.runs.front().index - src.origin_x) * sizeof(T);
          if (tripled == UINT64_MAX) {
            duplicate_row<T>(begin, out, w / 2);
          } else {
            duplicate_row<T>(begin, out, tripled / 2);
            const auto* value = begin + (tripled / 2) * sizeof(T);
            for (unsigned j = 0; j < 3; ++j)
              std::memcpy(out + (tripled + j) * sizeof(T), value, sizeof(T));
            duplicate_row<T>(value + sizeof(T), out + (tripled + 3) * sizeof(T),
                             (w - tripled - 3) / 2);
          }
          continue;
        }
        // Short irregular runs cost more to dispatch than an indexed load.
        if (ax.runs.size() > w / 8) {
          const auto* indices = ax.indices.data() + ox;
          if (!ax.has_constant) {
            std::uint64_t x = 0;
            if (ax.has_pair_packets && ox % 8 == 0) {
              const PlaneRow<T> scan{line, sizeof(T), src.origin_x};
              for (; x + 8 <= w; x += 8) {
                if (x && (x & 1023) == 0)
                  poll(0);
                indexed_packet<T>(scan, out + x * sizeof(T), ax, ox + x);
              }
            }
            for (; x < w; ++x)
              std::memcpy(out + x * sizeof(T),
                          line + (indices[x] - src.origin_x) * sizeof(T),
                          sizeof(T));
          } else {
            for (std::uint64_t x = 0; x < w; ++x) {
              const auto index = indices[x];
              if (index < 0)
                std::memcpy(out + x * sizeof(T), &border, sizeof(T));
              else
                std::memcpy(out + x * sizeof(T),
                            line + (index - src.origin_x) * sizeof(T),
                            sizeof(T));
            }
          }
          continue;
        }
        for (const auto& run : ax.runs) {
          const auto begin = std::max(run.first, ox),
                     end = std::min(run.first + run.count, ox + w);
          if (begin >= end)
            continue;
          auto* dest = out + (begin - ox) * sizeof(T);
          auto index = run.index +
                       static_cast<std::int64_t>(begin - run.first) * run.step;
          const auto n = end - begin;
          if (run.index < 0) {
            for (std::uint64_t x = 0; x < n; ++x)
              std::memcpy(dest + x * sizeof(T), &border, sizeof(T));
            continue;
          }
          const auto* source = line + (index - src.origin_x) * sizeof(T);
          if (run.step == 1) {
            std::memcpy(dest, source, n * sizeof(T));
          } else if (run.step == -1) {
            reverse_row<T>(source, dest, n);
          } else if (run.step == 2) {
            decimate_row<T>(source, dest, n);
          } else if (run.step == 0) {
            T value;
            std::memcpy(&value, source, sizeof(T));
            for (std::uint64_t x = 0; x < n; ++x)
              std::memcpy(dest + x * sizeof(T), &value, sizeof(T));
          } else {
            for (std::uint64_t x = 0; x < n; ++x)
              std::memcpy(dest + x * sizeof(T),
                          source + static_cast<std::ptrdiff_t>(x) * run.step *
                                       static_cast<std::ptrdiff_t>(sizeof(T)),
                          sizeof(T));
          }
        }
      }
      return;
    }
  }
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(w);
    const auto sy = ay.indices[y + oy];
    if (sy < 0) {
      for (std::uint64_t x = 0; x < w; ++x)
        dst.put(y, x, border);
      continue;
    }
    const auto scan = source_row(src, sy);
    std::uint64_t x = 0;
    if (ax.has_pair_packets && !ax.has_constant && ox % 8 == 0 &&
        dst.column == sizeof(T)) {
      auto* out = dst.data + y * dst.row;
      for (; x + 8 <= w; x += 8) {
        if (x && (x & 1023) == 0)
          poll(0);
        indexed_packet<T>(scan, out + x * sizeof(T), ax, ox + x);
      }
    }
    for (; x < w; ++x) {
      const auto sx = ax.indices[x + ox];
      dst.put(y, x, sx < 0 ? border : scan.get(sx));
    }
  }
}
#if defined(__aarch64__) || defined(__SSE2__)
// Produce two horizontal phases on each of two output rows per input interval.
template <class T, class V, bool FourRows = false>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
unsigned quarter_strip(const unsigned char* top, const unsigned char* bottom,
                       unsigned char* first, unsigned char* second,
                       unsigned count, const unsigned char* third = nullptr,
                       std::ptrdiff_t output_pitch = 0) {
  constexpr unsigned lanes = sizeof(V) / sizeof(T);
  unsigned i = 0;
  for (; i + lanes <= count; i += lanes) {
    V a, b, c, d;
    std::memcpy(&a, top + i * sizeof(T), sizeof(V));
    std::memcpy(&b, top + (i + 1) * sizeof(T), sizeof(V));
    std::memcpy(&c, bottom + i * sizeof(T), sizeof(V));
    std::memcpy(&d, bottom + (i + 1) * sizeof(T), sizeof(V));
    [[maybe_unused]] V e, f;
#if defined(PS_GEO_AVX2_COPY)
    if constexpr (FourRows) {
      static_assert(sizeof(T) == 4 && lanes == 4);
      std::memcpy(&e, third + i * sizeof(T), sizeof(V));
      std::memcpy(&f, third + (i + 1) * sizeof(T), sizeof(V));
      // If the combined magnitude bits are below the limit, each source is
      // bounded. Resolve mixed exponent patterns with exact comparisons.
      const auto bits = _mm_castps_si128(_mm_or_ps(
          _mm_or_ps(a, b), _mm_or_ps(_mm_or_ps(c, d), _mm_or_ps(e, f))));
      const auto large = [](__m128i v) {
        return _mm_cmpgt_epi32(_mm_and_si128(v, _mm_set1_epi32(INT32_MAX)),
                               _mm_set1_epi32(0x40000000));
      };
      if (_mm_movemask_epi8(large(bits))) {
        const auto any = [&](V l, V r) {
          return _mm_or_si128(large(_mm_castps_si128(l)),
                              large(_mm_castps_si128(r)));
        };
        if (_mm_movemask_epi8(
                _mm_or_si128(any(a, b), _mm_or_si128(any(c, d), any(e, f)))))
          break;
      }
    }
#endif
    if constexpr (sizeof(T) == 4 && !FourRows) {
      // Same finite amplitude gate as the single-interval FP32 kernel.
#if defined(__aarch64__)
      const auto mag = [](float32x4_t v) {
        return vandq_u32(vreinterpretq_u32_f32(v), vdupq_n_u32(INT32_MAX));
      };
      const auto maximum =
          vmaxq_u32(vmaxq_u32(mag(a), mag(b)), vmaxq_u32(mag(c), mag(d)));
      if (vmaxvq_u32(maximum) > UINT32_C(0x40000000))
#else
      static_assert(lanes == 4 || lanes == 8);
      bool outside = false;
#if defined(__x86_64__) && defined(__clang__)
      if constexpr (lanes == 8) {
        const auto large =
            [](__m256 v) __attribute__((target("avx2"), always_inline)) {
              return _mm256_cmpgt_epi32(
                  _mm256_and_si256(_mm256_castps_si256(v),
                                   _mm256_set1_epi32(INT32_MAX)),
                  _mm256_set1_epi32(0x40000000));
            };  // NOLINT(readability/braces)
        const auto top_large = _mm256_or_si256(large(a), large(b));
        const auto bottom_large = _mm256_or_si256(large(c), large(d));
        outside =
            _mm256_movemask_epi8(_mm256_or_si256(top_large, bottom_large)) != 0;
      }
#endif
      if constexpr (lanes == 4) {
        const auto large = [](__m128 v) {
          return _mm_cmpgt_epi32(
              _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(INT32_MAX)),
              _mm_set1_epi32(0x40000000));
        };
        outside = _mm_movemask_epi8(
                      _mm_or_si128(_mm_or_si128(large(a), large(b)),
                                   _mm_or_si128(large(c), large(d)))) != 0;
      }
      if (outside)
#endif
        break;
    }
    const V p = a * T(.75) + b * T(.25), q = b * T(.75) + a * T(.25);
    const V r = c * T(.75) + d * T(.25), t = d * T(.75) + c * T(.25);
    const auto store = [&](unsigned char* out, V even, V odd)
#if defined(__x86_64__) && defined(__clang__)
                           __attribute__((target("avx2"), always_inline))
#endif
    {
      if constexpr (lanes == 8) {
        const V low =
            __builtin_shufflevector(even, odd, 0, 8, 1, 9, 2, 10, 3, 11);
        const V high =
            __builtin_shufflevector(even, odd, 4, 12, 5, 13, 6, 14, 7, 15);
        std::memcpy(out, &low, sizeof(V));
        std::memcpy(out + sizeof(V), &high, sizeof(V));
      } else if constexpr (lanes == 4) {
        const V low = __builtin_shufflevector(even, odd, 0, 4, 1, 5);
        const V high = __builtin_shufflevector(even, odd, 2, 6, 3, 7);
        std::memcpy(out, &low, sizeof(V));
        std::memcpy(out + sizeof(V), &high, sizeof(V));
      } else {
        const V low = __builtin_shufflevector(even, odd, 0, 2);
        const V high = __builtin_shufflevector(even, odd, 1, 3);
        std::memcpy(out, &low, sizeof(V));
        std::memcpy(out + sizeof(V), &high, sizeof(V));
      }
    };
    store(first + 2 * i * sizeof(T), p * T(.75) + r * T(.25),
          q * T(.75) + t * T(.25));
    store(second + 2 * i * sizeof(T), r * T(.75) + p * T(.25),
          t * T(.75) + q * T(.25));
    if constexpr (FourRows) {
      const V u = e * T(.75) + f * T(.25), v = f * T(.75) + e * T(.25);
      store(second + output_pitch + 2 * i * sizeof(T), r * T(.75) + u * T(.25),
            t * T(.75) + v * T(.25));
      store(second + 2 * output_pitch + 2 * i * sizeof(T),
            u * T(.75) + r * T(.25), v * T(.75) + t * T(.25));
    }
  }
  return i;
}
template <class T, class Read, class Poll>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
void quarter_resize(Read src, Plane<T> dst, const AxisPlan& ax,
                    const AxisPlan& ay, std::uint64_t ox, std::uint64_t oy,
                    std::uint64_t h, std::uint64_t w, Poll poll) {
#if defined(__x86_64__) && defined(__clang__)
  const auto core = w >= 16 && h > 4095 / w ? current_intel_core_type()
                                            : IntelCoreType::Other;
  const bool wide_strip = core == IntelCoreType::Performance;
#endif
  const auto pixel = [&](std::uint64_t y, std::uint64_t x) {
    const auto& px = ax.pairs[ox + x];
    const auto& py = ay.pairs[oy + y];
    if (px.b == 0 && py.b == 0) {
      dst.put(y, x, src.get(py.first, px.first));
      return;
    }
    const auto horizontal = [&](std::int64_t sy) {
      const double a = src.get(sy, px.first);
      return px.b == 0 ? a
                       : px.a * a +
                             px.b * static_cast<double>(src.get(sy, px.second));
    };
    const double a = horizontal(py.first);
    const double sum = py.b == 0 ? a : py.a * a + py.b * horizontal(py.second);
    dst.put(y, x, static_cast<T>(sum));
  };
  const auto complementary = [](const AxisPlan& axis, std::uint64_t i) {
    const auto& a = axis.pairs[i];
    const auto& b = axis.pairs[i + 1];
    return a.a == .75 && a.first != a.second && b.a == .25 &&
           a.first == b.first && a.second == b.second;
  };
  for (std::uint64_t y = 0; y < h;) {
    if (y + 1 == h || !complementary(ay, oy + y)) {
      poll(6 * w);
      for (std::uint64_t x = 0; x < w; ++x) {
        if (x && (x & 1023) == 0)
          poll(0);
        pixel(y, x);
      }
      ++y;
      continue;
    }
#if defined(PS_GEO_AVX2_COPY)
    if constexpr (std::is_same_v<Read, Plane<const float>> &&
                  std::is_same_v<T, float>) {
      if (core == IntelCoreType::Efficiency && y + 3 < h &&
          src.column == sizeof(T) && dst.column == sizeof(T) &&
          complementary(ay, oy + y + 2) &&
          ay.pairs[oy + y + 2].first == ay.pairs[oy + y].second) {
        // The middle source row contributes horizontal phases to all four
        // outputs.
        poll(12 * w);
        poll(12 * w);
        const auto sy = ay.pairs[oy + y].first;
        for (std::uint64_t x = 0; x < w;) {
          if (x + 7 < w && complementary(ax, ox + x)) {
            auto pairs = std::min<std::uint64_t>((w - x) / 2, 128);
            if (!complementary(ax, ox + x + 2 * (pairs - 1)))
              --pairs;
            const auto sx = ax.pairs[ox + x].first;
            const auto* in = src.data + (sy - src.origin_y) * src.row +
                             (sx - src.origin_x) * src.column;
            auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                        x * sizeof(T);
            const auto done = quarter_strip<T, __m128, true>(
                in, in + src.row, out, out + dst.row, pairs, in + 2 * src.row,
                dst.row);
            if (done) {
              x += 2 * done;
              poll(0);
              continue;
            }
          }
          for (unsigned row = 0; row < 4; ++row)
            pixel(y + row, x);
          if ((++x & 255) == 0)
            poll(0);
        }
        y += 4;
        continue;
      }
    }
#endif
    poll(12 * w);
    const auto sy = ay.pairs[oy + y].first;
    for (std::uint64_t x = 0; x < w;) {
      if (x && (x & 1023) <= 1)
        poll(0);
      if (x + 1 == w || !complementary(ax, ox + x)) {
        pixel(y, x);
        pixel(y + 1, x);
        ++x;
        continue;
      }
      if (dst.column == sizeof(T) && w - x >= 8) {
        const auto sx = ax.pairs[ox + x].first;
        auto pairs = std::min<std::uint64_t>((w - x) / 2, 128);
        if (!complementary(ax, ox + x + 2 * (pairs - 1)))
          --pairs;
        if constexpr (std::is_same_v<Read, ImageReader<T>>) {
          if (src.regular)
            pairs = std::min(
                pairs, src.extent - 1 -
                           (static_cast<std::uint64_t>(sx) & (src.extent - 1)));
          else
            pairs = 0;
        }
        if (pairs >= 4) {
          const auto upper = source_row(src, sy),
                     lower = source_row(src, sy + 1);
          unsigned processed = 0;
          with_row_range(upper, sx, sx + pairs, [&](const auto& top) {
            with_row_range(lower, sx, sx + pairs, [&](const auto& bottom) {
              if constexpr (std::is_same_v<std::decay_t<decltype(top)>,
                                           PlaneRow<T>> &&
                            std::is_same_v<std::decay_t<decltype(bottom)>,
                                           PlaneRow<T>>) {
                if (top.column == sizeof(T) && bottom.column == sizeof(T)) {
                  using Vector = std::conditional_t<
                      sizeof(T) == 4, float __attribute__((vector_size(16))),
                      double __attribute__((vector_size(16)))>;
                  auto* upper_out = dst.data + y * dst.row + x * sizeof(T);
                  const auto* upper_in =
                      top.data + (sx - top.origin) * top.column;
                  const auto* lower_in =
                      bottom.data + (sx - bottom.origin) * bottom.column;
#if defined(__x86_64__) && defined(__clang__)
                  if (wide_strip && pairs >= 8) {
                    using Wide = std::conditional_t<
                        sizeof(T) == 4, float __attribute__((vector_size(32))),
                        double __attribute__((vector_size(32)))>;
                    processed =
                        quarter_strip<T, Wide>(upper_in, lower_in, upper_out,
                                               upper_out + dst.row, pairs);
                  }
#endif
                  if (!processed)
                    processed =
                        quarter_strip<T, Vector>(upper_in, lower_in, upper_out,
                                                 upper_out + dst.row, pairs);
                }
              }
            });
          });
          if (processed) {
            x += 2 * processed;
            poll(0);
            continue;
          }
        }
      }
      const auto values = source_quad(src, sy, ax.pairs[ox + x].first, 15);
      // Four native rounding stages at |sample|<=2 have absolute error
      // bounded by 2*gamma_4 < 1e-6. Larger amplitudes keep double evaluation.
      if constexpr (sizeof(T) == 4) {
#if defined(__aarch64__)
        const auto input = vld1q_f32(values.data());
        const bool bounded = vmaxvq_f32(vabsq_f32(input)) <= 2;
#else
        const auto input = _mm_loadu_ps(values.data());
        const auto sign = _mm_castsi128_ps(_mm_set1_epi32(INT32_MIN));
        const bool bounded =
            _mm_movemask_ps(
                _mm_cmple_ps(_mm_andnot_ps(sign, input), _mm_set1_ps(2))) == 15;
#endif
        if (bounded) {
#if defined(__aarch64__)
          const auto horizontal = vaddq_f32(
              vmulq_n_f32(input, .75f), vmulq_n_f32(vrev64q_f32(input), .25f));
          const auto result = vaddq_f32(
              vmulq_n_f32(horizontal, .75f),
              vmulq_n_f32(vextq_f32(horizontal, horizontal, 2), .25f));
#else
          const auto p = _mm_set1_ps(.75f), q = _mm_set1_ps(.25f);
          const auto horizontal = _mm_add_ps(
              _mm_mul_ps(input, p),
              _mm_mul_ps(_mm_shuffle_ps(input, input, _MM_SHUFFLE(2, 3, 0, 1)),
                         q));
          const auto result =
              _mm_add_ps(_mm_mul_ps(horizontal, p),
                         _mm_mul_ps(_mm_shuffle_ps(horizontal, horizontal,
                                                   _MM_SHUFFLE(1, 0, 3, 2)),
                                    q));
#endif
          auto* first_out = dst.data + y * dst.row + x * dst.column;
          auto* second_out = first_out + dst.row;
          if (dst.column == sizeof(T)) {
#if defined(__aarch64__)
            vst1_f32(reinterpret_cast<float*>(first_out), vget_low_f32(result));
            vst1_f32(reinterpret_cast<float*>(second_out),
                     vget_high_f32(result));
#else
            _mm_storel_epi64(reinterpret_cast<__m128i*>(first_out),
                             _mm_castps_si128(result));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(second_out),
                             _mm_castps_si128(_mm_movehl_ps(result, result)));
#endif
          } else {
            float output[4];
#if defined(__aarch64__)
            vst1q_f32(output, result);
#else
            _mm_storeu_ps(output, result);
#endif
            dst.put(y, x, output[0]);
            dst.put(y, x + 1, output[1]);
            dst.put(y + 1, x, output[2]);
            dst.put(y + 1, x + 1, output[3]);
          }
          x += 2;
          continue;
        }
      }
#if defined(__aarch64__)
      const double top_values[2] = {static_cast<double>(values[0]),
                                    static_cast<double>(values[1])};
      const double bottom_values[2] = {static_cast<double>(values[2]),
                                       static_cast<double>(values[3])};
      const auto top = vld1q_f64(top_values), bottom = vld1q_f64(bottom_values);
      const auto a = vaddq_f64(vmulq_n_f64(top, .75),
                               vmulq_n_f64(vextq_f64(top, top, 1), .25));
      const auto b = vaddq_f64(vmulq_n_f64(bottom, .75),
                               vmulq_n_f64(vextq_f64(bottom, bottom, 1), .25));
      const auto first = vaddq_f64(vmulq_n_f64(a, .75), vmulq_n_f64(b, .25));
      const auto second = vaddq_f64(vmulq_n_f64(a, .25), vmulq_n_f64(b, .75));
      const auto store = [&](std::uint64_t row, float64x2_t result) {
        auto* out = dst.data + row * dst.row + x * dst.column;
        if (dst.column == sizeof(T)) {
          if constexpr (sizeof(T) == 8)
            vst1q_f64(reinterpret_cast<double*>(out), result);
          else
            vst1_f32(reinterpret_cast<float*>(out), vcvt_f32_f64(result));
        } else {
          dst.put(row, x, static_cast<T>(vgetq_lane_f64(result, 0)));
          dst.put(row, x + 1, static_cast<T>(vgetq_lane_f64(result, 1)));
        }
      };
#else
#if defined(__x86_64__) && defined(__clang__)
      __m256d input;
      if constexpr (sizeof(T) == 8)
        input = _mm256_loadu_pd(values.data());
      else
        input = _mm256_cvtps_pd(_mm_loadu_ps(values.data()));
      const auto p = _mm256_set1_pd(.75), q = _mm256_set1_pd(.25);
      const auto horizontal =
          _mm256_add_pd(_mm256_mul_pd(input, p),
                        _mm256_mul_pd(_mm256_permute_pd(input, 5), q));
      const auto result = _mm256_add_pd(
          _mm256_mul_pd(horizontal, p),
          _mm256_mul_pd(_mm256_permute2f128_pd(horizontal, horizontal, 1), q));
      const auto first = _mm256_castpd256_pd128(result);
      const auto second = _mm256_extractf128_pd(result, 1);
#else
      const auto top = _mm_set_pd(values[1], values[0]),
                 bottom = _mm_set_pd(values[3], values[2]);
      const auto p = _mm_set1_pd(.75), q = _mm_set1_pd(.25);
      const auto a = _mm_add_pd(_mm_mul_pd(top, p),
                                _mm_mul_pd(_mm_shuffle_pd(top, top, 1), q));
      const auto b =
          _mm_add_pd(_mm_mul_pd(bottom, p),
                     _mm_mul_pd(_mm_shuffle_pd(bottom, bottom, 1), q));
      const auto first = _mm_add_pd(_mm_mul_pd(a, p), _mm_mul_pd(b, q));
      const auto second = _mm_add_pd(_mm_mul_pd(a, q), _mm_mul_pd(b, p));
#endif
      const auto store = [&](std::uint64_t row, __m128d result) {
        auto* out = dst.data + row * dst.row + x * dst.column;
        if (dst.column == sizeof(T)) {
          if constexpr (sizeof(T) == 8)
            _mm_storeu_pd(reinterpret_cast<double*>(out), result);
          else
            _mm_storel_epi64(reinterpret_cast<__m128i*>(out),
                             _mm_castps_si128(_mm_cvtpd_ps(result)));
        } else {
          double values[2];
          _mm_storeu_pd(values, result);
          dst.put(row, x, static_cast<T>(values[0]));
          dst.put(row, x + 1, static_cast<T>(values[1]));
        }
      };
#endif
      store(y, first);
      store(y + 1, second);
      x += 2;
    }
    y += 2;
  }
}
#endif
#if defined(__aarch64__) || defined(__SSE2__)
// One SIMD lane per output preserves the original tap reduction order.
template <unsigned Step, class T>
void regular_filter_packet(const unsigned char* input, const double* weights,
                           const AxisPlan::Packet& packet, double* out) {
#if defined(__aarch64__)
  using Pair = float64x2_t;
#else
  using Pair = __m128d;
#endif
  Pair sums[2][2]{};
  for (unsigned phase = 0; phase < 2; ++phase) {
    const auto* first = input + phase * packet.odd_offset * sizeof(T);
    for (unsigned j = 0; j < packet.phase_count[phase]; ++j) {
      for (unsigned k = 0; k < 2; ++k) {
        const auto* address = first + (j + 2 * k * Step) * sizeof(T);
        T left, right;
        std::memcpy(&left, address, sizeof(T));
        std::memcpy(&right, address + Step * sizeof(T), sizeof(T));
        const double values[2] = {static_cast<double>(left),
                                  static_cast<double>(right)};
#if defined(__aarch64__)
        sums[phase][k] =
            vaddq_f64(sums[phase][k],
                      vmulq_f64(vld1q_f64(values), vld1q_f64(weights + 2 * k)));
#else
        sums[phase][k] = _mm_add_pd(
            sums[phase][k],
            _mm_mul_pd(_mm_loadu_pd(values), _mm_loadu_pd(weights + 2 * k)));
#endif
      }
      weights += 4;
    }
  }
  for (unsigned k = 0; k < 2; ++k) {
#if defined(__aarch64__)
    vst1q_f64(out + 4 * k, vzip1q_f64(sums[0][k], sums[1][k]));
    vst1q_f64(out + 4 * k + 2, vzip2q_f64(sums[0][k], sums[1][k]));
#else
    _mm_storeu_pd(out + 4 * k, _mm_unpacklo_pd(sums[0][k], sums[1][k]));
    _mm_storeu_pd(out + 4 * k + 2, _mm_unpackhi_pd(sums[0][k], sums[1][k]));
#endif
  }
}

template <class T>
#if defined(__x86_64__) && defined(__clang__)
__attribute__((target("avx2")))
#endif
bool convolve_packet(const AxisPlan::Packet& packet, const unsigned char* input,
                     const double* weights, double* out) {
  if constexpr (std::is_floating_point_v<T>) {
    if (packet.source_step != 3 ||
        (packet.odd_offset != 1 && packet.odd_offset != 2))
      return false;
    const auto even = packet.phase_count[0], odd = packet.phase_count[1];
    // The two area intervals can intersect different numbers of pixels.
    // Their weights remain independent when loading a shared source window.
    if (even != odd) {
      if (even == 2 && odd == 3)
        convolve_stride_three<2, T, 3>(input, weights, out, packet.odd_offset);
      else if (even == 3 && odd == 2)
        convolve_stride_three<3, T, 2>(input, weights, out, packet.odd_offset);
      else
        return false;
      return true;
    }
    switch (even) {
      case 2:
        convolve_stride_three<2, T>(input, weights, out, packet.odd_offset);
        return true;
      case 4:
        convolve_stride_three<4, T>(input, weights, out, packet.odd_offset);
        return true;
      case 6:
        convolve_stride_three<6, T>(input, weights, out, packet.odd_offset);
        return true;
      case 9:
        convolve_stride_three<9, T>(input, weights, out, packet.odd_offset);
        return true;
      default:
        break;
    }
  }
  return false;
}
template <class T>
bool regular_filter(PlaneRow<T> scan, const AxisPlan& axis,
                    const AxisPlan::Packet& packet, double* out) {
  if (!packet.source_step || scan.column != sizeof(T))
    return false;
  const auto* input =
      scan.data +
      (static_cast<std::int64_t>(packet.minimum) - scan.origin) * scan.column;
  const auto* weights = axis.packet_weights.data() + packet.weights;
#if defined(__aarch64__)
  if (convolve_packet<T>(packet, input, weights, out))
    return true;
#endif
  switch (packet.source_step) {
    case 1:
      regular_filter_packet<1, T>(input, weights, packet, out);
      break;
    case 2:
      regular_filter_packet<2, T>(input, weights, packet, out);
      break;
    case 3:
      regular_filter_packet<3, T>(input, weights, packet, out);
      break;
    default:
      regular_filter_packet<4, T>(input, weights, packet, out);
  }
  return true;
}
template <class T>
bool regular_filter(const TiledRow<T>& scan, const AxisPlan& axis,
                    const AxisPlan::Packet& packet, double* out) {
  if (!packet.source_step || !scan.source.regular ||
      (packet.minimum >> scan.source.shift) !=
          (packet.maximum >> scan.source.shift))
    return false;
  scan.locate(packet.minimum);
  return regular_filter(PlaneRow<T>{scan.data, scan.column, scan.origin}, axis,
                        packet, out);
}

#if defined(__x86_64__) && defined(__clang__)
template <class T>
__attribute__((target("avx2"))) inline __m256d phase_samples(
    const unsigned char* data, unsigned step) {
  if constexpr (sizeof(T) == 4) {
    const auto* p = reinterpret_cast<const float*>(data);
    __m128 values;
    if (step == 1) {
      values = _mm_loadu_ps(p);
    } else if (step == 2) {
      values = _mm_shuffle_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + 3),
                              _MM_SHUFFLE(3, 1, 2, 0));
    } else if (step == 3) {
      values = _mm_shuffle_ps(_mm_loadu_ps(p), _mm_loadu_ps(p + 6),
                              _MM_SHUFFLE(3, 0, 3, 0));
    } else {
      const auto indices = _mm_setr_epi32(0, step, 2 * step, 3 * step);
      values = _mm_i32gather_ps(p, indices, sizeof(T));
    }
    return _mm256_cvtps_pd(values);
  } else {
    const auto* p = reinterpret_cast<const double*>(data);
    if (step == 1)
      return _mm256_loadu_pd(p);
    const auto indices = _mm_setr_epi32(0, step, 2 * step, 3 * step);
    return _mm256_i32gather_pd(p, indices, sizeof(T));
  }
}

template <class T>
__attribute__((target("avx2"))) std::uint64_t horizontal_filter_avx2(
    PlaneRow<T> scan, const AxisPlan& axis, std::uint64_t ox,
    std::uint64_t width, double* out) {
  if (scan.column != sizeof(T))
    return 0;
  std::uint64_t x = 0;
  for (; x + 8 <= width; x += 8) {
    const auto& packet = axis.packets[(ox + x) / 8];
    if (!packet.source_step) {
      for (unsigned lane = 0; lane < 8; ++lane) {
        const auto span = axis.spans[ox + x + lane];
        const auto* taps = axis.begin(ox + x + lane);
        if (span.count == 1 && taps[0].weight == 1) {
          out[x + lane] = scan.get(taps[0].index);
        } else {
          double sum = 0;
          const auto term = [&](unsigned j) {
            return taps[j].weight *
                   static_cast<double>(scan.get(taps[j].index));
          };
          if (span.count == 4) {
            for (unsigned j = 0; j < 4; ++j)
              sum += term(j);
          } else {
            for (unsigned j = 0; j < span.count; ++j)
              sum += term(j);
          }
          out[x + lane] = sum;
        }
      }
      continue;
    }
    const auto* data =
        scan.data +
        (static_cast<std::int64_t>(packet.minimum) - scan.origin) * scan.column;
    const auto* weights = axis.packet_weights.data() + packet.weights;
    if constexpr (std::is_floating_point_v<T>) {
      if (packet.cubic_run) {
        const auto n =
            std::min<std::uint64_t>((width - x) / 8, packet.cubic_run);
        if (packet.odd_offset == 1)
          cubic_span<T, 1>(data, weights, out + x, n);
        else
          cubic_span<T, 2>(data, weights, out + x, n);
        x += (n - 1) * 8;
        continue;
      }
    }
    if (convolve_packet<T>(packet, data, weights, out + x))
      continue;
    __m256d sums[2];
    for (unsigned phase = 0; phase < 2; ++phase) {
      const auto* base = data + phase * packet.odd_offset * sizeof(T);
      const auto first = phase_samples<T>(base, packet.source_step);
      auto sum = _mm256_add_pd(_mm256_setzero_pd(),
                               _mm256_mul_pd(first, _mm256_loadu_pd(weights)));
      for (unsigned j = 1; j < packet.phase_count[phase]; ++j) {
        const auto samples =
            phase_samples<T>(base + j * sizeof(T), packet.source_step);
        sum = _mm256_add_pd(
            sum, _mm256_mul_pd(samples, _mm256_loadu_pd(weights + 4 * j)));
      }
      sums[phase] = sum;
      weights += packet.phase_count[phase] * 4;
    }
    const auto even = _mm256_unpacklo_pd(sums[0], sums[1]);
    const auto odd = _mm256_unpackhi_pd(sums[0], sums[1]);
    _mm256_storeu_pd(out + x, _mm256_permute2f128_pd(even, odd, 0x20));
    _mm256_storeu_pd(out + x + 4, _mm256_permute2f128_pd(even, odd, 0x31));
  }
  return x;
}
#endif

// A short support never reaches the long reduction's cancellation boundary.
// Keep its accumulators independent of the tiled fallback and poll service.
template <bool Contiguous, class T>
__attribute__((always_inline)) void short_filter_packet(PlaneRow<T> samples,
                                                        const AxisPlan& axis,
                                                        std::uint64_t first,
                                                        std::size_t count,
                                                        double* out) {
  const auto* t0 = axis.begin(first);
  const auto* t1 = axis.begin(first + 1);
  const auto* t2 = axis.begin(first + 2);
  const auto* t3 = axis.begin(first + 3);
  const auto* t4 = axis.begin(first + 4);
  const auto* t5 = axis.begin(first + 5);
  const auto* t6 = axis.begin(first + 6);
  const auto* t7 = axis.begin(first + 7);
  const auto sample = [&](std::int64_t index) {
    T value;
    const auto stride =
        Contiguous ? static_cast<std::ptrdiff_t>(sizeof(T)) : samples.column;
    std::memcpy(&value, samples.data + (index - samples.origin) * stride,
                sizeof(T));
    return static_cast<double>(value);
  };
#if defined(__aarch64__)
  auto s0 = vdupq_n_f64(0), s1 = vdupq_n_f64(0), s2 = vdupq_n_f64(0),
       s3 = vdupq_n_f64(0);
#else
  auto s0 = _mm_setzero_pd(), s1 = _mm_setzero_pd(), s2 = _mm_setzero_pd(),
       s3 = _mm_setzero_pd();
#endif
  for (std::size_t j = 0; j < count; ++j) {
    const double values[8] = {sample(t0[j].index), sample(t1[j].index),
                              sample(t2[j].index), sample(t3[j].index),
                              sample(t4[j].index), sample(t5[j].index),
                              sample(t6[j].index), sample(t7[j].index)};
    const double weights[8] = {t0[j].weight, t1[j].weight, t2[j].weight,
                               t3[j].weight, t4[j].weight, t5[j].weight,
                               t6[j].weight, t7[j].weight};
#if defined(__aarch64__)
    s0 = vaddq_f64(s0, vmulq_f64(vld1q_f64(values), vld1q_f64(weights)));
    s1 =
        vaddq_f64(s1, vmulq_f64(vld1q_f64(values + 2), vld1q_f64(weights + 2)));
    s2 =
        vaddq_f64(s2, vmulq_f64(vld1q_f64(values + 4), vld1q_f64(weights + 4)));
    s3 =
        vaddq_f64(s3, vmulq_f64(vld1q_f64(values + 6), vld1q_f64(weights + 6)));
#else
    s0 =
        _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(values), _mm_loadu_pd(weights)));
    s1 = _mm_add_pd(
        s1, _mm_mul_pd(_mm_loadu_pd(values + 2), _mm_loadu_pd(weights + 2)));
    s2 = _mm_add_pd(
        s2, _mm_mul_pd(_mm_loadu_pd(values + 4), _mm_loadu_pd(weights + 4)));
    s3 = _mm_add_pd(
        s3, _mm_mul_pd(_mm_loadu_pd(values + 6), _mm_loadu_pd(weights + 6)));
#endif
  }
#if defined(__aarch64__)
  vst1q_f64(out, s0);
  vst1q_f64(out + 2, s1);
  vst1q_f64(out + 4, s2);
  vst1q_f64(out + 6, s3);
#else
  _mm_storeu_pd(out, s0);
  _mm_storeu_pd(out + 2, s1);
  _mm_storeu_pd(out + 4, s2);
  _mm_storeu_pd(out + 6, s3);
#endif
}
template <class T>
__attribute__((always_inline)) bool short_filter_packet(
    PlaneRow<T> source, const AxisPlan& axis, std::uint64_t first,
    const AxisPlan::Packet& packet, double* out) {
  if (source.column == sizeof(T))
    short_filter_packet<true>(source, axis, first, packet.count, out);
  else
    short_filter_packet<false>(source, axis, first, packet.count, out);
  return true;
}
template <class T>
__attribute__((always_inline)) bool short_filter_packet(
    const TiledRow<T>& source, const AxisPlan& axis, std::uint64_t first,
    const AxisPlan::Packet& packet, double* out) {
  if (!source.source.regular || (packet.minimum >> source.source.shift) !=
                                    (packet.maximum >> source.source.shift))
    return false;
  source.locate(packet.minimum);
  return short_filter_packet(
      PlaneRow<T>{source.data, source.column, source.origin}, axis, first,
      packet, out);
}
#endif
#if defined(__aarch64__) || defined(__SSE2__)
#if defined(__x86_64__) && defined(__clang__)
template <unsigned Count, class Poll>
__attribute__((target("avx2"))) void combine_float_rows(
    const double* const* rows, const double* weights, unsigned char* output,
    std::uint64_t width, Poll poll) {
  __m256d factors[Count];
  for (unsigned j = 0; j < Count; ++j)
    factors[j] = _mm256_set1_pd(weights[j]);
  std::uint64_t x = 0;
  for (; width - x >= 4; x += 4) {
    if (x && !(x & 1023))
      poll(0);
    auto sum = _mm256_mul_pd(factors[0], _mm256_loadu_pd(rows[0] + x));
    for (unsigned j = 1; j < Count; ++j)
      sum = _mm256_add_pd(
          sum, _mm256_mul_pd(factors[j], _mm256_loadu_pd(rows[j] + x)));
    _mm_storeu_ps(reinterpret_cast<float*>(output + x * sizeof(float)),
                  _mm256_cvtpd_ps(sum));
  }
  for (; x < width; ++x) {
    if (x && !(x & 1023))
      poll(0);
    double sum = weights[0] * rows[0][x];
    for (unsigned j = 1; j < Count; ++j)
      sum += weights[j] * rows[j][x];
    const float value = static_cast<float>(sum);
    std::memcpy(output + x * sizeof(float), &value, sizeof(value));
  }
}
#endif
#if defined(__aarch64__) || (defined(__x86_64__) && defined(__clang__))
template <class Poll>
#if defined(__x86_64__)
__attribute__((target("avx2")))
#endif
void combine_shared_float_rows(const double* first, const double* second,
                               AxisPlan::Pair top, AxisPlan::Pair bottom,
                               unsigned char* output, std::ptrdiff_t pitch,
                               std::uint64_t width, Poll poll) {
  using D = double __attribute__((vector_size(32)));
  using F = float __attribute__((vector_size(16)));
  std::uint64_t x = 0;
  // Both taps have nonzero weights. Each output needs two products and
  // one addition. Unit-weight copies are handled by the caller.
#if defined(__aarch64__) && defined(__clang__)
#pragma clang loop unroll_count(2)
#endif
  for (; width - x >= 4; x += 4) {
    if (x && !(x & 511))
      poll(0);
    D a, b;
    std::memcpy(&a, first + x, sizeof(a));
    std::memcpy(&b, second + x, sizeof(b));
    const F hi = __builtin_convertvector(top.a * a + top.b * b, F);
    const F lo = __builtin_convertvector(bottom.a * a + bottom.b * b, F);
    std::memcpy(output + x * sizeof(float), &hi, sizeof(hi));
    std::memcpy(output + pitch + x * sizeof(float), &lo, sizeof(lo));
  }
  for (; x < width; ++x) {
    if (x && !(x & 511))
      poll(0);
    const auto hi = static_cast<float>(top.a * first[x] + top.b * second[x]);
    const auto lo =
        static_cast<float>(bottom.a * first[x] + bottom.b * second[x]);
    std::memcpy(output + x * sizeof(float), &hi, sizeof(hi));
    std::memcpy(output + pitch + x * sizeof(float), &lo, sizeof(lo));
  }
}
#endif
template <unsigned Count, class T, class Poll>
void combine_rows(const double* const* rows, const double* weights,
                  unsigned char* output, std::uint64_t width, Poll poll) {
#if defined(__x86_64__) && defined(__clang__)
  if constexpr ((Count == 2 || Count == 4) && std::is_same_v<T, float>) {
    if (width >= 8 && __builtin_cpu_supports("avx2")) {
      combine_float_rows<Count>(rows, weights, output, width, poll);
      return;
    }
  }
#endif
  std::uint64_t x = 0;
  for (; x + 8 <= width; x += 8) {
    if (x && (x & 1023) == 0)
      poll(0);
#if defined(__aarch64__)
    float64x2_t sum[4];
    for (unsigned k = 0; k < 4; ++k)
      sum[k] = vmulq_n_f64(vld1q_f64(rows[0] + x + 2 * k), weights[0]);
    for (unsigned j = 1; j < Count; ++j)
      for (unsigned k = 0; k < 4; ++k)
        sum[k] = vaddq_f64(
            sum[k], vmulq_n_f64(vld1q_f64(rows[j] + x + 2 * k), weights[j]));
    if constexpr (sizeof(T) == 4) {
      auto* out = reinterpret_cast<float*>(output + x * sizeof(T));
      vst1q_f32(out, vcombine_f32(vcvt_f32_f64(sum[0]), vcvt_f32_f64(sum[1])));
      vst1q_f32(out + 4,
                vcombine_f32(vcvt_f32_f64(sum[2]), vcvt_f32_f64(sum[3])));
    }
#else
    __m128d sum[4];
    for (unsigned k = 0; k < 4; ++k)
      sum[k] = _mm_mul_pd(_mm_loadu_pd(rows[0] + x + 2 * k),
                          _mm_set1_pd(weights[0]));
    for (unsigned j = 1; j < Count; ++j)
      for (unsigned k = 0; k < 4; ++k)
        sum[k] =
            _mm_add_pd(sum[k], _mm_mul_pd(_mm_loadu_pd(rows[j] + x + 2 * k),
                                          _mm_set1_pd(weights[j])));
    if constexpr (sizeof(T) == 4) {
      auto* out = reinterpret_cast<float*>(output + x * sizeof(T));
      _mm_storeu_ps(out,
                    _mm_movelh_ps(_mm_cvtpd_ps(sum[0]), _mm_cvtpd_ps(sum[1])));
      _mm_storeu_ps(out + 4,
                    _mm_movelh_ps(_mm_cvtpd_ps(sum[2]), _mm_cvtpd_ps(sum[3])));
    }
#endif
    if constexpr (sizeof(T) == 8)
      std::memcpy(output + x * sizeof(T), sum, sizeof(sum));
  }
  for (; x < width; ++x) {
    if (x && (x & 1023) == 0)
      poll(0);
    double sum = weights[0] * rows[0][x];
    for (unsigned j = 1; j < Count; ++j)
      sum += weights[j] * rows[j][x];
    const auto value = static_cast<T>(sum);
    std::memcpy(output + x * sizeof(T), &value, sizeof(T));
  }
}

#endif
#if defined(__aarch64__) || defined(__SSE2__)
// In an expanding area filter, alternate outputs can copy one source column
// and interpolate two adjacent ones. The same pattern on y yields one raw
// corner, two axial interpolations and one bilinear value per output quad.
template <class T>
PlaneRow<T> packed_row(PlaneRow<T> row, const AxisPlan::Packet&) {
  return row.column == sizeof(T) ? row : PlaneRow<T>{};
}
template <class T>
PlaneRow<T> packed_row(const TiledRow<T>& row, const AxisPlan::Packet& p) {
  if (!row.source.regular ||
      p.minimum >> row.source.shift != p.maximum >> row.source.shift)
    return {};
  row.locate(p.minimum);
  return packed_row(PlaneRow<T>{row.data, row.column, row.origin}, p);
}

template <class T, class Row, class Poll>
std::uint64_t interpolate_row(const Row& scan, const AxisPlan& axis,
                              std::uint64_t ox, std::uint64_t width,
                              double* out, Poll poll) {
  const auto full = width - width % 8;
  auto past = full;
  while (past) {
    const auto& p = axis.packets[(ox + past) / 8 - 1];
    auto groups = std::min<std::uint64_t>({p.linear_run, past / 8, 128});
    if constexpr (std::is_same_v<Row, TiledRow<T>>) {
      if (groups && scan.source.regular &&
          (p.minimum >> scan.source.shift) ==
              (p.maximum >> scan.source.shift)) {
        const auto within = p.minimum & (scan.source.extent - 1);
        groups = std::min(groups, 1 + within / (4 * p.source_step));
      } else {
        groups = 0;
      }
    }
    if (groups) {
      const auto begin = past - 8 * groups;
      const auto& first = axis.packets[(ox + begin) / 8];
      AxisPlan::Packet bounds{0, first.minimum, p.maximum};
      const auto row = packed_row(scan, bounds);
      if (row.data) {
        const auto* src =
            row.data + (static_cast<std::int64_t>(first.minimum) - row.origin) *
                           row.column;
        const auto* weights = axis.packet_weights.data() + first.weights;
        if (p.source_step == 1) {
          if (p.odd_offset)
            interpolate_run<T, 1, 1>(src, weights, groups, out + begin);
          else
            interpolate_run<T, 1, 0>(src, weights, groups, out + begin);
        } else {
          if (p.odd_offset == 1)
            interpolate_run<T, 3, 1>(src, weights, groups, out + begin);
          else
            interpolate_run<T, 3, 2>(src, weights, groups, out + begin);
        }
        past = begin;
        if (past)
          poll(0);
        continue;
      }
    }
    past -= 8;
    for (unsigned k = 0; k < 8; ++k) {
      const auto& pair = axis.pairs[ox + past + k];
      const double left = scan.get(pair.first);
      out[past + k] =
          pair.b == 0 ? left
                      : pair.a * left +
                            pair.b * static_cast<double>(scan.get(pair.second));
    }
    if ((past & 1023) == 0)
      poll(0);
  }
  return full;
}

template <class T, class Read, class Poll>
bool mixed_area_resize(Read src, Plane<T> dst, const AxisPlan& ax,
                       const AxisPlan& ay, std::uint64_t ox, std::uint64_t oy,
                       std::uint64_t h, std::uint64_t w, Poll poll) {
  if (!ax.pairs_or_unit || !ay.pairs_or_unit || ax.has_constant ||
      ay.has_constant || ax.all_pairs || ay.all_pairs ||
      ax.packet_weights.empty() || dst.column != sizeof(T) || w < 16 || h < 4)
    return false;
  if (ox != 0 || oy != 0 || w != ax.spans.size() || h != ay.spans.size() ||
      !ax.area_runs_complete || ax.area_packets * 16 < w ||
      ay.mixed_y_pairs * 4 < h)
    return false;
#if defined(__x86_64__) && defined(__clang__)
  if (!__builtin_cpu_supports("avx2"))
    return false;
#endif
  const auto& runs = ax.area_runs;
  const auto run_count = ax.area_run_count;
  const auto horizontal_work = ax.taps.size();
  // Charge the same horizontal source-row range and vertical tap counts as
  // the general separable path, before writing the corresponding output.
  auto next = ay.full_window.first;
  for (std::uint64_t y = 0; y < h;) {
    const bool paired =
        y + 1 < h && AxisPlan::mixed_pair(ay.pairs[y], ay.pairs[y + 1]);
    const unsigned rows = paired ? 2 : 1;
    for (unsigned j = 0; j < rows; ++j) {
      const auto& span = ay.spans[oy + y + j];
      while (next <= span.maximum) {
        poll(horizontal_work);
        ++next;
      }
      poll(w * span.count);
    }
    const unsigned unit = paired && ay.pairs[y].b != 0 ? 1 : 0;
    const auto& py = ay.pairs[y + (paired ? 1 - unit : 0)];
    const bool lower = paired && ay.pairs[y + unit].first == py.second;
    const auto unit_source = source_row(src, lower ? py.second : py.first);
    const auto other_source =
        source_row(src, paired ? (lower ? py.first : py.second) : py.first);
    unsigned ri = 0;
    for (std::uint64_t x = 0; x < w;) {
      if ((x & 255) == 0 && x)
        poll(0);
      if (paired && ri < run_count && x >= runs[ri].x && x % 8 == 0) {
        const auto& run = runs[ri];
        const auto done = (x - run.x) / 8;
        auto groups = std::min<std::uint64_t>(run.groups - done, 32);
        const auto sx = run.source + static_cast<std::int64_t>(done * 4);
        if constexpr (std::is_same_v<Read, ImageReader<T>>) {
          if (src.regular)
            groups = std::min(
                groups, (src.extent - 1 -
                         (static_cast<std::uint64_t>(sx) & (src.extent - 1))) /
                            4);
          else
            groups = 0;
        }
        if (groups) {
          AxisPlan::Packet bounds{0, static_cast<std::uint64_t>(sx),
                                  static_cast<std::uint64_t>(sx) + groups * 4};
          const auto u = packed_row(unit_source, bounds),
                     o = packed_row(other_source, bounds);
          if (u.data && o.data) {
            auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                        x * sizeof(T);
            const auto apply = [&](auto fn) {
              fn(u.data + (sx - u.origin) * u.column,
                 o.data + (sx - o.origin) * o.column,
                 out + static_cast<std::ptrdiff_t>(unit) * dst.row,
                 out + static_cast<std::ptrdiff_t>(1 - unit) * dst.row,
                 ax.packet_weights.data() + run.weights + 12 * done, groups,
                 lower ? py.b : py.a, lower ? py.a : py.b);
            };
            if (run.unit_first) {
              if (run.unit_right)
                apply(mixed_area_run<T, true, true>);
              else
                apply(mixed_area_run<T, true, false>);
            } else {
              if (run.unit_right)
                apply(mixed_area_run<T, false, true>);
              else
                apply(mixed_area_run<T, false, false>);
            }
            x += groups * 8;
            if (done + groups == run.groups)
              ++ri;
            poll(0);
            continue;
          }
        }
        if (done + 1 == run.groups)
          ++ri;
      }
      const auto& px = ax.pairs[ox + x];
      const auto horizontal = [&](const auto& scan, T left) {
        return px.b == 0 ? static_cast<double>(left)
                         : px.a * static_cast<double>(left) +
                               px.b * static_cast<double>(scan.get(px.second));
      };
      if (paired) {
        const auto unit_raw = unit_source.get(px.first);
        const auto u = horizontal(unit_source, unit_raw);
        const auto o = horizontal(other_source, other_source.get(px.first));
        dst.put(y + unit, x, px.b == 0 ? unit_raw : static_cast<T>(u));
        dst.put(y + 1 - unit, x,
                static_cast<T>((lower ? py.b : py.a) * u +
                               (lower ? py.a : py.b) * o));
      } else {
        const auto raw = unit_source.get(px.first);
        if (px.b == 0 && py.b == 0) {
          dst.put(y, x, raw);
        } else {
          const auto u = horizontal(unit_source, raw);
          if (py.b == 0) {
            dst.put(y, x, static_cast<T>(u));
          } else {
            const auto scan = source_row(src, py.second);
            dst.put(
                y, x,
                static_cast<T>(py.a * u +
                               py.b * horizontal(scan, scan.get(px.first))));
          }
        }
      }
      ++x;
    }
    y += rows;
  }
  return true;
}
#endif
#if defined(__aarch64__) || defined(__SSE2__)
template <class T>
T half_pixel(T a, T b, T c, T d) {
  const double top =
      (0.0 + .5 * static_cast<double>(a)) + .5 * static_cast<double>(b);
  const double bottom =
      (0.0 + .5 * static_cast<double>(c)) + .5 * static_cast<double>(d);
  return static_cast<T>((0.0 + .5 * top) + .5 * bottom);
}

template <class T>
void half_row(const unsigned char* first, const unsigned char* second,
              unsigned char* out, std::uint64_t w,
              [[maybe_unused]] bool use_performance_core_path) {
  std::uint64_t x = 0;
#if defined(__aarch64__)
  if constexpr (sizeof(T) == 8)
    x = bounded_double_box_row(first, second, out, w);
#elif defined(__x86_64__) && defined(__clang__)
  if constexpr (sizeof(T) == 8) {
    if (use_performance_core_path)
      x = half_double_row_avx2(first, second, out, w);
  }
#endif
  // The magnitude gate prevents overflow before exact quarter scaling.
  // Two native addition levels with |v|<=4 stay within 1e-6 absolute
  // error. Larger amplitudes retain the wider path, including
  // cancellation.
  if constexpr (sizeof(T) == 4) {
#if defined(__aarch64__)
    x = bounded_box_row(first, second, out, w);
#elif defined(__x86_64__) && defined(__clang__)
    if (__builtin_cpu_supports("avx2")) {
      if (use_performance_core_path &&
          !(reinterpret_cast<std::uintptr_t>(out) & 15))
        x = bounded_box_row<true>(first, second, out, w);
      else
        x = bounded_box_row<false>(first, second, out, w);
    }
#endif
    for (; x + 4 <= w; x += 4) {
#if defined(__aarch64__)
      const auto t0 =
          vld1q_f32(reinterpret_cast<const float*>(first + 2 * x * sizeof(T)));
      const auto t1 = vld1q_f32(
          reinterpret_cast<const float*>(first + (2 * x + 4) * sizeof(T)));
      const auto b0 =
          vld1q_f32(reinterpret_cast<const float*>(second + 2 * x * sizeof(T)));
      const auto b1 = vld1q_f32(
          reinterpret_cast<const float*>(second + (2 * x + 4) * sizeof(T)));
      const auto magnitude = vmaxq_f32(vmaxq_f32(vabsq_f32(t0), vabsq_f32(t1)),
                                       vmaxq_f32(vabsq_f32(b0), vabsq_f32(b1)));
      if (!(vmaxvq_f32(magnitude) <= 4))
        break;
      const auto sum =
          vmulq_n_f32(vaddq_f32(vpaddq_f32(t0, t1), vpaddq_f32(b0, b1)), .25f);
      vst1q_f32(reinterpret_cast<float*>(out + x * sizeof(T)), sum);
#else
      const auto t0 = _mm_loadu_ps(
          reinterpret_cast<const float*>(first + 2 * x * sizeof(T)));
      const auto t1 = _mm_loadu_ps(
          reinterpret_cast<const float*>(first + (2 * x + 4) * sizeof(T)));
      const auto b0 = _mm_loadu_ps(
          reinterpret_cast<const float*>(second + 2 * x * sizeof(T)));
      const auto b1 = _mm_loadu_ps(
          reinterpret_cast<const float*>(second + (2 * x + 4) * sizeof(T)));
      const auto sign = _mm_castsi128_ps(_mm_set1_epi32(INT32_MIN));
      const auto bounded = [&](__m128 samples) {
        return _mm_cmple_ps(_mm_andnot_ps(sign, samples), _mm_set1_ps(4));
      };
      // Each lane must pass separately. MAXPS may discard a large
      // finite sample when another sample in the same lane is NaN.
      if (_mm_movemask_ps(_mm_and_ps(_mm_and_ps(bounded(t0), bounded(t1)),
                                     _mm_and_ps(bounded(b0), bounded(b1)))) !=
          15)
        break;
      const auto a = _mm_shuffle_ps(t0, t1, _MM_SHUFFLE(2, 0, 2, 0));
      const auto b = _mm_shuffle_ps(t0, t1, _MM_SHUFFLE(3, 1, 3, 1));
      const auto c = _mm_shuffle_ps(b0, b1, _MM_SHUFFLE(2, 0, 2, 0));
      const auto d = _mm_shuffle_ps(b0, b1, _MM_SHUFFLE(3, 1, 3, 1));
      const auto sum = _mm_mul_ps(
          _mm_add_ps(_mm_add_ps(a, b), _mm_add_ps(c, d)), _mm_set1_ps(.25f));
      _mm_storeu_ps(reinterpret_cast<float*>(out + x * sizeof(T)), sum);
#endif
    }
  }
  for (; x + 2 <= w; x += 2) {
#if defined(__aarch64__)
    const auto horizontal = [&](const unsigned char* row) {
      float64x2_t even, odd;
      if constexpr (sizeof(T) == 8) {
        const auto a = vld1q_f64(reinterpret_cast<const double*>(
                       row + 2 * x * sizeof(T))),
                   b = vld1q_f64(reinterpret_cast<const double*>(
                       row + (2 * x + 2) * sizeof(T)));
        even = vuzp1q_f64(a, b);
        odd = vuzp2q_f64(a, b);
      } else {
        const auto a =
            vld1q_f32(reinterpret_cast<const float*>(row + 2 * x * sizeof(T)));
        const auto b = vuzp_f32(vget_low_f32(a), vget_high_f32(a));
        even = vcvt_f64_f32(b.val[0]);
        odd = vcvt_f64_f32(b.val[1]);
      }
      if constexpr (sizeof(T) == 4)
        return vaddq_f64(even, odd);
      else
        return vaddq_f64(vaddq_f64(vdupq_n_f64(0), vmulq_n_f64(even, .5)),
                         vmulq_n_f64(odd, .5));
    };
    const auto sum = [&] {
      if constexpr (sizeof(T) == 4)
        return vmulq_n_f64(
            vaddq_f64(vaddq_f64(vdupq_n_f64(0), horizontal(first)),
                      horizontal(second)),
            .25);
      else
        return vaddq_f64(
            vaddq_f64(vdupq_n_f64(0), vmulq_n_f64(horizontal(first), .5)),
            vmulq_n_f64(horizontal(second), .5));
    }();
    if constexpr (sizeof(T) == 8)
      vst1q_f64(reinterpret_cast<double*>(out + x * sizeof(T)), sum);
    else
      vst1_f32(reinterpret_cast<float*>(out + x * sizeof(T)),
               vcvt_f32_f64(sum));
#else
    const auto horizontal = [&](const unsigned char* row) {
      __m128d even, odd;
      if constexpr (sizeof(T) == 8) {
        const auto a = _mm_loadu_pd(reinterpret_cast<const double*>(
                       row + 2 * x * sizeof(T))),
                   b = _mm_loadu_pd(reinterpret_cast<const double*>(
                       row + (2 * x + 2) * sizeof(T)));
        even = _mm_unpacklo_pd(a, b);
        odd = _mm_unpackhi_pd(a, b);
      } else {
        const auto a = _mm_loadu_ps(
            reinterpret_cast<const float*>(row + 2 * x * sizeof(T)));
        even = _mm_cvtps_pd(_mm_shuffle_ps(a, a, _MM_SHUFFLE(2, 0, 2, 0)));
        odd = _mm_cvtps_pd(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3, 1, 3, 1)));
      }
      if constexpr (sizeof(T) == 4)
        return _mm_add_pd(even, odd);
      else
        return _mm_add_pd(_mm_mul_pd(even, _mm_set1_pd(.5)),
                          _mm_mul_pd(odd, _mm_set1_pd(.5)));
    };
    const auto sum = [&] {
      if constexpr (sizeof(T) == 4)
        return _mm_mul_pd(
            _mm_add_pd(_mm_add_pd(_mm_setzero_pd(), horizontal(first)),
                       horizontal(second)),
            _mm_set1_pd(.25));
      else
        return _mm_add_pd(
            _mm_setzero_pd(),
            _mm_add_pd(_mm_mul_pd(horizontal(first), _mm_set1_pd(.5)),
                       _mm_mul_pd(horizontal(second), _mm_set1_pd(.5))));
    }();
    if constexpr (sizeof(T) == 8)
      _mm_storeu_pd(reinterpret_cast<double*>(out + x * sizeof(T)), sum);
    else
      _mm_storel_epi64(reinterpret_cast<__m128i*>(out + x * sizeof(T)),
                       _mm_castps_si128(_mm_cvtpd_ps(sum)));
#endif
  }
  for (; x < w; ++x) {
    T t[2], b[2];
    std::memcpy(t, first + 2 * x * sizeof(T), sizeof(t));
    std::memcpy(b, second + 2 * x * sizeof(T), sizeof(b));
    const T sample = half_pixel(t[0], t[1], b[0], b[1]);
    std::memcpy(out + x * sizeof(T), &sample, sizeof(T));
  }
}

template <class T, class Read, class Poll>
bool half_resize(const Read& src, Plane<T> dst, std::int64_t sx,
                 std::int64_t sy, std::uint64_t h, std::uint64_t w, Poll poll) {
  if constexpr (std::is_same_v<Read, Plane<const T>>) {
    if (src.column != sizeof(T))
      return false;
  } else if (!src.regular) {
    return false;
  }
  bool use_performance_core_path = false;
#if defined(__x86_64__) && defined(__clang__)
  constexpr std::uint64_t min_pixels =
      sizeof(T) == 4 ? (1024 * 1024 / sizeof(T)) : 8192;
  if (w >= 16 && h > (min_pixels - 1) / w && __builtin_cpu_supports("avx2"))
    use_performance_core_path =
        current_intel_core_type() == IntelCoreType::Performance;
#endif
  for (std::uint64_t y = 0; y < h; ++y) {
    poll(6 * w);
    const auto source_y = sy + 2 * static_cast<std::int64_t>(y);
    const auto top = source_row(src, source_y),
               bottom = source_row(src, source_y + 1);
    auto* dest = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
    for (std::uint64_t x = 0; x < w;) {
      if (x)
        poll(0);
      const auto first = sx + 2 * static_cast<std::int64_t>(x);
      auto count = std::min<std::uint64_t>(1024, w - x);
      if constexpr (std::is_same_v<Read, ImageReader<T>>) {
        const auto available =
            src.extent - (static_cast<std::uint64_t>(first) & (src.extent - 1));
        count = std::min(count, available / 2);
      }
      if (count) {
        const AxisPlan::Packet bounds{
            0, static_cast<std::uint64_t>(first),
            static_cast<std::uint64_t>(first) + 2 * count - 1};
        const auto t = packed_row(top, bounds), b = packed_row(bottom, bounds);
        if (t.data && b.data) {
          half_row<T>(t.data + (first - t.origin) * t.column,
                      b.data + (first - b.origin) * b.column,
                      dest + x * sizeof(T), count, use_performance_core_path);
          x += count;
          continue;
        }
      }
      // A pair straddling a tile, or an interleaved input row.
      count = std::max<std::uint64_t>(1, count);
      for (std::uint64_t i = 0; i < count; ++i) {
        const auto ix = first + 2 * static_cast<std::int64_t>(i);
        const T sample = half_pixel(top.get(ix), top.get(ix + 1),
                                    bottom.get(ix), bottom.get(ix + 1));
        std::memcpy(dest + (x + i) * sizeof(T), &sample, sizeof(T));
      }
      x += count;
    }
  }
  return true;
}
#endif
#if defined(__aarch64__) || defined(__SSE2__)
template <class T, class Read, class Poll>
bool paired_resize(const Read& src, Plane<T> dst, const AxisPlan& ax,
                   const AxisPlan& ay, std::uint64_t ox, std::uint64_t oy,
                   std::uint64_t h, std::uint64_t w, Poll poll) {
  if (ox || oy || ax.spans.size() != w || ay.spans.size() != h ||
      !ax.pairs_or_unit || !ay.pairs_or_unit || ax.has_constant ||
      ay.has_constant || dst.column != sizeof(T) ||
      ax.decimating_packets * 16 < w || ay.linear_row_pairs * 4 < h || w < 8 ||
      h < 2)
    return false;
#if defined(__x86_64__) && defined(__clang__)
  if (!__builtin_cpu_supports("avx2"))
    return false;
#endif
  if constexpr (std::is_same_v<Read, ImageReader<T>>) {
    if (!src.regular)
      return false;
  } else if (src.column != sizeof(T)) {
    return false;
  }
  // Collect long regular horizontal sections once. Edge packets and tile
  // boundaries keep the actual per-output tap list.
  struct Run {
    std::uint64_t x, groups;
  };
  std::array<Run, 16> runs;
  unsigned nr = 0;
  for (auto past = w - w % 8; past;) {
    const auto& packet = ax.packets[past / 8 - 1];
    const auto n = packet.linear_run;
    if (!n || packet.source_step != 3) {
      past -= 8 * std::max<unsigned>(1, n);
      continue;
    }
    const auto x = past - 8 * n;
    if (nr == runs.size())
      return false;
    runs[nr++] = {x, n};
    past = x;
  }
  std::reverse(runs.begin(), runs.begin() + nr);
  auto next = ay.full_window.first;
  for (std::uint64_t y = 0; y < h; y += 8) {
    const auto height =
        static_cast<unsigned>(std::min<std::uint64_t>(8, h - y));
    // Each of eight rows references at most two source rows. Horizontal
    // reconstructions for these rows remain Double until the final store.
    VerticalMix mix[8];
    std::int64_t sy[16];
    unsigned row_count = 0;
    const auto slot = [&](std::int64_t v) {
      for (unsigned r = row_count; r; --r)
        if (sy[r - 1] == v)
          return r - 1;
      sy[row_count] = v;
      return row_count++;
    };
    for (unsigned k = 0; k < height; ++k) {
      const auto& py = ay.pairs[y + k];
      const auto& span = ay.spans[y + k];
      while (next <= span.maximum) {
        poll(ax.taps.size());
        ++next;
      }
      poll(w * span.count);
      const auto t = slot(py.first);
      const auto b = py.b != 0 ? slot(py.second) : t;
      mix[k] = {t, b, py.a, py.b};
    }
    VerticalPattern pattern = VerticalPattern::General;
    if (height == 8) {
      const auto step = mix[2].first, odd = mix[1].first;
      if (step == 3 && (odd == 1 || odd == 2)) {
        bool ok = true;
        for (unsigned k = 0; k < 8; ++k) {
          const auto start = (k / 2) * step + (k % 2) * odd;
          ok &= mix[k].b != 0 && mix[k].first == start &&
                mix[k].second == start + 1;
        }
        if (ok)
          pattern = odd == 1 ? VerticalPattern::SharedMiddle
                             : VerticalPattern::SharedNext;
      }
    }
    unsigned ri = 0;
    for (std::uint64_t x = 0; x < w;) {
      if (x && !(x & 63))
        poll(0);
      if (ri < nr && x >= runs[ri].x && !(x & 7)) {
        const auto& run = runs[ri];
        const auto done = (x - run.x) / 8;
        auto groups =
            std::min<std::uint64_t>(run.groups - done, (64 - x % 64) / 8);
        const auto& p = ax.packets[x / 8];
        if constexpr (std::is_same_v<Read, ImageReader<T>>) {
          if ((p.minimum >> src.shift) != (p.maximum >> src.shift))
            groups = 0;
          else
            groups = std::min(
                groups, 1 + (src.extent - 1 - (p.maximum & (src.extent - 1))) /
                                (4 * p.source_step));
        }
        if (groups) {
          const auto last = ax.packets[x / 8 + groups - 1].maximum;
          AxisPlan::Packet bounds{0, p.minimum, last};
          const unsigned char* data[16];
          bool ok = true;
          for (unsigned r = 0; r < row_count; ++r) {
            const auto row = packed_row(source_row(src, sy[r]), bounds);
            if (!row.data) {
              ok = false;
              break;
            }
            data[r] =
                row.data + (static_cast<std::int64_t>(p.minimum) - row.origin) *
                               row.column;
          }
          if (ok) {
            const auto evaluate = p.odd_offset == 1
                                      ? decimating_linear_band<T, 1>
                                      : decimating_linear_band<T, 2>;
            evaluate(data, row_count, mix, height, pattern,
                     ax.packet_weights.data() + p.weights, groups,
                     dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                         x * sizeof(T),
                     dst.row, ax.exact_right_products);
            x += 8 * groups;
            if (done + groups == run.groups)
              ++ri;
            continue;
          }
        }
        if (done + 1 == run.groups)
          ++ri;
      }
      double v[16];
      T raw[16];
      const auto& px = ax.pairs[x];
      for (unsigned r = 0; r < row_count; ++r) {
        raw[r] = src.get(sy[r], px.first);
        v[r] = px.b == 0
                   ? static_cast<double>(raw[r])
                   : px.a * static_cast<double>(raw[r]) +
                         px.b * static_cast<double>(src.get(sy[r], px.second));
      }
      for (unsigned k = 0; k < height; ++k) {
        const auto m = mix[k];
        dst.put(y + k, x,
                m.b == 0 && px.b == 0
                    ? raw[m.first]
                    : static_cast<T>(m.b == 0 ? v[m.first]
                                              : m.a * v[m.first] +
                                                    m.b * v[m.second]));
      }
      ++x;
    }
  }
  return true;
}
#endif
template <class T, class Read, class Poll>
void reconstruct_resize_row(const Read& src, const AxisPlan& ax,
                            std::uint64_t sy, std::uint64_t ox, std::uint64_t w,
                            T border, double* row, Poll poll) {
  const auto scan = source_row(src, sy);
  std::uint64_t first_x = 0;
#if defined(__aarch64__) || defined(__SSE2__)
  if (ax.quarter_pairs && !ax.has_constant) {
    // Align a complementary (.75,.25)/(.25,.75) pair. A tile may start
    // at either phase or at the clamped unit endpoint.
    if (w &&
        (ax.pairs[ox].a != .75 || ax.pairs[ox].first == ax.pairs[ox].second)) {
      const auto& first = ax.pairs[ox];
      row[0] = first.b == 0
                   ? static_cast<double>(scan.get(first.first))
                   : first.a * static_cast<double>(scan.get(first.first)) +
                         first.b * static_cast<double>(scan.get(first.second));
      first_x = 1;
    }
    for (; first_x + 2 <= w; first_x += 2) {
      const auto& pair = ax.pairs[first_x + ox];
      if (pair.b == 0 || pair.first == pair.second ||
          ax.pairs[first_x + ox + 1].b == 0 ||
          ax.pairs[first_x + ox + 1].first == ax.pairs[first_x + ox + 1].second)
        break;
      with_row_range(scan, pair.first, pair.second, [&](const auto& samples) {
        const double left = samples.get(pair.first),
                     right = samples.get(pair.second);
#if defined(__aarch64__)
        const double values[2] = {left, right};
        const auto input = vld1q_f64(values);
        const auto reversed = vextq_f64(input, input, 1);
        const auto sum =
            vaddq_f64(vmulq_n_f64(input, .75), vmulq_n_f64(reversed, .25));
        vst1q_f64(row + first_x, sum);
#else
          const auto input = _mm_set_pd(right, left);
          const auto reversed = _mm_shuffle_pd(input, input, 1);
          const auto sum = _mm_add_pd(_mm_mul_pd(input, _mm_set1_pd(.75)),
                                       _mm_mul_pd(reversed, _mm_set1_pd(.25)));
          _mm_storeu_pd(row + first_x, sum);
#endif
      });
      if (first_x && (first_x & 1023) <= 1)
        poll(0);
    }
  }
  if constexpr (std::is_floating_point_v<T>) {
    if (first_x == 0 && ox % 8 == 0 && ax.pairs_or_unit && !ax.has_constant &&
        ax.linear_packets * 16 >= ax.spans.size()
#if defined(__x86_64__) && defined(__clang__)
        && __builtin_cpu_supports("avx2")
#endif
    )
      first_x = interpolate_row<T>(scan, ax, ox, w, row, poll);
  }
#if defined(__x86_64__) && defined(__clang__)
  if (ax.longest_span <= 12 && ax.all_taps_nonzero && !ax.has_constant &&
      !ax.packet_weights.empty() && first_x == 0 && ox % 8 == 0 &&
      __builtin_cpu_supports("avx2")) {
    while (first_x + 8 <= w) {
      if (first_x)
        poll(0);
      auto count = std::min<std::uint64_t>(1024, w - first_x);
      count -= count % 8;
      if constexpr (std::is_same_v<Read, Plane<const T>>) {
        if (horizontal_filter_avx2(scan, ax, ox + first_x, count,
                                   row + first_x) == 0)
          break;
        first_x += count;
      } else {
        // Only dispatch ranges wholly resident in the same source tile.
        if (!src.regular)
          break;
        const auto first = ax.packets[(ox + first_x) / 8].minimum;
        const auto tile = first >> src.shift;
        std::uint64_t n = 0;
        while (n < count) {
          const auto& group = ax.packets[(ox + first_x + n) / 8];
          if (group.minimum >> src.shift != tile ||
              group.maximum >> src.shift != tile)
            break;
          n += 8;
        }
        if (!n)
          break;
        scan.locate(first);
        if (horizontal_filter_avx2(
                PlaneRow<T>{scan.data, scan.column, scan.origin}, ax,
                ox + first_x, n, row + first_x) == 0)
          break;
        first_x += n;
      }
    }
  }
#endif
  // Independent output groups hide the ordered reduction latency. Equal
  // support counts need no padded lanes or zero-weight selection.
  if ((!ax.pairs_or_unit || !ax.packet_weights.empty()) &&
      ax.all_taps_nonzero && !ax.has_constant && (ox + first_x) % 8 == 0) {
    for (; first_x + 8 <= w; first_x += 8) {
      if (first_x && (first_x & 1023) == 0)
        poll(0);
      const auto packet = ax.packets[(first_x + ox) / 8];
#if defined(__aarch64__)
      if constexpr (std::is_floating_point_v<T> &&
                    std::is_same_v<Read, Plane<const T>>) {
        if (scan.column == sizeof(T) && packet.cubic_run) {
          const auto n =
              std::min<std::uint64_t>({(w - first_x) / 8, packet.cubic_run,
                                       (1024 - (first_x % 1024) + 7) / 8});
          const auto* data =
              scan.data +
              (static_cast<std::int64_t>(packet.minimum) - scan.origin) *
                  scan.column;
          const auto* weights = ax.packet_weights.data() + packet.weights;
          if (packet.odd_offset == 1)
            cubic_span<T, 1>(data, weights, row + first_x, n);
          else
            cubic_span<T, 2>(data, weights, row + first_x, n);
          first_x += (n - 1) * 8;
          continue;
        }
      }
#endif
      if (regular_filter(scan, ax, packet, row + first_x))
        continue;
      const auto count = packet.count;
      const bool uniform = count > 1;
      if (!uniform) {
        for (unsigned lane = 0; lane < 8; ++lane) {
          const auto span = ax.spans[first_x + ox + lane];
          const auto* taps = ax.begin(first_x + ox + lane);
          double sum = 0;
          if (span.count == 1 && taps[0].weight == 1) {
            sum = scan.get(taps[0].index);
          } else {
            for (std::size_t j = 0; j < span.count; ++j) {
              if (j && (j & 1023) == 0)
                poll(0);
              sum +=
                  taps[j].weight * static_cast<double>(scan.get(taps[j].index));
            }
          }
          row[first_x + lane] = sum;
        }
        continue;
      }
      if (count <= 1024 &&
          short_filter_packet(scan, ax, first_x + ox, packet, row + first_x))
        continue;
      with_row_range(
          scan, packet.minimum, packet.maximum, [&](const auto& samples) {
            const auto* t0 = ax.begin(first_x + ox);
            const auto* t1 = ax.begin(first_x + ox + 1);
            const auto* t2 = ax.begin(first_x + ox + 2);
            const auto* t3 = ax.begin(first_x + ox + 3);
            const auto* t4 = ax.begin(first_x + ox + 4);
            const auto* t5 = ax.begin(first_x + ox + 5);
            const auto* t6 = ax.begin(first_x + ox + 6);
            const auto* t7 = ax.begin(first_x + ox + 7);
#if defined(__aarch64__)
            auto s0 = vdupq_n_f64(0), s1 = vdupq_n_f64(0), s2 = vdupq_n_f64(0),
                 s3 = vdupq_n_f64(0);
#else
          auto s0 = _mm_setzero_pd(), s1 = _mm_setzero_pd(),
               s2 = _mm_setzero_pd(), s3 = _mm_setzero_pd();
#endif
            for (std::size_t j = 0; j < count; ++j) {
              if (j && (j & 1023) == 0)
                poll(0);
              const double values[8] = {
                  static_cast<double>(samples.get(t0[j].index)),
                  static_cast<double>(samples.get(t1[j].index)),
                  static_cast<double>(samples.get(t2[j].index)),
                  static_cast<double>(samples.get(t3[j].index)),
                  static_cast<double>(samples.get(t4[j].index)),
                  static_cast<double>(samples.get(t5[j].index)),
                  static_cast<double>(samples.get(t6[j].index)),
                  static_cast<double>(samples.get(t7[j].index))};
              const double weights[8] = {
                  t0[j].weight, t1[j].weight, t2[j].weight, t3[j].weight,
                  t4[j].weight, t5[j].weight, t6[j].weight, t7[j].weight};
#if defined(__aarch64__)
              s0 = vaddq_f64(
                  s0, vmulq_f64(vld1q_f64(values + 0), vld1q_f64(weights + 0)));
              s1 = vaddq_f64(
                  s1, vmulq_f64(vld1q_f64(values + 2), vld1q_f64(weights + 2)));
              s2 = vaddq_f64(
                  s2, vmulq_f64(vld1q_f64(values + 4), vld1q_f64(weights + 4)));
              s3 = vaddq_f64(
                  s3, vmulq_f64(vld1q_f64(values + 6), vld1q_f64(weights + 6)));
#else
            s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(values + 0), _mm_loadu_pd(weights + 0)));
            s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(values + 2), _mm_loadu_pd(weights + 2)));
            s2 = _mm_add_pd(s2, _mm_mul_pd(_mm_loadu_pd(values + 4), _mm_loadu_pd(weights + 4)));
            s3 = _mm_add_pd(s3, _mm_mul_pd(_mm_loadu_pd(values + 6), _mm_loadu_pd(weights + 6)));
#endif
            }
#if defined(__aarch64__)
            vst1q_f64(row + first_x + 0, s0);
            vst1q_f64(row + first_x + 2, s1);
            vst1q_f64(row + first_x + 4, s2);
            vst1q_f64(row + first_x + 6, s3);
#else
          _mm_storeu_pd(row + first_x + 0, s0);
          _mm_storeu_pd(row + first_x + 2, s1);
          _mm_storeu_pd(row + first_x + 4, s2);
          _mm_storeu_pd(row + first_x + 6, s3);
#endif
          });
    }
  }
  if (ax.pairs_or_unit) {
    for (; first_x + 2 <= w; first_x += 2) {
      const auto& a = ax.pairs[first_x + ox];
      const auto& b = ax.pairs[first_x + ox + 1];
      const double first[2] = {
          a.first < 0 ? static_cast<double>(border)
                      : static_cast<double>(scan.get(a.first)),
          b.first < 0 ? static_cast<double>(border)
                      : static_cast<double>(scan.get(b.first))};
      const double second[2] = {
          a.b == 0       ? 0
          : a.second < 0 ? static_cast<double>(border)
                         : static_cast<double>(scan.get(a.second)),
          b.b == 0       ? 0
          : b.second < 0 ? static_cast<double>(border)
                         : static_cast<double>(scan.get(b.second))};
      const double wa[2] = {a.a, b.a}, wb[2] = {a.b, b.b};
#if defined(__aarch64__)
      const auto sum = vaddq_f64(
          vaddq_f64(vdupq_n_f64(0), vmulq_f64(vld1q_f64(first), vld1q_f64(wa))),
          vmulq_f64(vld1q_f64(second), vld1q_f64(wb)));
      vst1q_f64(row + first_x, sum);
#else
      const auto sum = _mm_add_pd(
          _mm_add_pd(_mm_setzero_pd(),
                     _mm_mul_pd(_mm_loadu_pd(first), _mm_loadu_pd(wa))),
          _mm_mul_pd(_mm_loadu_pd(second), _mm_loadu_pd(wb)));
      _mm_storeu_pd(row + first_x, sum);
#endif
      if (first_x && (first_x & 1023) == 0)
        poll(0);
    }
  }
  if (!ax.all_pairs) {
    for (; first_x + 2 <= w; first_x += 2) {
      const auto sa = ax.spans[first_x + ox], sb = ax.spans[first_x + ox + 1];
      if (sa.count == 1 || sb.count == 1)
        break;
      const auto* ta = ax.begin(first_x + ox);
      const auto* tb = ax.begin(first_x + ox + 1);
#if defined(__aarch64__)
      auto sum = vdupq_n_f64(0);
#else
      auto sum = _mm_setzero_pd();
#endif
      for (std::size_t j = 0; j < std::max(sa.count, sb.count); ++j) {
        const double wa = j < sa.count ? ta[j].weight : 0,
                     wb = j < sb.count ? tb[j].weight : 0;
        const double values[2] = {
            wa == 0          ? 0
            : ta[j].constant ? static_cast<double>(border)
                             : static_cast<double>(scan.get(ta[j].index)),
            wb == 0          ? 0
            : tb[j].constant ? static_cast<double>(border)
                             : static_cast<double>(scan.get(tb[j].index))};
        const double weights[2] = {wa, wb};
#if defined(__aarch64__)
        const auto weights_v = vld1q_f64(weights);
        const auto next =
            vaddq_f64(sum, vmulq_f64(vld1q_f64(values), weights_v));
        sum = vbslq_f64(vceqq_f64(weights_v, vdupq_n_f64(0)), sum, next);
#else
        const auto weights_v = _mm_loadu_pd(weights);
        const auto next =
            _mm_add_pd(sum, _mm_mul_pd(_mm_loadu_pd(values), weights_v));
        const auto zero = _mm_cmpeq_pd(weights_v, _mm_setzero_pd());
        sum = _mm_or_pd(_mm_and_pd(zero, sum), _mm_andnot_pd(zero, next));
#endif
        if (j && (j & 1023) == 0)
          poll(0);
      }
#if defined(__aarch64__)
      vst1q_f64(row + first_x, sum);
#else
      _mm_storeu_pd(row + first_x, sum);
#endif
      if (first_x && (first_x & 1023) == 0)
        poll(0);
    }
  }
#endif
  for (std::uint64_t x = first_x; x < w; ++x) {
    const auto span = ax.spans[x + ox];
    const auto* taps = ax.begin(x + ox);
    if (x && (x & 1023) == 0)
      poll(0);
    double sum = 0;
    if (span.count == 1 && taps[0].weight == 1) {
      sum = taps[0].constant ? border : scan.get(taps[0].index);
    } else {
      for (std::size_t j = 0; j < span.count; ++j) {
        if (j && (j & 1023) == 0)
          poll(0);
        if (taps[j].weight == 0)
          continue;
        sum += taps[j].weight *
               static_cast<double>(taps[j].constant ? border
                                                    : scan.get(taps[j].index));
      }
    }
    row[x] = sum;
  }
}
// Reuse horizontally reconstructed rows across the vertical stage. Double
// scratch avoids introducing a Float32 intermediate rounding boundary.
template <class T, class Read, class Poll>
void separable_resize(Read src, Plane<T> dst, const AxisPlan& ax,
                      const AxisPlan& ay, std::uint64_t ox, std::uint64_t oy,
                      std::uint64_t h, std::uint64_t w, T border,
                      double* scratch, Poll poll) {
  if (ax.all_unit && ay.all_unit) {
    indexed_copy(src, dst, ax, ay, ox, oy, h, w, border, poll);
    return;
  }
#if defined(__aarch64__) || defined(__SSE2__)
  if constexpr (std::is_floating_point_v<T>) {
    if (h >= 2 && w >= 2 && ax.quarter_pairs && ay.quarter_pairs &&
        !ax.has_constant && !ay.has_constant) {
#if defined(__x86_64__) && defined(__clang__)
      if (__builtin_cpu_supports("avx2")) {
        quarter_resize(src, dst, ax, ay, ox, oy, h, w, poll);
        return;
      }
#else
      quarter_resize(src, dst, ax, ay, ox, oy, h, w, poll);
      return;
#endif
    }
  }
  if constexpr (std::is_floating_point_v<T>) {
    if (ax.half_pairs && ay.half_pairs && dst.column == sizeof(T) &&
        half_resize(src, dst, ax.pairs[ox].first, ay.pairs[oy].first, h, w,
                    poll))
      return;
  }
#endif
#if defined(__aarch64__) || defined(__SSE2__)
  if constexpr (std::is_floating_point_v<T>) {
    if (mixed_area_resize(src, dst, ax, ay, ox, oy, h, w, poll))
      return;
  }
#endif
#if defined(__aarch64__) || defined(__SSE2__)
  if constexpr (std::is_floating_point_v<T>)
    if (paired_resize(src, dst, ax, ay, ox, oy, h, w, poll))
      return;
#endif
  const auto window = ay.row_window(oy, h);
  std::uint64_t horizontal_work = 0;
  if (ox == 0 && w == ax.spans.size()) {
    horizontal_work = ax.taps.size();
  } else {
    for (std::uint64_t x = 0; x < w; ++x)
      horizontal_work += ax.spans[x + ox].count;
  }
  auto next_row = window.first;
  for (std::uint64_t y = 0; y < h; ++y) {
    const auto& span = ay.spans[y + oy];
    const auto past =
        window.mask == UINT64_MAX ? window.past : span.maximum + 1;
    for (; next_row < past; ++next_row) {
      poll(horizontal_work);
      reconstruct_resize_row(src, ax, next_row, ox, w, border,
                             scratch + window.slot(next_row) * w, poll);
    }
#if defined(__aarch64__) || (defined(__x86_64__) && defined(__clang__))
    if constexpr (std::is_same_v<T, float>) {
      if (ay.pairs_or_unit && !ay.has_constant && dst.column == sizeof(T) &&
          w >= 8 && y + 1 < h
#if defined(__x86_64__)
          && __builtin_cpu_supports("avx2")
#endif
      ) {
        const auto& top = ay.pairs[oy + y];
        const auto& bottom = ay.pairs[oy + y + 1];
        // Both vertical reductions use exactly the two resident source rows.
        // Preserve each output's own weights and ordered Double accumulation.
        if (top.b != 0 && bottom.b != 0 && top.first == bottom.first &&
            top.second == bottom.second) {
          poll(4 * w);
          combine_shared_float_rows(
              scratch + window.slot(top.first) * w,
              scratch + window.slot(top.second) * w, top, bottom,
              dst.data + static_cast<std::ptrdiff_t>(y) * dst.row, dst.row, w,
              poll);
          ++y;
          continue;
        }
      }
    }
#endif
    const auto* taps = ay.begin(y + oy);
    const bool has_constant = std::any_of(
        taps, taps + span.count, [](const Tap& tap) { return tap.constant; });
    poll(w * span.count + (has_constant ? horizontal_work : 0));
    if (!has_constant && span.count > 1 && dst.column == sizeof(T)) {
      if constexpr (std::is_floating_point_v<T>) {
#if defined(__aarch64__) || defined(__SSE2__)
        if (span.count <= 12) {
          const double* rows[12];
          double weights[12];
          unsigned count = 0;
          for (std::size_t j = 0; j < span.count; ++j) {
            if (taps[j].weight != 0) {
              rows[count] = scratch + window.slot(taps[j].index) * w;
              weights[count++] = taps[j].weight;
            }
          }
          auto* output = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row;
          switch (count) {
            case 2:
              combine_rows<2, T>(rows, weights, output, w, poll);
              continue;
            case 3:
              combine_rows<3, T>(rows, weights, output, w, poll);
              continue;
            case 4:
              combine_rows<4, T>(rows, weights, output, w, poll);
              continue;
            case 6:
              combine_rows<6, T>(rows, weights, output, w, poll);
              continue;
            case 9:
              combine_rows<9, T>(rows, weights, output, w, poll);
              continue;
            default:
              break;
          }
        }
#endif
        std::uint64_t x = 0;
#if defined(__aarch64__)
        for (; x + 8 <= w; x += 8) {
          if (x && (x & 1023) == 0)
            poll(0);
          auto s0 = vdupq_n_f64(0), s1 = vdupq_n_f64(0), s2 = vdupq_n_f64(0),
               s3 = vdupq_n_f64(0);
          for (std::size_t j = 0; j < span.count; ++j) {
            if (j && (j & 1023) == 0)
              poll(0);
            if (taps[j].weight == 0)
              continue;
            const auto* row = scratch + window.slot(taps[j].index) * w + x;
            const auto weight = vdupq_n_f64(taps[j].weight);
            s0 = vaddq_f64(s0, vmulq_f64(vld1q_f64(row), weight));
            s1 = vaddq_f64(s1, vmulq_f64(vld1q_f64(row + 2), weight));
            s2 = vaddq_f64(s2, vmulq_f64(vld1q_f64(row + 4), weight));
            s3 = vaddq_f64(s3, vmulq_f64(vld1q_f64(row + 6), weight));
          }
          auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                      x * sizeof(T);
          if constexpr (sizeof(T) == 8) {
            auto* values = reinterpret_cast<double*>(out);
            vst1q_f64(values, s0);
            vst1q_f64(values + 2, s1);
            vst1q_f64(values + 4, s2);
            vst1q_f64(values + 6, s3);
          } else {
            auto* values = reinterpret_cast<float*>(out);
            vst1q_f32(values, vcombine_f32(vcvt_f32_f64(s0), vcvt_f32_f64(s1)));
            vst1q_f32(values + 4,
                      vcombine_f32(vcvt_f32_f64(s2), vcvt_f32_f64(s3)));
          }
        }
#elif defined(__SSE2__)
        for (; x + 8 <= w; x += 8) {
          if (x && (x & 1023) == 0)
            poll(0);
          auto s0 = _mm_setzero_pd(), s1 = _mm_setzero_pd(),
               s2 = _mm_setzero_pd(), s3 = _mm_setzero_pd();
          for (std::size_t j = 0; j < span.count; ++j) {
            if (j && (j & 1023) == 0)
              poll(0);
            if (taps[j].weight == 0)
              continue;
            const auto* row = scratch + window.slot(taps[j].index) * w + x;
            const auto weight = _mm_set1_pd(taps[j].weight);
            s0 = _mm_add_pd(s0, _mm_mul_pd(_mm_loadu_pd(row), weight));
            s1 = _mm_add_pd(s1, _mm_mul_pd(_mm_loadu_pd(row + 2), weight));
            s2 = _mm_add_pd(s2, _mm_mul_pd(_mm_loadu_pd(row + 4), weight));
            s3 = _mm_add_pd(s3, _mm_mul_pd(_mm_loadu_pd(row + 6), weight));
          }
          auto* out = dst.data + static_cast<std::ptrdiff_t>(y) * dst.row +
                      x * sizeof(T);
          if constexpr (sizeof(T) == 8) {
            auto* values = reinterpret_cast<double*>(out);
            _mm_storeu_pd(values, s0);
            _mm_storeu_pd(values + 2, s1);
            _mm_storeu_pd(values + 4, s2);
            _mm_storeu_pd(values + 6, s3);
          } else {
            auto* values = reinterpret_cast<float*>(out);
            _mm_storeu_ps(values,
                          _mm_movelh_ps(_mm_cvtpd_ps(s0), _mm_cvtpd_ps(s1)));
            _mm_storeu_ps(values + 4,
                          _mm_movelh_ps(_mm_cvtpd_ps(s2), _mm_cvtpd_ps(s3)));
          }
        }
#endif
        for (; x < w; ++x) {
          if (x && (x & 1023) == 0)
            poll(0);
          double sum = 0;
          for (std::size_t j = 0; j < span.count; ++j) {
            if (j && (j & 1023) == 0)
              poll(0);
            if (taps[j].weight != 0)
              sum +=
                  taps[j].weight * scratch[window.slot(taps[j].index) * w + x];
          }
          dst.put(y, x, static_cast<T>(sum));
        }
        continue;
      }
    }
    if (!has_constant && span.count == 1 && taps[0].weight == 1 &&
        ax.pairs_or_unit && !ax.has_constant) {
      const auto samples = source_row(src, taps[0].index);
      const auto* row = scratch + window.slot(taps[0].index) * w;
      for (std::uint64_t x = 0; x < w; ++x) {
        if (x && (x & 1023) == 0)
          poll(0);
        const auto index = ax.indices[x + ox];
        dst.put(y, x, index >= 0 ? samples.get(index) : static_cast<T>(row[x]));
      }
      continue;
    }
    for (std::uint64_t x = 0; x < w; ++x) {
      if (x && (x & 1023) == 0)
        poll(0);
      // Identity is a byte-preserving path, including Float32 signaling NaNs.
      const auto xs = ax.spans[x + ox];
      const auto* xt = ax.begin(x + ox);
      if (span.count == 1 && xs.count == 1 && taps[0].weight == 1 &&
          xt[0].weight == 1) {
        dst.put(y, x,
                taps[0].constant || xt[0].constant
                    ? border
                    : src.get(taps[0].index, xt[0].index));
        continue;
      }
      double outside = 0;
      if (has_constant) {
        for (std::size_t j = 0; j < xs.count; ++j) {
          if (j && (j & 1023) == 0)
            poll(0);
          if (xt[j].weight != 0)
            outside += xt[j].weight * static_cast<double>(border);
        }
      }
      double sum = 0;
      for (std::size_t j = 0; j < span.count; ++j) {
        if (j && (j & 1023) == 0)
          poll(0);
        if (taps[j].weight == 0)
          continue;
        sum += taps[j].weight *
               (taps[j].constant ? outside
                                 : scratch[window.slot(taps[j].index) * w + x]);
      }
      dst.put(y, x, static_cast<T>(sum));
    }
  }
}
}  // namespace ps::plugin_internal::transform
