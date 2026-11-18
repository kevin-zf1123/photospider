// Copyright 2026 Photospider Authors
#include <iomanip>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "08-transform/common.hpp"
#include "photospider/ops/numeric/workflow_authoring.hpp"
#include "photospider/ops/transform.hpp"

namespace ps::transform {
namespace {
using plugin_internal::transform::Parameters;
[[noreturn]] void invalid(const char* message) {
  throw Status{ErrorCode::InvalidArgument, message,
               FailureReason::InvalidDomain};
}
std::string dtype(ElementType type) {
  if (type == ElementType::Float32)
    return "float32";
  if (type == ElementType::Float64)
    return "float64";
  invalid("transform map_dtype requires Float32/64");
}
std::string sampler_key(const SamplerOptions& options, bool allow_ewa) {
  std::string key;
  std::set<std::string> strings{"boundary_x", "boundary_y"};
  if (options.member == "GEO-06A") {
    key = "transform.remap_nearest_raw";
  } else if (options.member == "GEO-06B") {
    key = "transform.remap_filtered_raw";
    strings.insert("kernel");
    strings.insert("cubic_parameters");
  } else if (allow_ewa && options.member == "GEO-15C") {
    key = "transform.sample_ewa_gaussian";
  } else {
    invalid("unsupported transform sampler_member");
  }
  for (const auto& item : options.parameters) {
    if (strings.count(item.first)) {
      if (!std::holds_alternative<std::string>(item.second))
        invalid("sampler parameter requires String");
    } else if (options.member == "GEO-15C" && item.first == "max_anisotropy") {
      if (!std::holds_alternative<double>(item.second))
        invalid("max_anisotropy requires Float64");
    } else {
      invalid("sampler_parameters cannot override workflow bindings");
    }
  }
  for (const auto* axis : {"boundary_x", "boundary_y"}) {
    if (!options.parameters.count(axis))
      invalid("sampler boundary is required");
    (void)plugin_internal::transform::boundary(
        std::get<std::string>(options.parameters.at(axis)));
  }
  if (options.member == "GEO-06B") {
    if (!options.parameters.count("kernel"))
      invalid("sampler kernel is required");
    (void)plugin_internal::transform::filter(options.parameters);
  }
  return key;
}
Parameters map_parameters(const Canvas& source, const Canvas& target,
                          ElementType map_dtype) {
  Parameters result{{"source_frame", encode_canvas(source)},
                    {"target_canvas", encode_canvas(target)},
                    {"map_dtype", dtype(map_dtype)}};
  // Establish shape-driving records before modifying the caller's document.
  (void)plugin_internal::transform::frame(result, "source_frame");
  (void)plugin_internal::transform::frame(result, "target_canvas");
  return result;
}
template <std::size_t N>
std::string encode_ints(const std::array<std::int64_t, N>& values) {
  std::string result;
  for (const auto value : values) {
    if (!result.empty())
      result += ',';
    result += std::to_string(value);
  }
  return result;
}
}  // namespace

std::string encode_canvas(const Canvas& canvas) {
  std::ostringstream stream;
  stream.imbue(std::locale::classic());
  stream << canvas.origin[0] << ',' << canvas.origin[1] << ','
         << canvas.extent[0] << ',' << canvas.extent[1] << ','
         << std::setprecision(std::numeric_limits<double>::max_digits10)
         << canvas.pixel_aspect;
  return stream.str();
}
std::string encode_bounds(const std::array<std::int64_t, 4>& bounds) {
  return encode_ints(bounds);
}
std::string encode_origin(const std::array<std::int64_t, 2>& origin) {
  return encode_ints(origin);
}
Result<WorkflowNodeOutput> warp_affine(WorkflowDocument& document,
                                       WorkflowInput source,
                                       WorkflowInput matrix,
                                       WorkflowInput border,
                                       WorkflowInput invalid_fill,
                                       const WarpAffineOptions& options) {
  try {
    const auto key = sampler_key(options.sampler, false);
    if (options.direction != "forward" && options.direction != "inverse")
      invalid("affine direction requires forward or inverse");
    auto parameters = map_parameters(options.source_frame,
                                     options.target_canvas, options.map_dtype);
    parameters["direction"] = options.direction;
    const auto ids =
        plugin_internal::generation::take(numeric::available_workflow_node_ids(
            document, 2, {source, matrix, border, invalid_fill}));
    auto staged = document;
    staged.nodes.push_back(
        {ids[0], "transform.make_affine_map", {matrix}, parameters});
    const WorkflowNodeOutput map{ids[0], "value"};
    auto sampling = options.sampler.parameters;
    sampling["source_frame"] = encode_canvas(options.source_frame);
    staged.nodes.push_back(
        {ids[1], key, {source, map, map, border, invalid_fill}, sampling});
    Result<WorkflowNodeOutput> result(WorkflowNodeOutput{ids[1], "value"});
    document = std::move(staged);
    return result;
  } catch (const Status& status) {
    return Result<WorkflowNodeOutput>(status);
  }
}
Result<WorkflowNodeOutput> reformat_canvas(
    WorkflowDocument& document, WorkflowInput source, WorkflowInput border,
    WorkflowInput invalid_fill, const ReformatOptions& options,
    std::optional<JacobianInputs> jacobian) {
  try {
    const auto key = sampler_key(options.sampler, true);
    const bool ewa = options.sampler.member == "GEO-15C";
    if (ewa != jacobian.has_value())
      invalid("reformat requires Jacobian inputs exactly for GEO-15C");
    if (options.mode != "fit" && options.mode != "fill" &&
        options.mode != "stretch")
      invalid("reformat mode requires fit, fill or stretch");
    auto parameters = map_parameters(options.source_frame,
                                     options.target_canvas, options.map_dtype);
    parameters["mode"] = options.mode;
    parameters["align_x"] = options.align_x;
    parameters["align_y"] = options.align_y;
    std::vector<WorkflowInput> references{source, border, invalid_fill};
    if (jacobian) {
      references.push_back(jacobian->jacobian);
      references.push_back(jacobian->valid);
    }
    const auto ids = plugin_internal::generation::take(
        numeric::available_workflow_node_ids(document, 2, references));
    auto staged = document;
    staged.nodes.push_back(
        {ids[0], "transform.make_reformat_map", {}, parameters});
    const WorkflowNodeOutput map{ids[0], "value"};
    std::vector<WorkflowInput> inputs{source, map, map};
    if (jacobian) {
      inputs.push_back(jacobian->jacobian);
      inputs.push_back(jacobian->valid);
    }
    inputs.push_back(border);
    inputs.push_back(invalid_fill);
    auto sampling = options.sampler.parameters;
    sampling["source_frame"] = encode_canvas(options.source_frame);
    staged.nodes.push_back({ids[1], key, std::move(inputs), sampling});
    Result<WorkflowNodeOutput> result(WorkflowNodeOutput{ids[1], "value"});
    document = std::move(staged);
    return result;
  } catch (const Status& status) {
    return Result<WorkflowNodeOutput>(status);
  }
}
}  // namespace ps::transform
