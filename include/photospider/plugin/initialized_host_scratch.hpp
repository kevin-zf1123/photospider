#pragma once

#include "photospider/plugin/operation_registry.hpp"

namespace ps::plugin_internal {
/** @brief Opt a same-build ABI 9 CPU factory into private Host scratch.
 * The CPU callback and its helpers must initialize every scratch location
 * before reading it during each invocation, including retries. Scratch is
 * exclusive to the invocation and all helper accesses end before return.
 * @param operation Trusted definition whose Host scratch obeys this contract.
 * @return The definition with its ABI 9 preparation factory marked, if present.
 */
PHOTOSPIDER_API OperationDefinition
initialized_host_scratch_operation(OperationDefinition operation);
}  // namespace ps::plugin_internal
