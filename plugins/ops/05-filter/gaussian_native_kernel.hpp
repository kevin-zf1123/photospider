// Copyright 2026 Photospider contributors
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

#include "05-filter/gaussian_fast_rows.hpp"
#include "05-filter/gaussian_fast_wide.hpp"

namespace ps::plugin_internal::filter::native_gaussian {
#if PS_FRQ_PACKETS
template <int Radius, class T>
PS_FRQ_VECTOR_TARGET Size packet_line(const T* center, Size step, T* out,
                                      Size n, const T* weights, Size radius) {
  using P = frequency::NativePacket<T>;
  const Size r = Radius < 0 ? radius : Radius;
  Size i = 0;
  for (; i + 2 * P::width <= n; i += 2 * P::width) {
    auto a = P::scale(P::load(center + i), weights[0]);
    auto b = P::scale(P::load(center + i + P::width), weights[0]);
    for (Size j = 1; j <= r; ++j) {
      const T* lo = center + i - j * step;
      const T* hi = center + i + j * step;
      a = P::madd(a, P::add(P::load(lo), P::load(hi)), weights[j]);
      b = P::madd(b, P::add(P::load(lo + P::width), P::load(hi + P::width)),
                  weights[j]);
    }
    P::store(out + i, a);
    P::store(out + i + P::width, b);
  }
  for (; i + P::width <= n; i += P::width) {
    auto sum = P::scale(P::load(center + i), weights[0]);
    for (Size j = 1; j <= r; ++j) {
      sum = P::madd(sum,
                    P::add(P::load(center + i - j * step),
                           P::load(center + i + j * step)),
                    weights[j]);
    }
    P::store(out + i, sum);
  }
  return i;
}
#endif

template <int Radius, class T>
void convolve(const T* center, Size step, T* out, Size n, const T* weights,
              Size radius, const Work* work) {
  const Size r = Radius < 0 ? radius : Radius;
  Size i = 0;
#if PS_FRQ_PACKETS
  if (r <= 256 && frequency::transform_packets_available())
    i = packet_line<Radius>(center, step, out, n, weights, r);
#endif
  for (; i < n; ++i) {
    T sum = center[i] * weights[0];
    for (Size j = 1; j <= r; ++j) {
      if (Radius < 0 && (j & 511) == 0)
        cancelled(work);
      sum = std::fma(*(center + i - j * step) + center[i + j * step],
                     weights[j], sum);
    }
    out[i] = sum;
  }
}

template <class T>
using Line = void (*)(const T*, Size, T*, Size, const T*, Size, const Work*);

template <class T>
Line<T> select_line(Size radius) {
  switch (radius) {
    case 1:
      return convolve<1, T>;
    case 2:
      return convolve<2, T>;
    case 3:
      return convolve<3, T>;
    case 4:
      return convolve<4, T>;
    case 8:
      return convolve<8, T>;
    default:
      return convolve<-1, T>;
  }
}

template <class T>
struct DensePlane {
  const T* input;
  T* output;
  Size stride;
  const T* source(Size y, Size x, Size) const { return input + y * stride + x; }
  void gather(Size y, Size x, Size n, T* out) const {
    std::memcpy(out, source(y, x, n), n * sizeof(T));
  }
  T* destination(Size y, Size x) const { return output + y * stride + x; }
  void scatter(Size, Size, Size, const T*) const {}
};

template <class T>
struct ViewPlane {
  const Geometry& g;
  Reader reader;
  const ps_kernel_mutable_view_v8& out;
  Coordinate at;
  // A row that crosses its input tile typically uses three X segments.
  // Their affine origins stay valid until crossing the next Y tile. Keep a
  // small invocation-local directory so repeated rows avoid a grid lookup.
  struct Segment {
    Size x = 0, y = 0, end_x = 0, end_y = 0;
    const unsigned char* origin = nullptr;
    std::ptrdiff_t dx = 0, dy = 0;
    const unsigned char* address(Size sy, Size sx) const {
      return origin + static_cast<std::ptrdiff_t>(sy - y) * dy +
             static_cast<std::ptrdiff_t>(sx - x) * dx;
    }
  };
  std::array<Segment, 4> segments{};
  unsigned replacing = 0;
  const Segment& segment(Size y, Size x) {
    for (const auto& s : segments)
      if (x >= s.x && x < s.end_x && y >= s.y && y < s.end_y)
        return s;
    at[g.ya] = y;
    at[g.xa] = x;
    const auto& v = reader.view(0, 0, at);
    const auto& layout = *v.layout;
    at[g.xa] = layout.origin[g.xa];
    at[g.ya] = layout.origin[g.ya];
    auto& s = segments[replacing];
    replacing = (replacing + 1) % segments.size();
    s.x = at[g.xa];
    s.end_x = s.x + layout.shape[g.xa];
    s.y = at[g.ya];
    s.end_y = s.y + layout.shape[g.ya];
    s.origin = static_cast<const unsigned char*>(v.allocation) +
               generation::offset(layout, v.byte_offset, at);
    s.dx = layout.strides[g.xa];
    s.dy = layout.strides[g.ya];
    return s;
  }
  const T* source(Size y, Size x, Size n) {
    const auto& s = segment(y, x);
    if (s.dx != sizeof(T) || n > s.end_x - x)
      return nullptr;
    const auto* base = s.address(y, x);
    return reinterpret_cast<std::uintptr_t>(base) % alignof(T) == 0
               ? reinterpret_cast<const T*>(base)
               : nullptr;
  }
  void gather(Size y, Size x, Size n, T* target) {
    while (n) {
      const auto& s = segment(y, x);
      const Size run = std::min(n, s.end_x - x);
      const auto* base = s.address(y, x);
      if (s.dx == sizeof(T)) {
        std::memcpy(target, base, run * sizeof(T));
      } else {
        for (Size i = 0; i < run; ++i)
          target[i] = mask::load<T>(base, s.dx, i);
      }
      target += run;
      x += run;
      n -= run;
    }
  }
  unsigned char* address(Size y, Size x) {
    at[g.ya] = y;
    at[g.xa] = x;
    return static_cast<unsigned char*>(out.allocation) +
           generation::offset(*out.layout, out.byte_offset, at);
  }
  T* destination(Size y, Size x) {
    if (out.layout->strides[g.xa] != sizeof(T))
      return nullptr;
    auto* base = address(y, x);
    return reinterpret_cast<std::uintptr_t>(base) % alignof(T) == 0
               ? reinterpret_cast<T*>(base)
               : nullptr;
  }
  void scatter(Size y, Size x, Size n, const T* values) {
    auto* base = address(y, x);
    for (Size i = 0; i < n; ++i)
      mask::save(base, out.layout->strides[g.xa], i, values[i]);
  }
};

// Only the global border is extended. A packed line also joins arbitrary
// incoming tiles at their actual strides, without treating a tile as a border.
template <class T, class Plane>
const T* row(const Geometry& g, Plane& plane, Size y, Size x, Size n,
             Size radius, T* pad, const Work* work) {
  const Size left = x < radius ? radius - x : 0;
  const Size right = std::max(x + n + radius, g.w) - g.w;
  const Size length = n + 2 * radius;
  const Size start = left ? 0 : x - radius;
  if (!left && !right)
    if (const auto* p = plane.source(y, start, length))
      return p + radius;
  const auto extend = [&](Size first, Size last) {
    for (Size i = first; i < last; ++i) {
      if ((i & 511) == 0)
        cancelled(work);
      const auto mapped = g.map(
          static_cast<std::int64_t>(x + i) - static_cast<std::int64_t>(radius),
          g.w);
      if (mapped < 0)
        pad[i] = static_cast<T>(g.cval);
      else
        plane.gather(y, mapped, 1, pad + i);
    }
  };
  extend(0, left);
  plane.gather(y, start, length - left - right, pad + left);
  extend(length - right, length);
  return pad + radius;
}

template <class T, class Plane>
void rectangle(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay, Size x0,
               Size y0, Size w, Size h, Plane plane, T* scratch,
               const Work* work) {
  if (ax.radius == 0 && ay.radius == 0) {
    admit(work, Wide(w) * h);
    for (Size j = 0; j < h; ++j) {
      for (Size i = 0; i < w; i += kColumns) {
        cancelled(work);
        const Size count = std::min(w - i, kColumns);
        T* dst = plane.destination(y0 + j, x0 + i);
        plane.gather(y0 + j, x0 + i, count, dst ? dst : scratch);
        if (!dst)
          plane.scatter(y0 + j, x0 + i, count, scratch);
      }
    }
    if (work)
      check((*work)(0));
    return;
  }
  const auto* wx = ax.materialize(scratch, work);
  scratch += ax.storage();
  const auto* wy = ay.materialize(scratch, work);
  scratch += ay.storage();
  Size rx = ax.radius, ry = ay.radius;
  while (rx && wx[rx] == 0)
    --rx;
  while (ry && wy[ry] == 0)
    --ry;
  if (g.boundary != Boundary::Constant) {
    if (g.w == 1)
      rx = 0;
    if (g.h == 1)
      ry = 0;
  }
  const Size columns = std::min(w, kColumns);
  const Size lanes = (w - 1) / columns + 1;
  const Size rows = std::min(h, kRows);
  const bool singleton = g.h == 1;
  const Size halo = singleton ? 0 : 2 * ry;
  const auto horizontal = select_line<T>(rx);
  const auto vertical = select_line<T>(ry);
  admit(work, (h + Wide(halo)) *
                      (Wide(w) * (1 + 2 * Wide(rx)) + 2 * Wide(rx) * lanes) +
                  Wide(h) * w * (1 + 2 * Wide(ry)));
  T* pad = scratch;
  T* intermediate = pad + columns + 2 * rx;
  T* buffer = intermediate + (rows + halo) * columns;
  for (Size bx = 0; bx < w; bx += columns) {
    const Size n = std::min(columns, w - bx);
    const Size x = x0 + bx;
    Size filled = 0;
    for (Size j = 0; j < h + halo; ++j) {
      cancelled(work);
      const bool emit = j >= halo;
      const Size y = emit ? y0 + j - halo : y0;
      T* dest = emit ? plane.destination(y, x) : nullptr;
      T* target = dest ? dest : buffer;
      const auto logical = static_cast<std::int64_t>(y0 + j) -
                           static_cast<std::int64_t>(halo / 2);
      const auto sy = logical >= 0 && static_cast<Size>(logical) < g.h
                          ? logical
                          : g.map(logical, g.h);
      if (filled == rows + halo) {
        if (halo)
          std::memmove(intermediate, intermediate + rows * n,
                       halo * n * sizeof(T));
        filled = halo;
      }
      T* filtered = halo ? intermediate + filled * n : target;
      if (sy < 0) {
        std::fill_n(filtered, n, static_cast<T>(g.cval));
      } else if (!rx) {
        plane.gather(sy, x, n, filtered);
      } else {
        const auto* in = row<T>(g, plane, sy, x, n, rx, pad, work);
        horizontal(in, 1, filtered, n, wx, rx, work);
      }
      ++filled;
      if (!emit)
        continue;
      if (halo) {
        vertical(filtered - ry * n, n, target, n, wy, ry, work);
      } else if (ry) {
        // The single in-bounds row is the center tap. All other rows use
        // constant extension, so there is no halo to filter or materialize.
        const T c = static_cast<T>(g.cval);
        const T pair = c + c;
        if (pair == T(0)) {
          for (Size i = 0; i < n; ++i)
            target[i] *= wy[0];
        } else {
          for (Size i = 0; i < n; ++i) {
            T sum = target[i] * wy[0];
            for (Size k = 1; k <= ry; ++k) {
              if ((k & 511) == 0)
                cancelled(work);
              sum = std::fma(pair, wy[k], sum);
            }
            target[i] = sum;
          }
        }
      }
      if (!dest)
        plane.scatter(y, x, n, buffer);
    }
  }
  if (work)
    check((*work)(0));
}

#if PS_FRQ_PACKETS
template <class T>
bool view_wide(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
               const Kernel& kernel, const ps_kernel_invocation_v8& inv,
               const ps_kernel_mutable_view_v8& out, Coordinate at, T* scratch,
               const Work& work) {
  const auto& layout = *out.layout;
  const Size w = layout.shape[g.xa], h = layout.shape[g.ya];
  const Size rx = ax.radius, ry = ay.radius;
  if (rx <= 8 || ry <= 8 || rx > 64 || ry > 64 || w < 128 || h < 8 ||
      !frequency::transform_packets_available())
    return false;
  const Size x0 = layout.origin[g.xa], y0 = layout.origin[g.ya];
  const Size count = 2 * ry + 1, cols = std::min(w, kColumns);
  // The generic scratch contract covers the ring, a padded input row and
  // one strided output row. Skew rows only within that existing allowance.
  const Size skew = ((cols * sizeof(T) + 63) / 64 + 1) * (64 / sizeof(T));
  const Size pitch =
      std::min(skew, cols + (std::min(h, kRows) - 1) * cols / count);
  const Size strips = (w - 1) / cols + 1;
  admit(&work, (h + 2 * Wide(ry)) * (w * (2 * Wide(rx) + 1) + 2 * rx * strips) +
                   Wide(h) * w * (2 * ry + 1));
  const auto horizontal = wide_select<false, T>(rx);
  const auto vertical = wide_select<true, T>(ry);
  ViewPlane<T> plane{g, Reader{kernel, inv}, out, at};
  const T* ring[258];
  for (Size i = 0; i < count; ++i)
    ring[i] = ring[count + i] = scratch + i * pitch;
  T* pad = scratch + count * pitch;
  T* staging = pad + cols + 2 * rx;
  for (Size bx = 0; bx < w; bx += cols) {
    const Size n = std::min(cols, w - bx), x = x0 + bx;
    Size slot = 0;
    for (Size j = 0; j < h + 2 * ry; ++j) {
      cancelled(&work);
      const auto sy = edge_index(
          g, static_cast<std::int64_t>(y0 + j) - static_cast<std::int64_t>(ry),
          g.h);
      auto* dst = scratch + slot * pitch;
      if (sy < 0)
        std::fill_n(dst, n, static_cast<T>(g.cval));
      else
        horizontal(row(g, plane, sy, x, n, rx, pad, &work), nullptr, dst, n,
                   ax.weights.data(), rx);
      if (++slot == count)
        slot = 0;
      if (j < 2 * ry)
        continue;
      const Size y = y0 + j - 2 * ry;
      T* target = plane.destination(y, x);
      const auto** rows = ring + slot;
      vertical(rows[ry], rows, target ? target : staging, n, ay.weights.data(),
               ry);
      if (!target)
        plane.scatter(y, x, n, staging);
    }
  }
  check(work(0));
  return true;
}

// Read only the tile and its actual global halo. Four adjacent output rows
// share the same horizontal packets, as in the full-plane kernel.
template <class T>
bool view_rows(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
               const Kernel& kernel, const ps_kernel_invocation_v8& inv,
               const ps_kernel_mutable_view_v8& out, Coordinate at, T* scratch,
               const Work& work) {
  const auto& layout = *out.layout;
  const Size w = layout.shape[g.xa], h = layout.shape[g.ya];
  const Size rx = ax.radius, ry = ay.radius;
  if (w < 16 || h < 8 || g.w == 1 || g.h == 1 || !rx || !ry || rx > 8 ||
      ry > 8 || !frequency::transform_packets_available())
    return false;
  const Size x0 = layout.origin[g.xa], y0 = layout.origin[g.ya];
  const auto horizontal = dense_horizontal<T>(rx);
  const auto four = dense_vertical<4, T>(ry);
  const auto one = dense_vertical<1, T>(ry);
  const auto* wx = ax.weights.data();
  const auto* wy = ay.weights.data();
  const Size count = 2 * ry + 4;
  // For h >= 8 the existing strip scratch accommodates (2*ry+4) ring
  // rows, one padded input row and four rows for strided destinations.
  const Size strips = (w - 1) / kColumns + 1;
  admit(&work, (h + 2 * Wide(ry)) * (w * (2 * Wide(rx) + 1) + 2 * rx * strips) +
                   Wide(h) * w * (2 * ry + 1));
  ViewPlane<T> plane{g, Reader{kernel, inv}, out, at};
  for (Size bx = 0; bx < w; bx += kColumns) {
    const Size n = std::min(kColumns, w - bx), x = x0 + bx;
    const T* ring[40];
    for (Size k = 0; k < count; ++k)
      ring[k] = ring[count + k] = scratch + k * n;
    T* pad = scratch + count * n;
    T* staging = pad + n + 2 * rx;
    Size next = 0;
    const auto load = [&](Size j) {
      cancelled(&work);
      const auto sy = edge_index(
          g, static_cast<std::int64_t>(y0 + j) - static_cast<std::int64_t>(ry),
          g.h);
      T* dst = scratch + next * n;
      if (++next == count)
        next = 0;
      if (sy < 0)
        std::fill_n(dst, n, static_cast<T>(g.cval));
      else
        horizontal(row(g, plane, sy, x, n, rx, pad, &work), dst, n, wx);
    };
    for (Size j = 0; j < 2 * ry; ++j)
      load(j);
    Size y = 0;
    for (; y + 4 <= h; y += 4) {
      for (Size q = 0; q < 4; ++q)
        load(y + 2 * ry + q);
      T* dst = layout.strides[g.ya] == static_cast<std::int64_t>(n * sizeof(T))
                   ? plane.destination(y0 + y, x)
                   : nullptr;
      four(ring + next, dst ? dst : staging, n, wy);
      if (!dst) {
        for (Size q = 0; q < 4; ++q) {
          T* p = plane.destination(y0 + y + q, x);
          if (p)
            std::memcpy(p, staging + q * n, n * sizeof(T));
          else
            plane.scatter(y0 + y + q, x, n, staging + q * n);
        }
      }
    }
    for (; y < h; ++y) {
      load(y + 2 * ry);
      T* dst = plane.destination(y0 + y, x);
      const Size start = (next + 3 < count) ? next + 3 : next + 3 - count;
      one(ring + start, dst ? dst : staging, n, wy);
      if (!dst)
        plane.scatter(y0 + y, x, n, staging);
    }
  }
  check(work(0));
  return true;
}
#endif

// Assemble each incoming row at its signed stride. Halo taps extend across
// physical view boundaries using global coordinates, including for an ROI.
template <class T>
void three_view_yx(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                   const Kernel& kernel, const ps_kernel_invocation_v8& inv,
                   const ps_kernel_mutable_view_v8& out, Coordinate at,
                   T* scratch, const Work& work) {
  ViewPlane<T> plane{g, Reader{kernel, inv}, out, at};
  const auto& layout = *out.layout;
  const Size w = layout.shape[g.xa], h = layout.shape[g.ya];
  const Size x0 = layout.origin[g.xa], y0 = layout.origin[g.ya];
  const Size pitch = std::min(w, kColumns) + 2;
  T* vertical = scratch + 3 * pitch;
  const T c = static_cast<T>(g.cval);
  const T a = ay.weights[0], b = ay.weights[1];
  admit(&work, Wide(h) * (6 * Wide(w) + 6 * ((w - 1) / kColumns + 1)));
  for (Size j = 0; j < h; ++j) {
    auto y = y0 + j;
    for (Size offset = 0; offset < w; offset += kColumns) {
      cancelled(&work);
      const Size x = x0 + offset, n = std::min(w - offset, kColumns);
      const T* rows[3];
      for (Size k = 0; k < 3; ++k) {
        const auto mapped = g.map(static_cast<std::int64_t>(y + k) - 1, g.h);
        auto* pad = scratch + k * pitch;
        if (mapped < 0) {
          std::fill_n(pad, n + 2, c);
          rows[k] = pad;
        } else {
          rows[k] = row<T>(g, plane, mapped, x, n, 1, pad, &work) - 1;
        }
      }
      for (Size i = 0; i < n + 2; ++i)
        vertical[i] = std::fma(rows[0][i] + rows[2][i], b, rows[1][i] * a);
      if (g.boundary == Boundary::Constant) {
        if (!x)
          vertical[0] = c;
        if (x + n == g.w)
          vertical[n + 1] = c;
      }
      T* target = plane.destination(y, x);
      convolve<1>(vertical + 1, 1, target ? target : scratch, n,
                  ax.weights.data(), 1, &work);
      if (!target)
        plane.scatter(y, x, n, scratch);
    }
  }
  check(work(0));
}

#if PS_FRQ_PACKETS
// A singleton Y axis needs only one horizontal pass and, for zero
// extension, the center vertical weight. Only its two ends need padding.
template <class T>
bool dense_single_row(const Geometry& g, const Axis<T>& ax, const Axis<T>& ay,
                      const T* input, T* output, const Work* work) {
  const Size w = g.w, rx = ax.radius;
  const bool constant = g.boundary == Boundary::Constant;
  if (g.h != 1 || w < 64 || !rx || rx > 8 || ay.weights.empty() ||
      (constant && static_cast<T>(g.cval) != T(0)) ||
      !frequency::transform_packets_available())
    return false;
  const Size ry = constant ? ay.radius : 0;
  const Size strips = (w - 1) / kColumns + 1;
  admit(work, Wide(w) * (2 + 2 * Wide(rx) + 2 * Wide(ry)) + 2 * rx * strips);
  const auto filter = dense_horizontal<T>(rx);
  const auto run = [&](const T* src, Size x, Size n) {
    cancelled(work);
    filter(src, output + x, n, ax.weights.data());
    if (ry) {
      const T center = ay.weights[0];
      for (Size i = 0; i < n; ++i)
        output[x + i] *= center;
    }
  };
  constexpr Size kEdge = 16;
  T pad[kEdge + 16];
  DensePlane<T> plane{input, output, w};
  run(row(g, plane, 0, 0, kEdge, rx, pad, work), 0, kEdge);
  for (Size x = kEdge; x < w - kEdge;) {
    const Size n = std::min<Size>(w - kEdge - x, 2048);
    run(input + x, x, n);
    x += n;
  }
  run(row(g, plane, 0, w - kEdge, kEdge, rx, pad, work), w - kEdge, kEdge);
  if (work)
    check((*work)(0));
  return true;
}
#endif

template <class T>
void dense(const Geometry& g, const Axis<T>& x, const Axis<T>& y,
           const T* input, T* output, T* scratch, const Work* work = nullptr) {
#ifdef PS_GAUSSIAN_BLOCK_MATRIX
  if (block_matrix::apply(
          g, x.radius, y.radius, x.weights.data(), y.weights.data(), 0, 0, g.w,
          g.h, DensePlane<T>{input, output, g.w}, scratch, work, input))
    return;
#endif
#if PS_FRQ_PACKETS
  if (dense_single_row(g, x, y, input, output, work))
    return;
  if (dense_wide(g, x, y, input, output, scratch, work))
    return;
#endif

  if (vertical_first(g, x, y)) {
    three_dense_yx(g, x, y, input, output, work);
    return;
  }
#if PS_FRQ_PACKETS
  if (dense_small(g, x, y, input, output, scratch, work))
    return;
  if (dense_rows(g, x, y, input, output, scratch, work))
    return;
#endif
  rectangle(g, x, y, 0, 0, g.w, g.h, DensePlane<T>{input, output, g.w}, scratch,
            work);
}

template <class T>
void apply(const Geometry& g, const Axis<T>& x, const Axis<T>& y,
           const Kernel& kernel, const ps_kernel_invocation_v8& inv,
           const Work& work) {
  auto* scratch = static_cast<T*>(inv.scratch[0].allocation);
  const auto& output = inv.outputs[0];
  const auto& layout = *output.layout;
  if (inv.input_count == 1 && layout.rank == 2 && g.ya == 0 && g.xa == 1 &&
      layout.shape[0] == g.h && layout.shape[1] == g.w) {
    const auto& input = inv.inputs[0];
    const auto& source = *input.layout;
    const auto* from =
        static_cast<const unsigned char*>(input.allocation) + input.byte_offset;
    auto* to =
        static_cast<unsigned char*>(output.allocation) + output.byte_offset;
    if (source.shape[0] == g.h && source.shape[1] == g.w &&
        source.strides[1] == sizeof(T) && layout.strides[1] == sizeof(T) &&
        source.strides[0] == static_cast<std::int64_t>(g.w * sizeof(T)) &&
        layout.strides[0] == source.strides[0] &&
        reinterpret_cast<std::uintptr_t>(from) % alignof(T) == 0 &&
        reinterpret_cast<std::uintptr_t>(to) % alignof(T) == 0) {
      dense(g, x, y, reinterpret_cast<const T*>(from), reinterpret_cast<T*>(to),
            scratch, &work);
      return;
    }
  }
  Coordinate at{};
  Size planes = 1;
  for (unsigned a = 0; a < layout.rank; ++a) {
    at[a] = layout.origin[a];
    if (a != g.ya && a != g.xa)
      planes *= layout.shape[a];
  }
  for (Size p = 0; p < planes; ++p) {
    if (vertical_first(g, x, y)) {
      three_view_yx(g, x, y, kernel, inv, output, at, scratch, work);
    } else {
      bool filtered = false;
#ifdef PS_GAUSSIAN_BLOCK_MATRIX
      filtered = block_matrix::apply(
          g, x.radius, y.radius, x.weights.data(), y.weights.data(),
          layout.origin[g.xa], layout.origin[g.ya], layout.shape[g.xa],
          layout.shape[g.ya], ViewPlane<T>{g, Reader{kernel, inv}, output, at},
          scratch, &work);
#endif
#if PS_FRQ_PACKETS
      if (!filtered)
        filtered = view_wide(g, x, y, kernel, inv, output, at, scratch, work);
      if (!filtered)
        filtered = view_rows(g, x, y, kernel, inv, output, at, scratch, work);
#endif
      if (!filtered)
        rectangle(g, x, y, layout.origin[g.xa], layout.origin[g.ya],
                  layout.shape[g.xa], layout.shape[g.ya],
                  ViewPlane<T>{g, Reader{kernel, inv}, output, at}, scratch,
                  &work);
    }
    for (unsigned a = layout.rank; a-- > 0;) {
      if (a == g.ya || a == g.xa)
        continue;
      if (++at[a] < layout.origin[a] + layout.shape[a])
        break;
      at[a] = layout.origin[a];
    }
  }
}
}  // namespace ps::plugin_internal::filter::native_gaussian
