#pragma once

#include "photospider/plugin/operation_registry.hpp"

namespace ps::plugin_internal {
// Same-build opt-in for an ABI 8 factory whose every Host CPU invocation is
// short, bounded, non-blocking, and independent of worker identity and the
// inherited floating environment. The normal kernel entry and guards still run.
PHOTOSPIDER_API OperationDefinition
bounded_cpu_operation(OperationDefinition op);
}  // namespace ps::plugin_internal
