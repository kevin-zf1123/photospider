#pragma once
#include "common/diagnostics.hpp"
#include "psx/options.hpp"

namespace ps::tools::psx {
ExecutionPlan foreground_plan(const ExecutionPlan& plan);
void run_callers(const Invocation& options, ExecutionContext& context,
                 const PreparedPlan& full, const PreparedPlan& foreground,
                 const ExecutionBindings& inputs,
                 const CancellationToken& token, Diagnostics* diagnostics);
}  // namespace ps::tools::psx
