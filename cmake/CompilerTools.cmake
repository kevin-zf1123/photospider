if(NOT PHOTOSPIDER_BUILD_TOOLS)
  return()
endif()
foreach(_file IN ITEMS yyjson.c yyjson.h LICENSE)
  if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/yyjson/${_file}")
    message(FATAL_ERROR
      "psc/psx require third_party/yyjson/${_file}. Prepare the pinned source "
      "using third_party/YYJSON.md, or set PHOTOSPIDER_BUILD_TOOLS=OFF.")
  endif()
endforeach()
add_library(photospider_cli_json STATIC third_party/yyjson/yyjson.c)
target_include_directories(photospider_cli_json SYSTEM PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/third_party/yyjson>")
target_compile_definitions(photospider_cli_json PRIVATE
  YYJSON_DISABLE_NON_STANDARD=1 YYJSON_DISABLE_FILE=1
  YYJSON_READER_DEPTH_LIMIT=128 YYJSON_WRITER_DEPTH_LIMIT=128)
set_target_properties(photospider_cli_json PROPERTIES POSITION_INDEPENDENT_CODE ON)
install(FILES third_party/yyjson/LICENSE
  DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/Photospider/yyjson)
add_library(photospider_cli_common STATIC
  apps/common/json.cpp apps/common/options.cpp
  apps/common/file_io.cpp apps/common/diagnostic_renderer.cpp
  apps/common/process.cpp apps/common/environment.cpp
  apps/common/schema_codec.cpp apps/common/resource_manifest.cpp
  apps/common/request_manifest.cpp)
target_include_directories(photospider_cli_common PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/apps>")
target_link_libraries(photospider_cli_common PUBLIC Photospider::program PRIVATE photospider_cli_json)
target_compile_features(photospider_cli_common PUBLIC cxx_std_17)
target_compile_definitions(photospider_cli_common PRIVATE PHOTOSPIDER_CLI_VERSION="${PROJECT_VERSION}")
if(PHOTOSPIDER_BUILD_OPS)
  target_link_libraries(photospider_cli_common PRIVATE photospider_ops_runtime)
  target_compile_definitions(photospider_cli_common PRIVATE PHOTOSPIDER_CLI_BUILTINS=1)
endif()
set(_ps_tools)
if(PHOTOSPIDER_BUILD_COMPILER)
  add_library(photospider_psc STATIC apps/psc/options.cpp apps/psc/driver.cpp
    apps/psc/action_graph.cpp apps/psc/compilation_session.cpp apps/psc/dag_io.cpp)
  target_link_libraries(photospider_psc PUBLIC Photospider::compiler_default Photospider::mapper_geometry)
  list(APPEND _ps_tools psc)
endif()
if(PHOTOSPIDER_BUILD_EXECUTOR)
  add_library(photospider_psx STATIC apps/psx/callers.cpp apps/psx/compiled.cpp apps/psx/options.cpp apps/psx/driver.cpp apps/psx/bindings_io.cpp)
  add_library(photospider_result_files STATIC apps/psx/result_export.cpp)
  add_library(Photospider::result_files ALIAS photospider_result_files)
  set_target_properties(photospider_result_files PROPERTIES EXPORT_NAME result_files POSITION_INDEPENDENT_CODE ON)
  target_include_directories(photospider_result_files PRIVATE src/lib third_party/yyjson)
  target_link_libraries(photospider_result_files PUBLIC Photospider::data PRIVATE photospider_cli_common)
  target_link_libraries(photospider_psx PUBLIC photospider_result_files Photospider::execution_default)
  target_compile_options(photospider_result_files PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-fast-math -frounding-math -ffp-contract=off)
  install(TARGETS photospider_result_files EXPORT PhotospiderTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
  list(APPEND _ps_tools psx)
endif()
install(TARGETS photospider_cli_common photospider_cli_json EXPORT PhotospiderTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
set_target_properties(photospider_cli_common PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(photospider_cli_common PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-fast-math -frounding-math -ffp-contract=off)
foreach(_tool IN LISTS _ps_tools)
  target_link_libraries(photospider_${_tool} PUBLIC photospider_cli_common)
  target_compile_options(photospider_${_tool} PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-fast-math -frounding-math -ffp-contract=off)
  target_include_directories(photospider_${_tool} PRIVATE third_party/yyjson)
  add_executable(${_tool} apps/${_tool}/main.cpp)
  target_link_libraries(${_tool} PRIVATE photospider_${_tool})
  install(TARGETS ${_tool} RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endforeach()
if(TARGET psx)
  target_include_directories(photospider_psx PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
endif()
if(TARGET psx AND UNIX)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  set(_aot_dir "${CMAKE_CURRENT_BINARY_DIR}/aot")
  export(EXPORT PhotospiderTargets FILE "${_aot_dir}/kernel.cmake" NAMESPACE Photospider::)
  export(TARGETS photospider_psx FILE "${_aot_dir}/runtime.cmake" NAMESPACE Photospider::)
  target_compile_definitions(photospider_psx PRIVATE
    PSX_AOT_PYTHON="${Python3_EXECUTABLE}"
    PSX_AOT_BUILDER="${CMAKE_CURRENT_SOURCE_DIR}/apps/psx/build_plan.py"
    PSX_AOT_CONFIG="${_aot_dir}/toolchain-$<CONFIG>.txt")
  set(_aot_files "")
  foreach(_lib IN ITEMS photospider_psx photospider_result_files photospider_cli_common
      photospider_cli_json photospider_execution_default photospider_execution
      photospider_executor_physical photospider_program photospider_plugin_host
      photospider_operation_runtime photospider_model photospider_data
      photospider_ops_runtime photospider_ops_sdk photospider_color_engine photospider_metal_host)
    if(TARGET ${_lib} AND (NOT _lib STREQUAL "photospider_ops_sdk" OR PHOTOSPIDER_BUILD_OPS))
      string(APPEND _aot_files "$<TARGET_FILE:${_lib}>\n")
    endif()
  endforeach()
  # Reproduce the outer C++/link configuration before the child project()
  # probes the ABI. Bracket arguments preserve list separators and flag quotes.
  set(_aot_cache_vars CMAKE_MAKE_PROGRAM CMAKE_CONFIGURATION_TYPES
      CMAKE_OSX_ARCHITECTURES CMAKE_OSX_SYSROOT CMAKE_OSX_DEPLOYMENT_TARGET
      CMAKE_SYSROOT CMAKE_SYSROOT_COMPILE CMAKE_SYSROOT_LINK
      CMAKE_CXX_COMPILER_TARGET CMAKE_CXX_COMPILER_EXTERNAL_TOOLCHAIN
      CMAKE_CXX_COMPILER_ARG1 CMAKE_CXX_FLAGS CMAKE_EXE_LINKER_FLAGS
      CMAKE_CXX_COMPILER_LAUNCHER CMAKE_CXX_LINKER_LAUNCHER
      CMAKE_POSITION_INDEPENDENT_CODE)
  set(_aot_configs ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})
  foreach(_cfg IN LISTS _aot_configs)
    string(TOUPPER "${_cfg}" _upper)
    list(APPEND _aot_cache_vars CMAKE_CXX_FLAGS_${_upper} CMAKE_EXE_LINKER_FLAGS_${_upper})
  endforeach()
  set(_aot_toolchain "")
  if(CMAKE_TOOLCHAIN_FILE)
    get_filename_component(_aot_toolchain "${CMAKE_TOOLCHAIN_FILE}" REALPATH BASE_DIR "${CMAKE_BINARY_DIR}")
    if(NOT EXISTS "${_aot_toolchain}")
      get_filename_component(_aot_toolchain "${CMAKE_TOOLCHAIN_FILE}" REALPATH BASE_DIR "${CMAKE_SOURCE_DIR}")
    endif()
  endif()
  set(_aot_initial_cache "")
  foreach(_var IN LISTS _aot_cache_vars)
    if(DEFINED ${_var})
      set(_eq "=")
      string(FIND "${${_var}}" "]${_eq}]" _pos)
      while(NOT _pos EQUAL -1)
        string(APPEND _eq "=")
        string(FIND "${${_var}}" "]${_eq}]" _pos)
      endwhile()
      string(APPEND _aot_initial_cache "set(${_var} [${_eq}[${${_var}}]${_eq}] CACHE STRING \"Inherited from psx\" FORCE)\n")
    endif()
  endforeach()
  file(WRITE "${_aot_dir}/initial-cache.cmake" "${_aot_initial_cache}")
  file(GENERATE OUTPUT "${_aot_dir}/toolchain-$<CONFIG>.txt" CONTENT
    "${CMAKE_COMMAND}\n${CMAKE_CXX_COMPILER}\n${CMAKE_GENERATOR}\n${CMAKE_CURRENT_SOURCE_DIR}\n$<CONFIG>\n${_aot_toolchain}\n${_aot_files}")
endif()
if(BUILD_TESTING AND TARGET psc AND TARGET psx)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_library(cli_resource_fixture MODULE tests/fixtures/cli_resource_fixture.cpp)
  target_link_libraries(cli_resource_fixture PRIVATE Photospider::operation_sdk)
  target_compile_features(cli_resource_fixture PRIVATE cxx_std_17)
  target_compile_options(cli_resource_fixture PRIVATE -Wall -Wextra -Wpedantic -Werror)
  target_compile_definitions(cli_resource_fixture PRIVATE PHOTOSPIDER_OPERATION_PLUGIN_BUILD)
  set_target_properties(cli_resource_fixture PROPERTIES PREFIX "")
  photospider_configure_test_module(cli_resource_fixture "${PHOTOSPIDER_SANITIZER_MODE}")
  add_test(NAME test_compiler_tools COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/tools/test_compiler_tools.py
    $<TARGET_FILE:psc> $<TARGET_FILE:psx> $<TARGET_FILE:cli_resource_fixture>
    ${PHOTOSPIDER_BUILD_OPS})
endif()
if(BUILD_TESTING AND TARGET psx AND TARGET Photospider::compiler_default)
  add_executable(test_cli_io tests/unit/kernel/test_cli_io.cpp)
  target_link_libraries(test_cli_io PRIVATE photospider_psx Photospider::compiler_default)
  target_include_directories(test_cli_io PRIVATE third_party/yyjson)
  add_test(NAME test_cli_io COMMAND test_cli_io)
endif()

if(TARGET photospider_psc AND TARGET photospider_psx AND PHOTOSPIDER_BUILD_OPS)
  add_executable(executor_benchmark EXCLUDE_FROM_ALL
    apps/benchmark/executor_benchmark.cpp
    apps/benchmark/bound_host_call.cpp)
  if(APPLE AND PHOTOSPIDER_ENABLE_METAL)
    target_sources(executor_benchmark PRIVATE apps/benchmark/direct_metal_perlin.cpp)
    target_compile_definitions(executor_benchmark PRIVATE PHOTOSPIDER_BENCH_METAL=1)
    target_link_libraries(executor_benchmark PRIVATE Photospider::executor_physical)
  endif()
  target_include_directories(executor_benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(executor_benchmark PRIVATE photospider_psc
    photospider_psx photospider_ops photospider_cli_common photospider_cli_json)
endif()
