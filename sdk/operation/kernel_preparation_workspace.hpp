#pragma once

#include <array>
#include <memory>
#include <optional>
#include <vector>

#include "photospider/plugin/operation_registry.hpp"
#include "photospider/plugin/preparation_reuse.hpp"

namespace ps::plugin_internal {
// Borrow one validated Program and root for one synchronous preparation pass.
// A single caller owns this workspace. Factories still see individual tile
// descriptors in task order and may call the ordinary preparation API.
class PHOTOSPIDER_API KernelPreparationWorkspace final {
 public:
  KernelPreparationWorkspace(const physical::Program& program,
                             const ResourceBudget& budget) noexcept
      : program_(program), budget_(budget) {}
  KernelPreparationWorkspace(const KernelPreparationWorkspace&) = delete;
  KernelPreparationWorkspace& operator=(const KernelPreparationWorkspace&) =
      delete;
  static bool initializes_host_scratch(
      const PreparedOperation& operation) noexcept;
  static bool bounded_cpu(const PreparedOperation& operation) noexcept;
  Result<PreparedKernel> prepare(
      const PreparedOperation& operation, physical::Id task,
      const std::vector<physical::Id>& outputs,
      const ps_native_gpu_service_v2* native_gpu = nullptr,
      std::shared_ptr<const void> device_owner = {});

 private:
  friend class ps::PreparedOperation;
  static Result<PreparedKernel> link(const PreparedOperation& operation,
                                     const physical::Program& program,
                                     physical::Id task,
                                     const std::vector<physical::Id>& outputs,
                                     const ps_native_gpu_service_v2* native_gpu,
                                     std::shared_ptr<const void> device_owner,
                                     const ResourceBudget& budget,
                                     KernelPreparationWorkspace* workspace);
  friend Result<TileGrid> preparation_grid(
      const KernelPreparation&, const std::shared_ptr<const SchemaTemplate>&,
      std::uint32_t);
  friend const void* previous_cpu_binding(const KernelPreparation&,
                                          const void*) noexcept;
  struct GridEntry {
    std::shared_ptr<const SchemaTemplate> schema;
    std::uint32_t member = 0;
    TileGrid grid;
  };
  struct QueryStorage {
    std::array<GridEntry, 4> grids;
    unsigned next_grid = 0;
    const void* family = nullptr;
    ps_prepared_kernel_v9 previous{};
    PreparedKernel retained;
    ResourceLease metadata;
    std::vector<KernelView> reads, writes;
    std::vector<OperationMetadata> outputs;
    void exchange(KernelPreparation& query) noexcept {
      reads.swap(query.reads);
      writes.swap(query.writes);
      outputs.swap(query.outputs);
    }
  };
  struct ActiveQuery {
    const KernelPreparation* query;
    QueryStorage* storage;
    bool work_v9;
    const void* requested_family;
  };
  static ActiveQuery& active_query() noexcept;
  bool linking_ = false;
  struct Owners {
    ResourceLease metadata;
    std::shared_ptr<const void> operation, device;
  };
  const physical::Program& program_;
  const ResourceBudget& budget_;
  std::shared_ptr<Owners> owners_;
  std::optional<QueryStorage> storage_;
};
}  // namespace ps::plugin_internal
