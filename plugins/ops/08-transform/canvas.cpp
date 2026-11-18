// Copyright 2026 Photospider Authors
#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "08-transform/kernels.hpp"
#include "common/registry.hpp"

namespace ps::plugin_internal::transform {
namespace {
enum class Kind { Crop, Pad, Flip, Transpose, Rotate };
std::vector<RegionDimension> pad_axis_support(__int128 first,
                                              std::uint64_t count,
                                              std::uint64_t size,
                                              Boundary mode) {
  using I = __int128;
  const I last = first + count - 1, n = size;
  if (mode == Boundary::Constant) {
    const auto low = std::max<I>(first, 0), high = std::min<I>(last, n - 1);
    if (low > high)
      return {};
    return {{static_cast<std::uint64_t>(low),
             static_cast<std::uint64_t>(high - low + 1)}};
  }
  if (mode == Boundary::Clamp) {
    const auto low = std::max<I>(0, std::min<I>(first, n - 1));
    const auto high = std::max<I>(0, std::min<I>(last, n - 1));
    return {{static_cast<std::uint64_t>(low),
             static_cast<std::uint64_t>(high - low + 1)}};
  }
  if (size == 1)
    return {{0, 1}};
  const I period = mode == Boundary::Wrap          ? n
                   : mode == Boundary::ReflectEdge ? 2 * n
                                                   : 2 * (n - 1);
  if (static_cast<I>(count) >= period)
    return {{0, size}};
  const auto modulo = [period](I value) {
    const auto r = value % period;
    return r < 0 ? r + period : r;
  };
  const auto phase = modulo(first);
  if (mode == Boundary::Wrap) {
    if (phase + count <= n)
      return {{static_cast<std::uint64_t>(phase), count}};
    return {{0, static_cast<std::uint64_t>(phase + count - n)},
            {static_cast<std::uint64_t>(phase),
             static_cast<std::uint64_t>(n - phase)}};
  }
  auto low = integer_tap(first, size, mode).index;
  auto high = integer_tap(last, size, mode).index;
  if (low > high)
    std::swap(low, high);
  const auto contains = [&](I value) { return modulo(value - phase) < count; };
  if (contains(0) || (mode == Boundary::ReflectEdge && contains(period - 1)))
    low = 0;
  if (contains(n - 1) || (mode == Boundary::ReflectEdge && contains(n)))
    high = size - 1;
  return {{low, high - low + 1}};
}

struct CanvasProgram final : Program {
  Kind kind;
  Frame source, target;
  ElementType type;
  unsigned source_member;
  std::uint64_t channels;
  Boundary bx = Boundary::Constant, by = Boundary::Constant;
  bool flip_x = false, flip_y = false;
  std::int64_t turns = 0;
  CanvasProgram(Kind k, const std::vector<OperationMetadata>& in,
                const Parameters& p)
      : kind(k), source(frame(p, "source_frame")) {
    source_member = named_tensor(in[0], "values");
    const auto& image = in[0].result_schema->tensors[source_member];
    image_shape(image, source);
    type = image.descriptor.element_type;
    channels = image.descriptor.shape[2];
    target = source;
    if (kind == Kind::Crop) {
      const auto bounds = integer_list(generation::text(p, "bounds"), 4);
      const __int128 w = static_cast<__int128>(bounds[2]) - bounds[0];
      const __int128 h = static_cast<__int128>(bounds[3]) - bounds[1];
      require(w > 0 && h > 0 && bounds[0] >= source.x &&
                  bounds[1] >= source.y &&
                  static_cast<__int128>(bounds[2]) <=
                      static_cast<__int128>(source.x) + source.width &&
                  static_cast<__int128>(bounds[3]) <=
                      static_cast<__int128>(source.y) + source.height,
              "transform crop bounds/shape mismatch");
      target = {bounds[0], bounds[1], static_cast<std::uint64_t>(w),
                static_cast<std::uint64_t>(h), source.aspect};
    } else if (kind == Kind::Pad) {
      target = frame(p, "target_canvas");
      check_shape(one_tensor(in[1]), {channels}, type);
      bx = boundary(generation::text(p, "boundary_x"));
      by = boundary(generation::text(p, "boundary_y"));
    } else {
      if (p.count("output_origin")) {
        const auto origin =
            integer_list(generation::text(p, "output_origin"), 2);
        target.x = origin[0];
        target.y = origin[1];
      }
      if (kind == Kind::Flip) {
        const auto axis = generation::text(p, "axis");
        require(axis == "horizontal" || axis == "vertical" || axis == "both",
                "transform flip axis");
        flip_x = axis != "vertical";
        flip_y = axis != "horizontal";
      }
      if (kind == Kind::Rotate) {
        turns = generation::integer(p, "turns_clockwise");
        require(turns >= 0 && turns <= 3, "transform quarter-turn shape");
      }
      if (kind == Kind::Transpose || (turns & 1)) {
        std::swap(target.width, target.height);
        target.aspect = 1 / source.aspect;
      }
    }
    generation::add_output(
        this, image_schema(type, target.height, target.width, channels));
  }
  std::pair<std::uint64_t, std::uint64_t> source_index(std::uint64_t x,
                                                       std::uint64_t y) const {
    if (kind == Kind::Crop)
      return {static_cast<std::uint64_t>(static_cast<__int128>(target.x) -
                                         source.x + x),
              static_cast<std::uint64_t>(static_cast<__int128>(target.y) -
                                         source.y + y)};
    if (kind == Kind::Flip)
      return {flip_x ? source.width - 1 - x : x,
              flip_y ? source.height - 1 - y : y};
    if (kind == Kind::Transpose)
      return {y, x};
    if (turns == 1)
      return {y, source.height - 1 - x};
    if (turns == 2)
      return {source.width - 1 - x, source.height - 1 - y};
    if (turns == 3)
      return {source.width - 1 - y, x};
    return {x, y};
  }
  std::vector<ReadRegion> support(unsigned, const Region& out) const override {
    const auto& d = out.dimensions();
    if (kind == Kind::Pad) {
      const auto xs = pad_axis_support(
          static_cast<__int128>(target.x) - source.x + d[1].offset, d[1].extent,
          source.width, bx);
      const auto ys = pad_axis_support(
          static_cast<__int128>(target.y) - source.y + d[0].offset, d[0].extent,
          source.height, by);
      std::vector<ReadRegion> result;
      for (const auto& y : ys)
        for (const auto& x : xs)
          result.push_back({0, source_member, Region({y, x, {0, channels}})});
      result.push_back({1, 0, Region::whole({channels})});
      return result;
    }
    const auto first = source_index(d[1].offset, d[0].offset);
    const auto last = source_index(d[1].offset + d[1].extent - 1,
                                   d[0].offset + d[0].extent - 1);
    const auto x = std::min(first.first, last.first);
    const auto y = std::min(first.second, last.second);
    return {{0, source_member,
             Region({{y, std::max(first.second, last.second) - y + 1},
                     {x, std::max(first.first, last.first) - x + 1},
                     {0, channels}})}};
  }
  std::uint64_t task_scratch(unsigned, const Region& region) const override {
    if (kind != Kind::Pad)
      return 0;
    const auto& d = region.dimensions();
    const auto bytes = AxisPlan::storage_bytes(d[1].extent, d[1].extent) +
                       AxisPlan::storage_bytes(d[0].extent, d[0].extent) + 128;
    require(bytes <= PTRDIFF_MAX, "pad scratch overflow");
    return static_cast<std::uint64_t>(bytes);
  }
  template <class T>
  void execute(const Kernel& kernel,
               const ps_kernel_invocation_v8& invocation) const {
    const Reader reader{kernel, invocation};
    const Work work{invocation, work_limit};
    const auto& out = invocation.outputs[0];
    const auto& l = *out.layout;
    int xx = 1, xy = 0, yx = 0, yy = 1;
    std::int64_t tx = 0, ty = 0;
    if (kind == Kind::Crop) {
      tx =
          static_cast<std::int64_t>(static_cast<__int128>(target.x) - source.x);
      ty =
          static_cast<std::int64_t>(static_cast<__int128>(target.y) - source.y);
    } else if (kind == Kind::Flip) {
      if (flip_x) {
        xx = -1;
        tx = source.width - 1;
      }
      if (flip_y) {
        yy = -1;
        ty = source.height - 1;
      }
    } else if (kind == Kind::Transpose || (turns & 1)) {
      xx = yy = 0;
      xy = yx = 1;
      if (kind != Kind::Transpose && turns == 1) {
        yx = -1;
        ty = source.height - 1;
      }
      if (kind != Kind::Transpose && turns == 3) {
        xy = -1;
        tx = source.width - 1;
      }
    } else if (turns == 2) {
      xx = yy = -1;
      tx = source.width - 1;
      ty = source.height - 1;
    }
    std::pmr::monotonic_buffer_resource arena(
        invocation.scratch_count ? invocation.scratch[0].allocation : nullptr,
        invocation.scratch_count ? invocation.scratch[0].bytes : 0,
        std::pmr::null_memory_resource());
    AxisPlan ax(&arena), ay(&arena);
    if (kind == Kind::Pad) {
      ax.reserve(l.shape[1], l.shape[1]);
      ay.reserve(l.shape[0], l.shape[0]);
      work.poll(l.shape[0] + l.shape[1]);
      for (std::uint64_t x = 0; x < l.shape[1]; ++x)
        ax.append({integer_tap(
            static_cast<__int128>(target.x) - source.x + l.origin[1] + x,
            source.width, bx)});
      for (std::uint64_t y = 0; y < l.shape[0]; ++y)
        ay.append({integer_tap(
            static_cast<__int128>(target.y) - source.y + l.origin[0] + y,
            source.height, by)});
    }
    for (auto c = l.origin[2]; c < l.origin[2] + l.shape[2]; ++c) {
      T border{};
      if (kind == Kind::Pad) {
        const auto value = reader.bits(1, 0, Coordinate{c});
        std::memcpy(&border, &value, sizeof(T));
      }
      with_image<T>(
          kernel, invocation, 0, source_member, c, [&](const auto& src) {
            const auto dst = output_plane<T>(out, c);
            const auto poll = [&](std::uint64_t n) { work.poll(n); };
            if (kind == Kind::Pad)
              indexed_copy(src, dst, ax, ay, 0, 0, l.shape[0], l.shape[1],
                           border, poll);
            else
              copy_transform(src, dst, l.shape[0], l.shape[1], l.origin[1],
                             l.origin[0], xx, xy, yx, yy, tx, ty, poll);
          });
    }
  }
  void run(const Kernel& kernel,
           const ps_kernel_invocation_v8& invocation) const override {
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
  }
};
OperationDefinition make_canvas(const char* key, Kind kind) {
  auto params = frame_parameters(kind == Kind::Pad);
  if (kind == Kind::Crop)
    params.push_back({"bounds", OperationParameterType::String});
  if (kind == Kind::Pad)
    generation::append(&params, boundary_parameters());
  if (kind == Kind::Flip || kind == Kind::Transpose || kind == Kind::Rotate)
    params.push_back({"output_origin", OperationParameterType::String, false});
  if (kind == Kind::Flip)
    params.push_back({"axis", OperationParameterType::String});
  if (kind == Kind::Rotate)
    params.push_back({"turns_clockwise", OperationParameterType::Int64});
  auto result = generation::operation(
      key, kind == Kind::Pad ? 2 : 1, std::move(params),
      {{"value", image_schema(ElementType::Float64, 1, 1, 1)}},
      [kind](const auto& inputs, const auto& p) {
        return std::make_shared<CanvasProgram>(kind, inputs, p);
      });
  result.traits.input_schema[0].tensor_key = "values";
  return result;
}
}  // namespace
}  // namespace ps::plugin_internal::transform

namespace ps::plugin_internal {
Status register_transform_canvas(OperationRegistry* registry) {
  using namespace transform;  // NOLINT(build/namespaces)
  for (const auto& entry :
       {std::pair{"transform.crop_integer", Kind::Crop},
        std::pair{"transform.pad_canvas", Kind::Pad},
        std::pair{"transform.flip_axes", Kind::Flip},
        std::pair{"transform.transpose_xy", Kind::Transpose},
        std::pair{"transform.rotate_quarter_turns", Kind::Rotate}}) {
    auto status =
        registry->register_operation(make_canvas(entry.first, entry.second));
    if (!status.ok())
      return status;
  }
  return Status::success();
}
}  // namespace ps::plugin_internal
