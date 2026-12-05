// Copyright 2026 Photospider contributors
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "05-filter/advanced.hpp"
#include "05-filter/gaussian_fast_coefficients.hpp"
#include "05-filter/gaussian_native_kernel.hpp"

namespace ps::plugin_internal::filter {
namespace {
struct AxisParameters {
  double sigma;
  std::uint64_t radius;

  AxisParameters(const Parameters& p, bool is_y)
      : sigma(real(p, is_y ? "sigma_y" : "sigma_x")) {
    const auto r = integer(p, is_y ? "radius_y" : "radius_x");
    radius_extent(r);
    parameter(std::isfinite(sigma) && sigma >= 0 && (sigma != 0 || r == 0),
              "Gaussian sigma must be finite and nonnegative; zero requires "
              "zero radius");
    radius = static_cast<std::uint64_t>(r);
  }
  std::uint64_t extent() const { return 2 * radius + 1; }
};

struct NativeCoefficients final : Program {
  AxisParameters x, y;
  explicit NativeCoefficients(const Parameters& p) : x(p, false), y(p, true) {
    parameter(integer(p, "x_axis") == 0 && integer(p, "y_axis") == 0,
              "Gaussian coefficient vector output axes must be zero");
    add_output(this, tensor_schema(ElementType::Float64, {x.extent()}));
    add_output(this, tensor_schema(ElementType::Float64, {y.extent()}));
  }
  void compute(const Kernel& k, const ps_kernel_invocation_v8& inv,
               const Work& work) const {
    const auto& axis = k.writes[0].first == 0 ? x : y;
    const auto& out = inv.outputs[0];
    const auto start = out.layout->origin[0];
    const auto count = out.layout->shape[0];
    const auto stride = out.layout->strides[0];
    auto* dst = static_cast<unsigned char*>(out.allocation) + out.byte_offset;
    for (std::uint64_t offset = 0; offset < count; offset += 1024) {
      const auto n = std::min<std::uint64_t>(1024, count - offset);
      work.poll(n);
      native_gaussian::fill_coefficients(
          axis.sigma, axis.radius, start + offset, n,
          dst + static_cast<std::int64_t>(offset) * stride, stride);
    }
  }
  void run(const Kernel& k, const ps_kernel_invocation_v8& inv) const override {
    compute(k, inv, Work{inv, work_limit});
  }
  void run_v9(const Kernel& k,
              const ps_kernel_invocation_v9& inv) const override {
    compute(k, inv.views, Work{inv.views, work_limit, 0, inv.work});
  }
};

template <typename T>
struct NativeGaussian final : Program {
  Geometry geometry;
  native_gaussian::Axis<T> x, y;

  NativeGaussian(const OperationMetadata& in, const Parameters& p,
                 const AxisParameters& xp, const AxisParameters& yp)
      : geometry(tensor(in, true), p, yp.extent(), xp.extent(), Kind::Gaussian),
        x(xp.sigma, xp.radius),
        y(yp.sigma, yp.radius) {
    // Publish only the halo that survives native weight conversion.
    geometry.kw = 2 * x.radius + 1;
    geometry.kh = 2 * y.radius + 1;
    geometry.ax = x.radius;
    geometry.ay = y.radius;
    add_output(this,
               field_schema(in, tensor(in, true).descriptor.element_type));
  }
  std::vector<ReadRegion> support(unsigned, const Region& q) const override {
    std::vector<ReadRegion> reads;
    for (auto& r : geometry.support(q))
      reads.push_back({0, 0, std::move(r)});
    return reads;
  }
  std::uint64_t task_scratch(unsigned, const Region& q) const override {
    const auto& dims = q.dimensions();
    const auto width = dims[geometry.xa].extent;
    const auto height = dims[geometry.ya].extent;
    return native_gaussian::scratch_bytes<T>(geometry, width, height, x, y);
  }
  void run(const Kernel& k, const ps_kernel_invocation_v8& inv) const override {
    native_gaussian::apply(geometry, x, y, k, inv, Work{inv, work_limit});
  }
  void run_v9(const Kernel& k,
              const ps_kernel_invocation_v9& inv) const override {
    native_gaussian::apply(geometry, x, y, k, inv.views,
                           Work{inv.views, work_limit, 0, inv.work});
  }
};
std::vector<Parameter> parameters() {
  return {{"y_axis", Type::Int64},    {"x_axis", Type::Int64},
          {"sigma_y", Type::Float64}, {"sigma_x", Type::Float64},
          {"radius_y", Type::Int64},  {"radius_x", Type::Int64}};
}
}  // namespace

OperationDefinition make_gaussian_coefficients_fast() {
  const auto vector = tensor_schema(ElementType::Float64, {1});
  return generation::budgeted_operation(generation::operation(
      "filter.gaussian_coefficients_fast", 0, parameters(),
      {{"kernel_x", vector}, {"kernel_y", vector}},
      [](const auto&, const auto& p) {
        return std::make_shared<NativeCoefficients>(p);
      }));
}
OperationDefinition make_gaussian_filter_fast() {
  auto parameters_spec = parameters();
  generation::append(&parameters_spec,
                     {{"boundary", Type::String}, {"cval", Type::Float64}});
  auto definition = generation::operation(
      "filter.gaussian_filter_fast", 1, std::move(parameters_spec),
      {{"output", tensor_schema(ElementType::Float64, {1, 1})}},
      [](const auto& in, const auto& p) -> std::shared_ptr<Program> {
        FloatingEnvironment environment;
        if (!environment.active())
          throw Status{ErrorCode::OperationFailed,
                       "Gaussian floating environment unavailable"};
        parameter(std::isfinite(real(p, "cval")),
                  "Gaussian cval must be finite");
        const AxisParameters x(p, false), y(p, true);
        if (tensor(in.at(0), true).descriptor.element_type ==
            ElementType::Float32)
          return std::make_shared<NativeGaussian<float>>(in[0], p, x, y);
        return std::make_shared<NativeGaussian<double>>(in[0], p, x, y);
      });
  definition.reusable_tiles = true;
  return generation::budgeted_operation(std::move(definition));
}
}  // namespace ps::plugin_internal::filter
