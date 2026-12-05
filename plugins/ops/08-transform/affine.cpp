// Copyright 2026 Photospider Authors
#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <new>
#include <utility>
#include <vector>

#include "08-transform/forward_affine.hpp"
#include "common/registry.hpp"
#include "photospider/plugin/bounded_cpu.hpp"

namespace ps::plugin_internal::transform {
namespace {
struct AffineMap final : Program {
  Frame source, target;
  ElementType type;
  bool forward;
  AffineMap(const std::vector<OperationMetadata>& in, const Parameters& p)
      : source(frame(p, "source_frame")),
        target(frame(p, "target_canvas")),
        type(map_type(p)),
        forward(generation::text(p, "direction") == "forward") {
    const auto& matrix = one_tensor(in[0]);
    require(matrix.descriptor.shape == std::vector<std::uint64_t>{2, 3} &&
                generation::floating(matrix.descriptor.element_type),
            "affine matrix requires Float32/64[2,3]");
    const auto direction = generation::text(p, "direction");
    require(direction == "forward" || direction == "inverse",
            "affine direction");
    generation::add_output(this, map_schema(type, target.height, target.width));
  }
  std::vector<ReadRegion> support(unsigned, const Region&) const override {
    return {{0, 0, Region::whole({2, 3})}};
  }
  std::uint64_t task_scratch(unsigned, const Region& r) const override {
    const auto w =
        forward && r.dimensions().size() == 3 ? r.dimensions()[1].extent : 0;
    const auto bytes = sizeof(GeometryScratch) +
                       static_cast<unsigned __int128>(w) * sizeof(double);
    require(bytes <= PTRDIFF_MAX, "affine scratch overflow");
    return static_cast<std::uint64_t>(bytes);
  }
  void run(const Kernel& kernel,
           const ps_kernel_invocation_v8& invocation) const override {
    const Reader reader{kernel, invocation};
    const Work work{invocation, work_limit};
    std::array<double, 6> matrix{};
    const auto& input = invocation.inputs[0];
    if (invocation.input_count == 1 &&
        input.layout->element_type ==
            static_cast<unsigned>(ElementType::Float64) &&
        input.layout->strides[0] == 3 * sizeof(double) &&
        input.layout->strides[1] == sizeof(double)) {
      std::memcpy(matrix.data(),
                  static_cast<const unsigned char*>(input.allocation) +
                      input.byte_offset,
                  sizeof(matrix));
    } else {
      for (unsigned i = 0; i < 6; ++i)
        matrix[i] = reader.number(0, 0, Coordinate{i / 3, i % 3});
    }
    const auto& output = invocation.outputs[0];
    const auto& layout = *output.layout;
    void* storage = invocation.scratch[0].allocation;
    const bool validity = kernel.writes[0].second == 1;
    const auto execute = [&](auto tag) {
      using T = decltype(tag);
      const auto dx = validity ? Plane<T>{} : output_plane<T>(output, 0);
      const auto dy = validity ? Plane<T>{} : output_plane<T>(output, 1);
      const auto mask =
          validity ? output_plane<std::uint8_t>(output) : Plane<std::uint8_t>{};
      const auto poll = [&](std::uint64_t n) { work.poll(n); };
      if (forward)
        affine_detail::forward_coordinates(affine_detail::ForwardInvocation<T>{
            matrix, target, layout.origin[1], layout.origin[0], layout.shape[1],
            layout.shape[0], dx, dy, mask, validity, storage, work});
      else
        affine_coordinates(matrix, target.x, target.y, layout.origin[1],
                           layout.origin[0], layout.shape[0], layout.shape[1],
                           dx, dy, mask, validity, poll, storage);
    };
    if (type == ElementType::Float32)
      execute(float{});
    else
      execute(double{});
  }
};
struct BuildAffine final : Program {
  explicit BuildAffine(const std::vector<OperationMetadata>& in) {
    for (unsigned i = 0; i < 5; ++i)
      check_shape(one_tensor(in[i]), {i == 4 ? 1U : 2U}, ElementType::Float64);
    generation::add_output(this, matrix_schema());
  }
  void run(const Kernel& kernel,
           const ps_kernel_invocation_v8& invocation) const override {
    const Reader reader{kernel, invocation};
    Work{invocation, work_limit}.poll(12);
    const auto number = [&](unsigned port, unsigned component) {
      return reader.number(port, 0, Coordinate{component});
    };
    const double px = number(0, 0), py = number(0, 1);
    const double tx = number(1, 0), ty = number(1, 1);
    const double sx = number(2, 0), sy = number(2, 1);
    const double hx = number(3, 0), hy = number(3, 1);
    const auto a = affine_matrix(px, py, tx, ty, sx, sy, hx, hy, number(4, 0));
    for (unsigned i = 0; i < 6; ++i)
      generation::store(invocation.outputs[0], Coordinate{i / 3, i % 3},
                        geometry_bits(a[i], ElementType::Float64));
  }
};
struct ReformatMap final : Program {
  Frame source, target;
  ElementType type;
  ReformatGeometry geometry;
  explicit ReformatMap(const Parameters& p)
      : source(frame(p, "source_frame")),
        target(frame(p, "target_canvas")),
        type(map_type(p)),
        geometry(source, target, generation::text(p, "mode") == "fit",
                 generation::text(p, "mode") == "stretch",
                 generation::real(p, "align_x", .5),
                 generation::real(p, "align_y", .5)) {
    const auto mode = generation::text(p, "mode");
    require(mode == "fit" || mode == "fill" || mode == "stretch",
            "reformat mode");
    generation::add_output(this, map_schema(type, target.height, target.width));
  }
  std::uint64_t task_scratch(unsigned, const Region& out) const override {
    const auto bytes =
        static_cast<unsigned __int128>(out.dimensions()[1].extent) *
            sizeof(double) +
        sizeof(GeometryScratch);
    require(bytes <= PTRDIFF_MAX, "reformat scratch overflow");
    return static_cast<std::uint64_t>(bytes);
  }
  std::vector<ReadRegion> support(unsigned, const Region&) const override {
    return {};
  }
  void run(const Kernel& kernel,
           const ps_kernel_invocation_v8& invocation) const override {
    const Work work{invocation, work_limit};
    const auto& output = invocation.outputs[0];
    const auto& layout = *output.layout;
    const bool validity = kernel.writes[0].second == 1;
    const auto execute = [&](auto tag) {
      using T = decltype(tag);
      auto* scratch = new (invocation.scratch[0].allocation) GeometryScratch;
      auto* columns = reinterpret_cast<double*>(scratch + 1);
      reformat_coordinates(
          geometry, layout.origin[1], layout.origin[0], layout.shape[0],
          layout.shape[1], validity ? Plane<T>{} : output_plane<T>(output, 0),
          validity ? Plane<T>{} : output_plane<T>(output, 1),
          validity ? output_plane<std::uint8_t>(output) : Plane<std::uint8_t>{},
          validity, scratch, columns, [&](std::uint64_t n) { work.poll(n); });
    };
    if (type == ElementType::Float32)
      execute(float{});
    else
      execute(double{});
  }
};
}  // namespace
}  // namespace ps::plugin_internal::transform

namespace ps::plugin_internal {
Status register_transform_affine(OperationRegistry* registry) {
  using namespace transform;  // NOLINT(build/namespaces)
  auto params = frame_parameters();
  params.push_back({"map_dtype", OperationParameterType::String, false});
  params.push_back({"direction", OperationParameterType::String});
  auto status = registry->register_operation(
      generation::operation("transform.make_affine_map", 1, params,
                            {{"value", map_schema(ElementType::Float64, 1, 1)}},
                            [](const auto& in, const auto& p) {
                              return std::make_shared<AffineMap>(in, p);
                            }));
  if (!status.ok())
    return status;
  status =
      registry->register_operation(bounded_cpu_operation(generation::operation(
          "transform.build_affine_matrix", 5, {}, {{"value", matrix_schema()}},
          [](const auto& in, const auto&) {
            return std::make_shared<BuildAffine>(in);
          })));
  if (!status.ok())
    return status;
  params = frame_parameters();
  params.push_back({"map_dtype", OperationParameterType::String, false});
  params.push_back({"mode", OperationParameterType::String});
  params.push_back({"align_x", OperationParameterType::Float64, false});
  params.push_back({"align_y", OperationParameterType::Float64, false});
  return registry->register_operation(
      generation::operation("transform.make_reformat_map", 0, params,
                            {{"value", map_schema(ElementType::Float64, 1, 1)}},
                            [](const auto&, const auto& p) {
                              return std::make_shared<ReformatMap>(p);
                            }));
}
}  // namespace ps::plugin_internal
