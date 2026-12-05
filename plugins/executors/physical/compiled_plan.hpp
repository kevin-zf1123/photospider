#pragma once
#include <cstdint>

namespace ps::execution_internal {
// Generated code contains only validated physical indices. The child owns all
// callbacks for its process lifetime. Runtime addresses are bound per issue.
struct CompiledPlanCode {
  using Id = std::uint32_t;
  using Visit = void (*)(void*, Id);
  using Read = void (*)(void*, Id, Id, Id);
  using Write = void (*)(void*, Id, Id);
  const char* runtime_identity;
  void (*successors)(Id, void*, Visit);
  void (*bindings)(Id, void*, Read, Write);
  // Returns the outgoing edge ordinal, or UINT32_MAX for RET.
  Id (*transition)(Id, void*, bool (*)(void*, Id));
};
// Scoped to the thread that prepares the embedded Plan. The program address
// prevents a nested preparation of a different Plan from inheriting its code.
const char* compiled_runtime_identity();
bool set_compiled_plan(const void* program, const CompiledPlanCode* code);
}  // namespace ps::execution_internal
