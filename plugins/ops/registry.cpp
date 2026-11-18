#include "common/registry.hpp"

#include <memory>
#include <stdexcept>

#include "photospider/ops/numeric/diagnostics.hpp"
#include "photospider/ops/registry.hpp"

namespace ps::plugin_internal {
Status register_builtin_operations(OperationRegistry* registry) {
  auto diagnostics = register_numeric_diagnostics(*registry);
  if (!diagnostics.ok()) {
    return diagnostics;
  }
  for (const auto function : {register_keying_point,
                              register_keying_spatial,
                              register_keying_matting,
                              register_nonseparable,
                              register_coverage,
                              register_blend,
                              register_blend_composite,
                              register_grade_exposure,
                              register_grade_affine,
                              register_grade_contrast,
                              register_grade_levels,
                              register_grade_curves,
                              register_grade_gradient_map,
                              register_grade_gradient_channels,
                              register_grade_native_coordinates,
                              register_grade_finishing,
                              register_grade_threshold,
                              register_grade_channel_mixer,
                              register_grade_color_balance,
                              register_grade_invert,
                              register_grade_tonal_zones,
                              register_grade_local,
                              register_grade_feature_curves,
                              register_grade_chromatic,
                              register_grade_auto_adjust,
                              register_grade_histogram,
                              register_grade_vignette_cdl,
                              register_grade_warper,
                              register_grade_dither,
                              register_grade_halftone,
                              register_vector_lut,
                              register_fast_curves,
                              register_fast_sampling,
                              register_filters,
                              register_frequency,
                              register_restoration,
                              register_restoration_nlm,
                              register_restoration_wavelet,
                              register_restoration_bm3d,
                              register_restoration_tv,
                              register_mask_color,
                              register_mask_statistics,
                              register_mask_pointwise,
                              register_mask_morphology,
                              register_mask_restricted,
                              register_mask_distance_fields,
                              register_mask_flood,
                              register_mask_distance_transform,
                              register_mask_offset,
                              register_mask_polygon_offset,
                              register_mask_gaussian,
                              register_mask_components,
                              register_mask_cleanup,
                              register_mask_thinning,
                              register_mask_reconstruction,
                              register_mask_maximal_balls,
                              register_mask_gaps,
                              register_paths,
                              register_path_evaluation,
                              register_polygon_area,
                              register_noise,
                              register_spatial_noise,
                              register_rank_noise,
                              register_distribution_noise,
                              register_temporal_noise,
                              register_grain_noise,
                              register_perlin_gpu,
                              register_generation,
                              register_gradients,
                              register_mesh_generation,
                              register_point_generation,
                              register_two_circle_radial,
                              register_path_basic_edit,
                              register_path_boolean,
                              register_path_flatten,
                              register_path_width,
                              register_path_centerline_distance,
                              register_path_length,
                              register_path_arc_sampling,
                              register_path_stroke,
                              register_path_refit,
                              register_path_trim,
                              register_fractals,
                              register_ocio_color,
                              register_icc_color,
                              register_gamut_tone,
                              register_alpha_operations,
                              register_numeric_conversion,
                              register_transfer_operations,
                              register_rgb_basis,
                              register_model_conversions,
                              register_channel_assembly,
                              register_channel_literal_like,
                              register_channel_extraction,
                              register_numeric_ranges,
                              register_numeric_interpolation,
                              register_numeric_layouts,
                              register_numeric_indexing,
                              register_numeric_reductions,
                              register_numeric_scans,
                              register_numeric_matrix,
                              register_numeric_calculus,
                              register_numeric_unary,
                              register_numeric_binary,
                              register_numeric_expression,
                              register_color_ramps,
                              register_curve_interpolation,
                              register_curve_inverse,
                              register_uniform_lowpass,
                              register_nonuniform_lowpass,
                              register_bezier_function,
                              register_parametric_bezier,
                              register_lut1d_application,
                              register_lut3d_application,
                              register_log_shapers,
                              register_lut3d_bake_geometry,
                              register_lut3d_bake_results,
                              register_numeric_ordering,
                              register_numeric_comparisons,
                              register_numeric_arrays,
                              register_numeric_sequences,
                              register_numeric_add,
                              register_numeric_subtract,
                              register_numeric_multiply,
                              register_numeric_divide,
                              register_numeric_clamp,
                              register_numeric_mean,
                              register_numeric_ordered_scan,
                              register_numeric_variance,
                              register_numeric_sample_expression,
                              register_lut_apply_1d,
                              register_stmap,
                              register_transform_canvas,
                              register_transform_resize,
                              register_transform_affine,
                              register_transform_sampling,
                              register_curve_sample_linear,
                              register_curve_sample_monotone,
                              register_field_apply_lut_1d,
                              register_numeric_minimum,
                              register_numeric_maximum,
                              register_numeric_abs,
                              register_field_smoothstep,
                              register_core_constant,
                              register_core_identity,
                              register_math_add}) {
    auto status = function(registry);
    if (!status.ok()) {
      return status;
    }
  }
  return Status::success();
}
}  // namespace ps::plugin_internal

namespace ps {
/**
 * @brief Implements the maintained frozen built-in operation set.
 * @copydetails make_default_operation_registry
 */
std::shared_ptr<OperationRegistry> make_runtime_operation_registry(
    bool freeze) {
  auto registry = std::make_shared<OperationRegistry>();
  const auto status =
      plugin_internal::register_builtin_operations(registry.get());
  if (!status.ok()) {
    throw std::logic_error(status.message);
  }
  if (freeze) {
    registry->freeze();
  }
  return registry;
}

}  // namespace ps
