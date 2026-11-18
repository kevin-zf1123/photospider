// Copyright 2026 Photospider Authors
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "08-transform/kernels.hpp"
#include "common/registry.hpp"

namespace ps::plugin_internal::transform {
namespace {
enum class ResizeKind { Nearest, Separable, Area };
struct ResizeProgram final : Program {
  ResizeKind kind;
  Frame source, target;
  ElementType type;
  unsigned source_member;
  std::uint64_t channels;
  Boundary bx, by;
  FilterOptions reconstruction;
  bool antialias = true;
  ResizeProgram(ResizeKind k, const std::vector<OperationMetadata>& in,
                const Parameters& p)
      : kind(k),
        source(frame(p, "source_frame")),
        target(frame(p, "target_canvas")),
        bx(boundary(generation::text(p, "boundary_x"))),
        by(boundary(generation::text(p, "boundary_y"))) {
    source_member = named_tensor(in[0], "values");
    const auto& image = in[0].result_schema->tensors[source_member];
    image_shape(image, source);
    type = image.descriptor.element_type;
    channels = image.descriptor.shape[2];
    check_shape(one_tensor(in[1]), {channels}, type);
    require(kind == ResizeKind::Nearest || generation::floating(type),
            "filtered resize requires Float32/64");
    if (kind == ResizeKind::Separable) {
      reconstruction = filter(p);
      if (p.count("antialias"))
        antialias = std::get<bool>(p.at("antialias"));
    }
    generation::add_output(
        this, image_schema(type, target.height, target.width, channels));
  }
  std::uint64_t tap_capacity(const RegionDimension& out, bool x) const {
    using U = unsigned __int128;
    const auto n = x ? source.width : source.height;
    const auto m = x ? target.width : target.height;
    U count = out.extent;
    if (kind == ResizeKind::Area) {
      const U left = static_cast<U>(out.offset) * n;
      const U right = static_cast<U>(out.offset + out.extent) * n;
      count = (right + m - 1) / m - left / m + out.extent - 1;
    } else if (kind == ResizeKind::Separable) {
      const U radius = reconstruction.kind == Filter::Linear     ? 1
                       : reconstruction.kind == Filter::Lanczos3 ? 3
                                                                 : 2;
      const U stretch = antialias && n > m ? n : m;
      count *= (2 * radius * stretch + m - 1) / m + 2;
    }
    require(count <= PTRDIFF_MAX / sizeof(Tap), "resize tap capacity overflow");
    return static_cast<std::uint64_t>(count);
  }
  void append_taps(AxisPlan* axis, std::uint64_t i, bool x,
                   const Work& work) const {
    const auto n = x ? source.width : source.height;
    const auto m = x ? target.width : target.height;
    const auto first = axis->taps.size();
    if (kind == ResizeKind::Nearest) {
      const auto selected = static_cast<std::uint64_t>(
          (static_cast<unsigned __int128>(2) * i + 1) * n /
          (static_cast<unsigned __int128>(2) * m));
      axis->taps.push_back({selected, 1, false, true});
    } else if (kind == ResizeKind::Area) {
      append_area_taps(i, n, m, work, &axis->taps);
    } else {
      append_resize_taps(i, n, m, x ? bx : by, reconstruction, antialias, work,
                         &axis->taps);
    }
    axis->finish_span(first);
  }
  RegionDimension source_range(const RegionDimension& out, bool x) const {
    const auto n = x ? source.width : source.height;
    const auto m = x ? target.width : target.height;
    const auto last_output = out.offset + out.extent - 1;
    __int128 first, last;
    const auto floor_div = [](__int128 a, __int128 b) {
      const auto q = a / b;
      return q - (a % b < 0 ? 1 : 0);
    };
    if (kind == ResizeKind::Nearest) {
      first = (static_cast<__int128>(2) * out.offset + 1) * n / (2 * m);
      last = (static_cast<__int128>(2) * last_output + 1) * n / (2 * m);
    } else if (kind == ResizeKind::Area) {
      first = static_cast<__int128>(out.offset) * n / m;
      last = (static_cast<__int128>(last_output + 1) * n - 1) / m;
    } else {
      const __int128 radius = reconstruction.kind == Filter::Linear     ? 1
                              : reconstruction.kind == Filter::Lanczos3 ? 3
                                                                        : 2;
      const __int128 stretch = antialias && n > m ? n : m;
      const __int128 denominator = static_cast<__int128>(2) * m;
      const __int128 left = (static_cast<__int128>(2) * out.offset + 1) * n -
                            m - 2 * radius * stretch;
      const __int128 right = (static_cast<__int128>(2) * last_output + 1) * n -
                             m + 2 * radius * stretch;
      first = floor_div(left, denominator);
      last = -floor_div(-right, denominator);
    }
    const auto mode = x ? bx : by;
    if ((mode == Boundary::Wrap || mode == Boundary::ReflectEdge ||
         mode == Boundary::Reflect101) &&
        (first < 0 || last >= n))
      return {0, n};
    first = std::max<__int128>(0, std::min<__int128>(n - 1, first));
    last = std::max<__int128>(0, std::min<__int128>(n - 1, last));
    return {static_cast<std::uint64_t>(first),
            static_cast<std::uint64_t>(last - first + 1)};
  }
  std::vector<ReadRegion> support(unsigned, const Region& out) const override {
    const auto& d = out.dimensions();
    return {{0, source_member,
             Region({source_range(d[0], false),
                     source_range(d[1], true),
                     {0, channels}})},
            {1, 0, Region::whole({channels})}};
  }
  std::uint64_t task_scratch(unsigned, const Region& region) const override {
    const auto& d = region.dimensions();
    auto bytes =
        AxisPlan::storage_bytes(d[1].extent, tap_capacity(d[1], true),
                                kind != ResizeKind::Nearest) +
        AxisPlan::storage_bytes(d[0].extent, tap_capacity(d[0], false));
    if (kind != ResizeKind::Nearest)
      bytes +=
          static_cast<unsigned __int128>(source_range(d[0], false).extent) *
          d[1].extent * sizeof(double);
    // Reserve alignment slop for the arena and its typed allocations.
    bytes += 128;
    require(bytes <= PTRDIFF_MAX, "resize scratch overflow");
    return static_cast<std::uint64_t>(bytes);
  }
  template <class T>
  void execute(const Kernel& kernel,
               const ps_kernel_invocation_v8& invocation) const {
    const Reader reader{kernel, invocation};
    const Work work{invocation, work_limit};
    const auto& out = invocation.outputs[0];
    const auto& l = *out.layout;
    const auto& storage = invocation.scratch[0];
    std::pmr::monotonic_buffer_resource arena(storage.allocation, storage.bytes,
                                              std::pmr::null_memory_resource());
    AxisPlan ax(&arena), ay(&arena);
    const RegionDimension rx{l.origin[1], l.shape[1]},
        ry{l.origin[0], l.shape[0]};
    ax.reserve(l.shape[1], tap_capacity(rx, true), kind != ResizeKind::Nearest);
    ay.reserve(l.shape[0], tap_capacity(ry, false));
    work.poll(l.shape[0] + l.shape[1]);
    for (std::uint64_t x = 0; x < l.shape[1]; ++x)
      append_taps(&ax, l.origin[1] + x, true, work);
    for (std::uint64_t y = 0; y < l.shape[0]; ++y)
      append_taps(&ay, l.origin[0] + y, false, work);
    double* pixels = nullptr;
    if (kind != ResizeKind::Nearest) {
      const auto bytes =
          source_range(ry, false).extent * l.shape[1] * sizeof(double);
      pixels = static_cast<double*>(arena.allocate(bytes, alignof(double)));
    }
    for (auto c = l.origin[2]; c < l.origin[2] + l.shape[2]; ++c) {
      T border{};
      const auto value = reader.bits(1, 0, Coordinate{c});
      std::memcpy(&border, &value, sizeof(T));
      with_image<T>(kernel, invocation, 0, source_member, c,
                    [&](const auto& src) {
                      const auto dst = output_plane<T>(out, c);
                      const auto poll = [&](std::uint64_t n) { work.poll(n); };
                      if (kind == ResizeKind::Nearest)
                        indexed_copy(src, dst, ax, ay, 0, 0, l.shape[0],
                                     l.shape[1], border, poll);
                      else
                        separable_resize(src, dst, ax, ay, 0, 0, l.shape[0],
                                         l.shape[1], border, pixels, poll);
                    });
    }
  }
  void run(const Kernel& kernel,
           const ps_kernel_invocation_v8& invocation) const override {
    if (kind == ResizeKind::Nearest) {
      switch (generation::width(type)) {
        case 1:
          execute<std::uint8_t>(kernel, invocation);
          break;
        case 2:
          execute<std::uint16_t>(kernel, invocation);
          break;
        case 4:
          execute<std::uint32_t>(kernel, invocation);
          break;
        default:
          execute<std::uint64_t>(kernel, invocation);
          break;
      }
    } else if (type == ElementType::Float32) {
      execute<float>(kernel, invocation);
    } else {
      execute<double>(kernel, invocation);
    }
  }
};
OperationDefinition make_resize(const char* key, ResizeKind kind) {
  auto params = frame_parameters();
  generation::append(&params, boundary_parameters());
  if (kind == ResizeKind::Separable)
    generation::append(&params, filter_parameters(true));
  auto result = generation::operation(
      key, 2, std::move(params),
      {{"value", image_schema(ElementType::Float64, 1, 1, 1)}},
      [kind](const auto& inputs, const auto& p) {
        return std::make_shared<ResizeProgram>(kind, inputs, p);
      });
  result.traits.input_schema[0].tensor_key = "values";
  return result;
}
}  // namespace
}  // namespace ps::plugin_internal::transform

namespace ps::plugin_internal {
Status register_transform_resize(OperationRegistry* registry) {
  using namespace transform;  // NOLINT(build/namespaces)
  for (const auto& entry :
       {std::pair{"transform.resize_nearest", ResizeKind::Nearest},
        std::pair{"transform.resize_separable", ResizeKind::Separable},
        std::pair{"transform.resize_area", ResizeKind::Area}}) {
    auto status =
        registry->register_operation(make_resize(entry.first, entry.second));
    if (!status.ok())
      return status;
  }
  return Status::success();
}
}  // namespace ps::plugin_internal
