#pragma once

#include <string>
#include <vector>

#include "photospider/plugin/operation_module_api.h"
#include "plugins/executors/physical/compiled_plan.hpp"
#include "psx/options.hpp"

namespace ps::tools::psx {
using StaticModule = const ps_operation_module_v10* (*)();
struct EmbeddedPlan {
  const char* artifact;
  const execution_internal::CompiledPlanCode* code;
  const char* const* libraries;
  const char* const* library_hashes;
  std::size_t library_count;
  const StaticModule* static_modules;
  const execution_internal::CompiledPlanCode* foreground_code;
};
int compiled_main(int argc, char** argv, const EmbeddedPlan& plan);
std::string file_digest(const std::string& path);
int compile_and_run(const ExecutionPlan& plan, const Invocation& options,
                    const std::string& destination,
                    const std::string* child_stdin);
}  // namespace ps::tools::psx
