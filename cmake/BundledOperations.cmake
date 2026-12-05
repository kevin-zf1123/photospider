option(PHOTOSPIDER_ENABLE_ACCELERATE "Enable Apple Accelerate matrix candidates" ${APPLE})
if(APPLE AND PHOTOSPIDER_ENABLE_ACCELERATE)
  find_library(PHOTOSPIDER_ACCELERATE_FRAMEWORK Accelerate REQUIRED)
endif()

option(PHOTOSPIDER_ENABLE_MATRIX_SME "Build the optional Apple SME FP64 matrix candidate" OFF)
set(PHOTOSPIDER_MATRIX_BACKEND "ACCELERATE" CACHE STRING "Apple Float32 matrix candidate: SCALAR, ACCELERATE, SME")
set_property(CACHE PHOTOSPIDER_MATRIX_BACKEND PROPERTY STRINGS SCALAR ACCELERATE SME)
if(NOT PHOTOSPIDER_MATRIX_BACKEND MATCHES "^(SCALAR|ACCELERATE|SME)$")
  message(FATAL_ERROR "Unknown PHOTOSPIDER_MATRIX_BACKEND")
endif()
if(PHOTOSPIDER_MATRIX_BACKEND STREQUAL "SME" AND NOT PHOTOSPIDER_ENABLE_MATRIX_SME)
  message(FATAL_ERROR "SME matrix backend requires PHOTOSPIDER_ENABLE_MATRIX_SME=ON")
endif()
if(PHOTOSPIDER_ENABLE_MATRIX_SME)
  if(NOT APPLE OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    message(FATAL_ERROR "SME matrix candidate requires an Apple arm64 build")
  endif()
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-march=armv8-a+sme+sme-f64f64" PHOTOSPIDER_COMPILER_HAS_SME_F64)
  if(NOT PHOTOSPIDER_COMPILER_HAS_SME_F64)
    message(FATAL_ERROR "Compiler does not support SME FP64 ACLE")
  endif()
endif()


option(PHOTOSPIDER_TRANSFER_FAST_MATH "Enable certified FMT-09 SIMD interval filter" ON)
option(PHOTOSPIDER_TRANSFER_COMPACT_MATH "Enable FMT-09 compact strict enclosure tier" ON)
option(PHOTOSPIDER_TRANSFER_GAMMA2_SIMD "Enable FMT-09 exact arithmetic and bit-classification SIMD" ON)
# FMT-10 algorithm controls are private implementation choices, not semantics.
set(PHOTOSPIDER_FMT10_ALGORITHM "CERTIFIED" CACHE STRING "FMT-10: CERTIFIED or EXACT")
set_property(CACHE PHOTOSPIDER_FMT10_ALGORITHM PROPERTY STRINGS CERTIFIED EXACT)
if(NOT PHOTOSPIDER_FMT10_ALGORITHM MATCHES "^(CERTIFIED|EXACT)$")
  message(FATAL_ERROR "Unknown PHOTOSPIDER_FMT10_ALGORITHM")
endif()
option(PHOTOSPIDER_FMT10_SIMD "FMT-10 AVX2/Apple NEON certified candidates" ON)
if(PHOTOSPIDER_FMT10_ALGORITHM STREQUAL "EXACT")
  set_property(SOURCE plugins/ops/02-format-color/rgb_basis.cpp
    plugins/ops/02-format-color/rgb_basis_math.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS PHOTOSPIDER_FMT10_EXACT_ONLY)
endif()
if(NOT PHOTOSPIDER_FMT10_SIMD)
  set_property(SOURCE plugins/ops/02-format-color/rgb_basis.cpp
    plugins/ops/02-format-color/rgb_basis_math.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS PHOTOSPIDER_FMT10_NO_SIMD)
endif()

set(PHOTOSPIDER_OPERATION_SOURCES
  plugins/ops/09-composite/keying_point.cpp
  plugins/ops/09-composite/keying_spatial.cpp
  plugins/ops/09-composite/keying_matting.cpp
  plugins/ops/09-composite/nonseparable.cpp
  plugins/ops/09-composite/coverage.cpp
  plugins/ops/09-composite/blend.cpp
  plugins/ops/09-composite/blend_composite.cpp
  plugins/ops/07-grade/exposure.cpp
  plugins/ops/07-grade/affine.cpp
  plugins/ops/07-grade/contrast.cpp
  plugins/ops/07-grade/levels.cpp
  plugins/ops/07-grade/curves.cpp
  plugins/ops/07-grade/gradient_map.cpp
  plugins/ops/07-grade/gradient_channels.cpp
  plugins/ops/07-grade/gradient_channels_combined.cpp
  plugins/ops/07-grade/native_coordinates.cpp
  plugins/ops/07-grade/finishing.cpp
  plugins/ops/07-grade/threshold.cpp
  plugins/ops/07-grade/channel_mixer.cpp
  plugins/ops/07-grade/color_balance.cpp
  plugins/ops/07-grade/invert.cpp
  plugins/ops/07-grade/tonal_zones.cpp
  plugins/ops/07-grade/local_grade.cpp
  plugins/ops/07-grade/feature_curves.cpp
  plugins/ops/07-grade/chromatic.cpp
  plugins/ops/07-grade/auto_adjust.cpp
  plugins/ops/07-grade/histogram.cpp
  plugins/ops/07-grade/vignette_cdl.cpp
  plugins/ops/07-grade/warper.cpp
  plugins/ops/07-grade/dither.cpp
  plugins/ops/07-grade/halftone.cpp
  plugins/ops/01-numeric/vector_lut.cpp
  plugins/ops/01-numeric/fast_curves.cpp
  plugins/ops/01-numeric/fast_sampling.cpp
  plugins/ops/05-filter/restoration_noise.cpp
  plugins/ops/05-filter/restoration_nlm.cpp
  plugins/ops/05-filter/restoration_wavelet.cpp
  plugins/ops/05-filter/restoration_bm3d.cpp
  plugins/ops/05-filter/restoration_tv.cpp
  plugins/ops/05-filter/frequency_convolution.cpp
  plugins/ops/05-filter/frequency_dct.cpp
  plugins/ops/05-filter/frequency_wavelet.cpp
  plugins/ops/05-filter/frequency_wavelet_directory.cpp
  plugins/ops/05-filter/frequency_native_authoring.cpp
  plugins/ops/05-filter/frequency_operations.cpp
  plugins/ops/05-filter/frequency_authoring.cpp
  plugins/ops/05-filter/frequency_local.cpp
  plugins/ops/05-filter/frequency_transform.cpp
  plugins/ops/05-filter/smaa.cpp
  plugins/ops/05-filter/effect_operations.cpp
  plugins/ops/05-filter/effect_math.cpp
  plugins/ops/05-filter/effects.cpp
  plugins/ops/05-filter/local_laplacian.cpp
  plugins/ops/05-filter/geometry.cpp
  plugins/ops/05-filter/local_operations.cpp
  plugins/ops/05-filter/rank.cpp
  plugins/ops/05-filter/bilateral.cpp
  plugins/ops/05-filter/guided.cpp
  plugins/ops/05-filter/gabor.cpp
  plugins/ops/05-filter/edges.cpp
  plugins/ops/05-filter/pyramid.cpp
  plugins/ops/05-filter/bands.cpp
  plugins/ops/05-filter/authoring.cpp
  plugins/ops/05-filter/pyramid_authoring.cpp
  plugins/ops/05-filter/operations.cpp
  plugins/ops/05-filter/gaussian.cpp
  plugins/ops/05-filter/gaussian_fast.cpp
  plugins/ops/05-filter/evaluate.cpp
  plugins/ops/05-filter/field_operations.cpp
  plugins/ops/05-filter/field_stencils.cpp
  plugins/ops/05-filter/field_pointwise.cpp
  plugins/ops/05-filter/field_composite.cpp
  plugins/ops/04-mask-morphology/common.cpp
  plugins/ops/04-mask-morphology/color.cpp
  plugins/ops/04-mask-morphology/color_math.cpp
  plugins/ops/04-mask-morphology/color_statistics.cpp
  plugins/ops/04-mask-morphology/pointwise.cpp
  plugins/ops/04-mask-morphology/morphology.cpp
  plugins/ops/04-mask-morphology/restricted_mean.cpp
  plugins/ops/04-mask-morphology/distance_fields.cpp
  plugins/ops/04-mask-morphology/flood.cpp
  plugins/ops/04-mask-morphology/distance_transform.cpp
  plugins/ops/04-mask-morphology/offset.cpp
  plugins/ops/04-mask-morphology/polygon_offset.cpp
  plugins/ops/04-mask-morphology/gaussian.cpp
  plugins/ops/04-mask-morphology/components.cpp
  plugins/ops/04-mask-morphology/cleanup.cpp
  plugins/ops/04-mask-morphology/thinning.cpp
  plugins/ops/04-mask-morphology/reconstruction.cpp
  plugins/ops/04-mask-morphology/maximal_balls.cpp
  plugins/ops/04-mask-morphology/gaps.cpp
  plugins/ops/04-mask-morphology/gap_authoring.cpp
  plugins/ops/03-generation/paths.cpp
  plugins/ops/03-generation/path_math.cpp
  plugins/ops/03-generation/path_evaluation.cpp
  plugins/ops/03-generation/polygon.cpp
  plugins/ops/03-generation/noise.cpp
  plugins/ops/03-generation/noise_spatial.cpp
  plugins/ops/03-generation/noise_rank.cpp
  plugins/ops/03-generation/noise_distribution.cpp
  plugins/ops/03-generation/noise_temporal.cpp
  plugins/ops/03-generation/noise_grain.cpp
  plugins/ops/03-generation/perlin_gpu.cpp
  plugins/ops/03-generation/runtime.cpp
  plugins/ops/03-generation/math.cpp
  plugins/ops/03-generation/generators.cpp
  plugins/ops/03-generation/gradients.cpp
  plugins/ops/03-generation/mesh.cpp
  plugins/ops/03-generation/points.cpp
  plugins/ops/03-generation/radial_two_circle.cpp
  plugins/ops/03-generation/path_edit_basic.cpp
  plugins/ops/03-generation/polygon_arrangement.cpp
  plugins/ops/03-generation/path_boolean.cpp
  plugins/ops/03-generation/path_flatten.cpp
  plugins/ops/03-generation/path_width.cpp
  plugins/ops/03-generation/path_distance.cpp
  plugins/ops/03-generation/path_length.cpp
  plugins/ops/03-generation/path_arc_sampling.cpp
  plugins/ops/03-generation/circular_arrangement.cpp
  plugins/ops/03-generation/path_stroke.cpp
  plugins/ops/03-generation/path_refit.cpp
  plugins/ops/03-generation/path_trim.cpp
  plugins/ops/03-generation/fractals.cpp
  plugins/ops/03-generation/geometry.cpp
  plugins/ops/01-numeric/expression.cpp
  plugins/ops/01-numeric/expression_metadata.cpp
  plugins/ops/02-format-color/alpha_authoring.cpp
  plugins/ops/02-format-color/alpha_operations.cpp
  plugins/ops/02-format-color/numeric_conversion.cpp
  plugins/ops/02-format-color/icc_operations.cpp
  plugins/ops/02-format-color/ocio_operations.cpp
  plugins/ops/02-format-color/external_authoring.cpp
  plugins/ops/02-format-color/gamut_tone.cpp
  plugins/ops/02-format-color/view_authoring.cpp
  plugins/ops/02-format-color/model_conversion.cpp
  plugins/ops/02-format-color/model_math.cpp
  plugins/ops/02-format-color/model_simd.cpp
  plugins/ops/02-format-color/rgb_basis.cpp
  plugins/ops/02-format-color/rgb_basis_math.cpp
  plugins/ops/02-format-color/transfer.cpp
  plugins/ops/02-format-color/channel_assembly.cpp
  plugins/ops/02-format-color/channel_literal_like.cpp
  plugins/ops/02-format-color/channel_extraction.cpp
  plugins/ops/01-numeric/core_constant.cpp
  plugins/ops/01-numeric/core_identity.cpp
  plugins/ops/01-numeric/curve_sample_linear.cpp
  plugins/ops/01-numeric/curve_sample_monotone.cpp
  plugins/ops/01-numeric/field_apply_lut_1d.cpp
  plugins/ops/01-numeric/field_smoothstep.cpp
  plugins/ops/01-numeric/lut_apply_1d.cpp
  plugins/ops/01-numeric/math_add.cpp
  plugins/ops/01-numeric/numeric_abs.cpp
  plugins/ops/01-numeric/numeric_add.cpp
  plugins/ops/01-numeric/numeric_clamp.cpp
  plugins/ops/01-numeric/numeric_divide.cpp
  plugins/ops/01-numeric/numeric_maximum.cpp
  plugins/ops/01-numeric/numeric_mean.cpp
  plugins/ops/01-numeric/numeric_ordered_scan.cpp
  plugins/ops/01-numeric/numeric_minimum.cpp
  plugins/ops/01-numeric/numeric_multiply.cpp
  plugins/ops/01-numeric/numeric_sample_expression.cpp
  plugins/ops/01-numeric/numeric_interpolation.cpp
  plugins/ops/01-numeric/numeric_layouts.cpp
  plugins/ops/01-numeric/numeric_indexing.cpp
  plugins/ops/01-numeric/lut1d_application.cpp
  plugins/ops/01-numeric/lut3d_application.cpp
  plugins/ops/01-numeric/log_shaper.cpp
  plugins/ops/01-numeric/lut3d_bake_geometry.cpp
  plugins/ops/01-numeric/lut3d_bake_results.cpp
  plugins/ops/01-numeric/parametric_bezier.cpp
  plugins/ops/01-numeric/bezier_function.cpp
  plugins/ops/01-numeric/color_ramps.cpp
  plugins/ops/01-numeric/curve_interpolation.cpp
  plugins/ops/01-numeric/curve_inverse.cpp
  plugins/ops/01-numeric/lowpass_uniform.cpp
  plugins/ops/01-numeric/lowpass_nonuniform.cpp
  plugins/ops/01-numeric/numeric_expression.cpp
  plugins/ops/01-numeric/numeric_binary.cpp
  plugins/ops/01-numeric/numeric_unary.cpp
  plugins/ops/01-numeric/numeric_calculus.cpp
  plugins/ops/01-numeric/numeric_matrix.cpp
  plugins/ops/01-numeric/accelerated_matrix_apple.cpp
  plugins/ops/01-numeric/numeric_scans.cpp
  plugins/ops/01-numeric/numeric_reductions.cpp
  plugins/ops/01-numeric/numeric_ordering.cpp
  plugins/ops/01-numeric/numeric_ranges.cpp
  plugins/ops/01-numeric/numeric_comparisons.cpp
  plugins/ops/01-numeric/comparison_profiles.cpp
  plugins/ops/01-numeric/numeric_arrays.cpp
  plugins/ops/01-numeric/array_profiles.cpp
  plugins/ops/01-numeric/numeric_sequences.cpp
  plugins/ops/01-numeric/sequence_profiles.cpp
  plugins/ops/01-numeric/numeric_subtract.cpp
  plugins/ops/01-numeric/numeric_variance.cpp
  plugins/ops/08-transform/stmap.cpp
  plugins/ops/08-transform/common.cpp
  plugins/ops/08-transform/canvas.cpp
  plugins/ops/08-transform/resize.cpp
  plugins/ops/08-transform/affine.cpp
  plugins/ops/08-transform/sampling.cpp
  plugins/ops/08-transform/authoring.cpp
)



# Keep optional ISA flags/definitions local; all other kernel code retains the
# ordinary host target and can perform runtime admission without SME opcodes.
set_property(SOURCE plugins/ops/01-numeric/numeric_matrix.cpp APPEND PROPERTY
  COMPILE_DEFINITIONS "PHOTOSPIDER_MATRIX_BACKEND_${PHOTOSPIDER_MATRIX_BACKEND}=1")
if(APPLE AND PHOTOSPIDER_ENABLE_ACCELERATE)
  set_property(SOURCE
    plugins/ops/01-numeric/accelerated_matrix_apple.cpp
    plugins/ops/05-filter/gaussian_fast.cpp
    plugins/ops/07-grade/invert.cpp
    APPEND PROPERTY COMPILE_DEFINITIONS PHOTOSPIDER_HAS_ACCELERATE=1)
endif()
if(PHOTOSPIDER_ENABLE_MATRIX_SME)
  list(APPEND PHOTOSPIDER_OPERATION_SOURCES plugins/ops/01-numeric/accelerated_matrix_sme.cpp)
  set_source_files_properties(plugins/ops/01-numeric/accelerated_matrix_sme.cpp PROPERTIES
    COMPILE_OPTIONS "-march=armv8-a+sme+sme-f64f64;-fno-fast-math;-frounding-math;-ffp-contract=off")
  set_property(SOURCE plugins/ops/01-numeric/accelerated_matrix_apple.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS PHOTOSPIDER_HAS_MATRIX_SME=1)
endif()
set(_numeric_conversion_sme_default OFF)
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
  set(_numeric_conversion_sme_default ON)
endif()
option(PHOTOSPIDER_ENABLE_NUMERIC_CONVERSION_SME "Enable runtime-dispatched SME numeric conversion tiles" ${_numeric_conversion_sme_default})
if(PHOTOSPIDER_ENABLE_NUMERIC_CONVERSION_SME)
  if(NOT APPLE OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    message(FATAL_ERROR "Numeric conversion SME requires Apple arm64")
  endif()
  include(CheckCXXCompilerFlag)
  include(CheckCXXSourceCompiles)
  set(_conversion_required_flags "${CMAKE_REQUIRED_FLAGS}")
  set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -march=armv8-a+sme+sme-f64f64")
  check_cxx_source_compiles("#include <arm_sme.h>
__arm_locally_streaming unsigned probe() { return svcntb(); }
int main() { return 0; }" PHOTOSPIDER_COMPILER_HAS_CONVERSION_SME_ACLE)
  set(CMAKE_REQUIRED_FLAGS "${_conversion_required_flags}")
  if(PHOTOSPIDER_COMPILER_HAS_CONVERSION_SME_ACLE)
    list(APPEND PHOTOSPIDER_OPERATION_SOURCES plugins/ops/02-format-color/numeric_conversion_sme.cpp)
    set_source_files_properties(plugins/ops/02-format-color/numeric_conversion_sme.cpp PROPERTIES
      COMPILE_OPTIONS "-march=armv8-a+sme+sme-f64f64;-fno-fast-math;-frounding-math;-ffp-contract=off")
    set_property(SOURCE plugins/ops/02-format-color/numeric_conversion.cpp APPEND PROPERTY
      COMPILE_DEFINITIONS PHOTOSPIDER_HAS_CONVERSION_SME=1)
  else()
    message(STATUS "Compiler lacks SME support; numeric conversion retains NEON")
  endif()
endif()
set(_bln_sme_default OFF)
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
  set(_bln_sme_default ON)
endif()
option(PHOTOSPIDER_ENABLE_BLEND_SME "Enable runtime-dispatched SME blend spans" ${_bln_sme_default})
if(PHOTOSPIDER_ENABLE_BLEND_SME)
  if(NOT APPLE OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    message(FATAL_ERROR "Blend SME requires Apple arm64")
  endif()
  include(CheckCXXSourceCompiles)
  set(_bln_required_flags "${CMAKE_REQUIRED_FLAGS}")
  set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -march=armv8-a+sme")
  check_cxx_source_compiles("#include <arm_sme.h>
__arm_locally_streaming unsigned probe(float* p) {
  const auto pg = svptrue_b32();
  const auto v = svld1_f32(pg, p);
  svst1_f32(pg, p, svdiv_f32_x(pg, v, v));
  return svcntb();
}
int main() { return 0; }" PHOTOSPIDER_COMPILER_HAS_BLEND_SME_ACLE)
  set(CMAKE_REQUIRED_FLAGS "${_bln_required_flags} -march=armv8-a+sme+sme-f64f64")
  check_cxx_source_compiles("#include <arm_sme.h>
__arm_locally_streaming void probe64(double* p) {
  const auto pg=svptrue_b64();
  svst1_f64(pg,p,svabs_f64_x(pg,svsub_f64_x(pg,svld1_f64(pg,p),svld1_f64(pg,p))));
}
int main() { return 0; }" PHOTOSPIDER_COMPILER_HAS_BLEND_SME_F64)
  set(CMAKE_REQUIRED_FLAGS "${_bln_required_flags}")
  if(PHOTOSPIDER_COMPILER_HAS_BLEND_SME_ACLE)
    list(APPEND PHOTOSPIDER_OPERATION_SOURCES
      plugins/ops/09-composite/blend_sme.cpp
      plugins/ops/09-composite/nonseparable_sme.cpp)
    set_source_files_properties(plugins/ops/09-composite/nonseparable_sme.cpp PROPERTIES
      COMPILE_OPTIONS "-march=armv8-a+sme;-fno-fast-math;-frounding-math;-ffp-contract=off")
    set_property(SOURCE plugins/ops/09-composite/nonseparable.cpp
      plugins/ops/09-composite/nonseparable_sme.cpp APPEND PROPERTY
      COMPILE_DEFINITIONS PHOTOSPIDER_HAS_NBL_SME=1)
    set_source_files_properties(plugins/ops/09-composite/blend_sme.cpp PROPERTIES
      COMPILE_OPTIONS "-march=armv8-a+sme;-fno-fast-math;-frounding-math;-ffp-contract=off")
    set_property(SOURCE plugins/ops/09-composite/blend.cpp
      plugins/ops/09-composite/blend_composite.cpp
      plugins/ops/09-composite/blend_sme.cpp APPEND PROPERTY
      COMPILE_DEFINITIONS PHOTOSPIDER_HAS_BLEND_SME=1)
    if(PHOTOSPIDER_COMPILER_HAS_BLEND_SME_F64)
      set_property(SOURCE plugins/ops/09-composite/blend_sme.cpp APPEND PROPERTY
        COMPILE_OPTIONS "-march=armv8-a+sme+sme-f64f64")
      set_property(SOURCE plugins/ops/09-composite/blend.cpp
        plugins/ops/09-composite/blend_composite.cpp
        plugins/ops/09-composite/blend_sme.cpp APPEND PROPERTY
        COMPILE_DEFINITIONS PHOTOSPIDER_HAS_BLEND_SME_F64=1)
    endif()
  else()
    message(STATUS "Compiler lacks SME support; blend spans retain NEON")
  endif()
endif()

set(_frq_sme_default OFF)
if(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
  set(_frq_sme_default ON)
endif()
option(PHOTOSPIDER_ENABLE_FRQ_SME "Enable runtime-dispatched SME frequency wavelets" ${_frq_sme_default})
if(PHOTOSPIDER_ENABLE_FRQ_SME)
  if(NOT APPLE OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    message(FATAL_ERROR "Frequency SME requires Apple arm64")
  endif()
  include(CheckCXXSourceCompiles)
  set(_frq_required_flags "${CMAKE_REQUIRED_FLAGS}")
  set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} -march=armv8-a+sme+sme-f64f64")
  check_cxx_source_compiles("#include <arm_sme.h>
__arm_locally_streaming unsigned probe(double* p) {
  const auto pg = svptrue_b64();
  const auto v = svld1_f64(pg, p);
  svst1_f64(pg, p, svadd_f64_x(pg, v, v));
  return svcntb();
}
int main() { return 0; }" PHOTOSPIDER_COMPILER_HAS_FRQ_SME_ACLE)
  set(CMAKE_REQUIRED_FLAGS "${_frq_required_flags}")
  if(PHOTOSPIDER_COMPILER_HAS_FRQ_SME_ACLE)
    list(APPEND PHOTOSPIDER_OPERATION_SOURCES plugins/ops/05-filter/frequency_wavelet_sme.cpp)
    set_source_files_properties(plugins/ops/05-filter/frequency_wavelet_sme.cpp PROPERTIES
      COMPILE_OPTIONS "-march=armv8-a+sme+sme-f64f64;-fno-fast-math;-frounding-math;-ffp-contract=off")
    set_property(SOURCE plugins/ops/05-filter/frequency_wavelet.cpp APPEND PROPERTY
      COMPILE_DEFINITIONS PHOTOSPIDER_HAS_FRQ_SME=1)
  else()
    message(STATUS "Compiler lacks SME support; frequency wavelets retain NEON")
  endif()
endif()

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  list(APPEND PHOTOSPIDER_OPERATION_SOURCES
    plugins/ops/01-numeric/fast_compute_avx2.cpp
    plugins/ops/09-composite/coverage_avx2.cpp
    plugins/ops/09-composite/nonseparable_avx2.cpp)
  set_property(SOURCE plugins/ops/09-composite/nonseparable_avx2.cpp APPEND PROPERTY
    COMPILE_OPTIONS "-mavx2")
  set_property(SOURCE plugins/ops/09-composite/coverage_avx2.cpp APPEND PROPERTY
    COMPILE_OPTIONS "-mavx2")
  set_property(SOURCE plugins/ops/01-numeric/fast_compute_avx2.cpp APPEND PROPERTY
    COMPILE_OPTIONS "-mavx2" "-mfma")
endif()

set_property(SOURCE ${PHOTOSPIDER_OPERATION_SOURCES} APPEND PROPERTY
  COMPILE_OPTIONS "-fno-fast-math" "-frounding-math" "-ffp-contract=off")
# The native Gaussian callback establishes round-to-nearest on entry.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set_property(SOURCE plugins/ops/05-filter/gaussian_fast.cpp APPEND PROPERTY
    COMPILE_OPTIONS -O3 -fno-math-errno -fno-rounding-math)
endif()
# KEY evaluates the native COM equations; copies and discrete choices retain
# IEEE semantics. These options apply only to the KEY operation sources.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set_property(SOURCE
    plugins/ops/09-composite/keying_point.cpp
    plugins/ops/09-composite/keying_spatial.cpp
    plugins/ops/09-composite/keying_matting.cpp
    APPEND PROPERTY COMPILE_OPTIONS -O3 -fno-math-errno -fno-rounding-math)
endif()


include(${CMAKE_CURRENT_LIST_DIR}/NumericMath.cmake)


add_library(photospider_ops_headers INTERFACE)
add_library(Photospider::ops_headers ALIAS photospider_ops_headers)
set_target_properties(photospider_ops_headers PROPERTIES EXPORT_NAME ops_headers)
target_compile_features(photospider_ops_headers INTERFACE cxx_std_17)
target_include_directories(
  photospider_ops_headers
  INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/plugins/ops/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)


add_library(photospider_ops_runtime
  ${PHOTOSPIDER_OPERATION_SOURCES}
  plugins/ops/registry.cpp
  $<TARGET_OBJECTS:photospider_numeric_math>)
add_library(Photospider::ops_runtime ALIAS photospider_ops_runtime)
set_target_properties(photospider_ops_runtime PROPERTIES
  EXPORT_NAME ops_runtime CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
  VERSION ${PROJECT_VERSION} SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}")
target_compile_features(photospider_ops_runtime PUBLIC cxx_std_17)
target_compile_definitions(photospider_ops_runtime PRIVATE PHOTOSPIDER_OPS_BUILD)
foreach(_target IN ITEMS photospider_ops_runtime photospider_numeric_math)
  target_compile_definitions(${_target} PRIVATE
    PHOTOSPIDER_TRANSFER_FAST_MATH=$<BOOL:${PHOTOSPIDER_TRANSFER_FAST_MATH}>
    PHOTOSPIDER_TRANSFER_COMPACT_MATH=$<BOOL:${PHOTOSPIDER_TRANSFER_COMPACT_MATH}>
    PHOTOSPIDER_TRANSFER_GAMMA2_SIMD=$<BOOL:${PHOTOSPIDER_TRANSFER_GAMMA2_SIMD}>)
endforeach()
if(NOT BUILD_SHARED_LIBS)
  target_compile_definitions(photospider_ops_runtime PUBLIC PHOTOSPIDER_OPS_STATIC)
endif()
include(${CMAKE_CURRENT_LIST_DIR}/ColorEngines.cmake)
target_link_libraries(photospider_ops_runtime PUBLIC Photospider::ops_sdk Photospider::ops_headers)
target_link_libraries(photospider_ops_runtime PRIVATE photospider_color_engine)
target_include_directories(photospider_ops_runtime PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/plugins/ops")
if(APPLE AND PHOTOSPIDER_ENABLE_ACCELERATE)
  target_link_libraries(photospider_ops_runtime PRIVATE "-framework Accelerate")
endif()
if(NOT PHOTOSPIDER_SANITIZER_MODE STREQUAL "none")
  target_compile_options(photospider_ops_runtime PRIVATE ${PHOTOSPIDER_SANITIZER_FLAG} -fno-omit-frame-pointer)
  target_link_options(photospider_ops_runtime PRIVATE ${PHOTOSPIDER_SANITIZER_FLAG})
endif()
install(TARGETS photospider_ops_runtime photospider_ops_headers EXPORT PhotospiderTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY plugins/ops/include/photospider/
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/photospider
  FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h")
install(FILES third_party/sleef/LICENSE.txt
  DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/Photospider RENAME SLEEF.txt)


if(PHOTOSPIDER_BUILD_COMPILER)
  add_library(photospider_ops host/builtin_operations.cpp plugins/ops/01-numeric/lut3d_baking.cpp)
  add_library(Photospider::ops ALIAS photospider_ops)
  set_target_properties(photospider_ops PROPERTIES
    EXPORT_NAME ops CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES
    VERSION ${PROJECT_VERSION} SOVERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}")
  target_link_libraries(photospider_ops PUBLIC Photospider::ops_runtime Photospider::compiler_default Photospider::mapper_geometry)
  target_include_directories(photospider_ops PRIVATE plugins/ops)
  target_compile_definitions(photospider_ops PRIVATE PHOTOSPIDER_OPS_BUILD)
  install(TARGETS photospider_ops EXPORT PhotospiderTargets)
endif()
