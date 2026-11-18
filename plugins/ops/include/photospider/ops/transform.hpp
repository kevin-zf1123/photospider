// Copyright 2026 Photospider Authors
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>

#include "photospider/compiler/workflow_document.hpp"
#include "photospider/ops/export.hpp"

namespace ps::transform {
/** @brief Explicit pixel-boundary frame for GEO operations.
 * origin is x,y; extent is width,height and both extents are positive.
 * pixel_aspect is finite positive pixel width/height. Numeric domains follow
 * the unchecked GEO contract. Frames are caller-owned static values.
 */
struct Canvas final {
  std::array<std::int64_t, 2> origin{};
  std::array<std::int64_t, 2> extent{};
  double pixel_aspect = 1;
};
/** @brief Encode a Canvas into the scalar WorkflowDocument parameter format.
 * source_frame/target_canvas are String records "ox,oy,width,height,aspect".
 * The parser also accepts four fields, defaulting aspect to 1. Integers retain
 * all Int64 bits. The encoding is locale independent and round trips Float64.
 * This pure function retains no references; allocation may throw bad_alloc.
 * Schema validation occurs when compiling the workflow.
 */
PHOTOSPIDER_OPS_API std::string encode_canvas(const Canvas& canvas);
/** @brief Encode global left,top,right,bottom for crop's bounds parameter.
 * Returns a comma-separated Int64 String without rebasing coordinates.
 * Thread-safe; allocation may throw bad_alloc. Positive extent and containment
 * are established by the crop's structural preparation.
 */
PHOTOSPIDER_OPS_API std::string encode_bounds(
    const std::array<std::int64_t, 4>& bounds);
/** @brief Encode the optional x,y output_origin parameter for permutations.
 * Thread-safe, retains no references, and may throw bad_alloc.
 */
PHOTOSPIDER_OPS_API std::string encode_origin(
    const std::array<std::int64_t, 2>& origin);

/** @brief Explicit GEO sampler selection for authoring expansion.
 * member is GEO-06A, GEO-06B, or (reformat only) GEO-15C.
 * parameters requires String boundary_x/boundary_y. GEO-06B also requires
 * String kernel; optional String cubic_parameters is "a" for keys_a or "B,C"
 * for mitchell_bc. GEO-15C optionally accepts Float64 max_anisotropy (8).
 * Other fields are rejected. Values are raw independent channels.
 */
struct SamplerOptions final {
  std::string member;
  std::map<std::string, ParameterValue> parameters;
};
/** @brief GEO-04C authoring controls. direction is forward or inverse.
 * map_dtype is Float32 or Float64; frames are explicit. Source, border and
 * invalid_fill share D7 for nearest or Float32/64 for filtered sampling.
 */
struct WarpAffineOptions final {
  Canvas source_frame, target_canvas;
  ElementType map_dtype = ElementType::Float64;
  std::string direction;
  SamplerOptions sampler;
};
/** @brief GEO-01C aspect-aware fit/fill/stretch controls.
 * mode is fit, fill or stretch. Alignment values are finite in [0,1].
 * map_dtype is Float32 or Float64. Fit margins select invalid_fill.
 */
struct ReformatOptions final {
  Canvas source_frame, target_canvas;
  ElementType map_dtype = ElementType::Float64;
  std::string mode;
  double align_x = .5, align_y = .5;
  SamplerOptions sampler;
};
/** @brief Explicit runtime EWA Jacobian and matching UInt8 validity inputs.
 * jacobian is Float32/64[Ho,Wo,2,2], source rows and target columns;
 * valid is UInt8[Ho,Wo]. Each reference binds a single Tensor Result.
 */
struct JacobianInputs final {
  WorkflowInput jacobian, valid;
};

/** @brief Append GEO-04A followed by the selected GEO-06 raw sampler.
 * Source selects the values Tensor member of its Result. Matrix, border and
 * invalid_fill each bind a single Tensor Result.
 * The returned value Result contains values[Ho,Wo,C], valid[Ho,Wo] and
 * in_bounds[Ho,Wo]. The intermediate map Result contains map and valid.
 * Raw samplers' map and map_valid ports explicitly select the map and valid
 * Tensor members, respectively; both ports may bind the same map Result.
 *
 * Expansion is transactional. Invalid enums, parameter keys/types, or graph
 * IDs return InvalidArgument/TypeMismatch; allocation may throw bad_alloc.
 * Tensor dtype/shape checks occur at compilation. Execution propagates
 * cancellation/resource failures and reports ArithmeticOverflow for geometric
 * overflow. Returned graph references retain no payload or caller references.
 * Independent documents are thread-safe; serialize edits to one document.
 * GEO-04C has no independent operation key.
 */
PHOTOSPIDER_OPS_API Result<WorkflowNodeOutput> warp_affine(
    WorkflowDocument& document, WorkflowInput source, WorkflowInput matrix,
    WorkflowInput border, WorkflowInput invalid_fill,
    const WarpAffineOptions& options);
/** @brief Append an aspect-aware map stage followed by a raw sampler.
 * The map stage is transform.make_reformat_map; its static fields are
 * source_frame,target_canvas,mode,map_dtype,align_x,align_y. Invalid fit map
 * coordinates are positive zero. Supply jacobian exactly when GEO-15C is
 * selected; its runtime values determine the footprint.
 * Input/output ownership, member binding, errors and transactional/threading
 * rules match warp_affine. There is no independent GEO-01C operation key.
 */
PHOTOSPIDER_OPS_API Result<WorkflowNodeOutput> reformat_canvas(
    WorkflowDocument& document, WorkflowInput source, WorkflowInput border,
    WorkflowInput invalid_fill, const ReformatOptions& options,
    std::optional<JacobianInputs> jacobian = {});
}  // namespace ps::transform
