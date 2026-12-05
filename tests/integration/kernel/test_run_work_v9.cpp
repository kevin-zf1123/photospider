#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include "photospider/core/resource_allocator.hpp"
#include "photospider/execution/execution.hpp"
#include "photospider/plugin/initialized_host_scratch.hpp"
#include "support/fixed_operation_fixture.hpp"
#include "support/status_check.hpp"

namespace {
enum class PrefixLimit { RunWork, RootWork, Cancel, Stage, BothRun, BothRoot };
struct PrefixProbe {
  const ps::ResourceBudget& root;
  ps::CancellationSource& cancel;
  PrefixLimit limit;
  std::uint64_t root_limit;
  std::uint64_t root_before = 0, root_after = 0;
  bool prefix_recorded = false;
  bool drain_consistent = true;
  unsigned drained_callbacks = 0;
  std::array<ps_kernel_status_v8, 2> attempted{};
  std::array<ps::ErrorCode, 2> tls{};
  ps_kernel_status_v8 zero{}, positive{};
  ps_kernel_status_v8 invoke(const ps_kernel_invocation_v9& inv) {
    // A serial worker may drain additional tasks accepted in the same packet.
    // Preserve the first callback's successful prefix and check the latch.
    if (prefix_recorded) {
      ++drained_callbacks;
      const auto s = inv.work.consume(inv.work.context, 1, 0);
      drain_consistent &= s.code == positive.code &&
                          s.reason == positive.reason &&
                          root.statistics().issued.work == root_after;
      return s;
    }
    root_before = root.statistics().issued.work;
    if (root_limit) {
      const unsigned headroom = limit == PrefixLimit::BothRoot ? 3 : 6;
      if (root_before > root_limit - headroom ||
          !root.consume({root_limit - root_before - headroom}).ok())
        return ps::kernel_failure(ps::ErrorCode::Internal,
                                  "cannot set root headroom");
      root_before = root_limit - headroom;
    }
    const auto charge = [&](std::uint64_t work) {
      return inv.work.consume(inv.work.context, work, 0);
    };
    for (auto amount : {1, 2}) {
      const auto s = charge(amount);
      if (s.code)
        return s;
    }
    if (limit == PrefixLimit::Stage || limit == PrefixLimit::BothRun ||
        limit == PrefixLimit::BothRoot) {
      ps::ResourceAllocationScope track(root, &tls[0]);
      attempted[0] = inv.work.consume(inv.work.context, 1, 1);
    } else {
      if (limit == PrefixLimit::Cancel)
        cancel.cancel();
      std::atomic<unsigned> ready{0};
      const auto helper = [&](unsigned slot) {
        ps::ResourceAllocationScope track(root, &tls[slot]);
        ++ready;
        while (ready.load() != 2)
          std::this_thread::yield();
        attempted[slot] = charge(2);
      };
      std::thread other(helper, 1);
      helper(0);
      other.join();
    }
    zero = charge(0);
    positive = charge(1);
    root_after = root.statistics().issued.work;
    prefix_recorded = true;
    return zero;
  }
};
struct Probe {
  std::mutex mutex;
  std::condition_variable changed;
  bool barrier = false, hold_rejection = false, rejected = false;
  bool release = false, return_ok = false, timed_out = false;
  bool rejection_held = false;
  bool wait_for_cancel = false;
  PrefixProbe* prefix = nullptr;
  std::array<ps_kernel_status_v8, 2> after_cancel{};
  unsigned entered = 0, active = 0, peak = 0;
};
ps::OperationDefinition operation(const std::shared_ptr<Probe>& probe) {
  auto definition = ps::test::fixed_fixture::operation("budgeted", 0);
  definition.lower = [](const ps::OperationLowering& query)
      -> ps::Result<ps::OperationProgram> {
    ps::OperationProgramBuilder builder(query);
    for (const auto& member : query.requests[0].members)
      for (auto tile : member.second) {
        auto task = builder.add_task("charge", "work-v9");
        if (!task.ok())
          return ps::Result<ps::OperationProgram>(task.status());
        auto status = builder.write_output(task.value(), 0, member.first, tile);
        if (!status.ok())
          return ps::Result<ps::OperationProgram>(status);
      }
    auto result = builder.finish();
    if (!result.ok())
      return result;
    auto program = result.take_value();
    for (auto& kernel : program.program.kernels)
      kernel.abi_version = 9;
    auto status = ps::physical::finalize_program(&program.program);
    if (!status.ok())
      return ps::Result<ps::OperationProgram>(status);
    return ps::Result<ps::OperationProgram>(std::move(program));
  };
  definition.prepare_kernel_v9 =
      [probe](const auto&, const auto&, const auto&, const auto&,
              const auto*) -> ps::Result<ps_prepared_kernel_v9> {
    ps_prepared_kernel_v9 result{};
    result.struct_size = sizeof(result);
    result.abi_version = 9;
    result.context = new std::shared_ptr<Probe>(probe);
    result.release = [](const void* p) {
      delete static_cast<const std::shared_ptr<Probe>*>(p);
    };
    result.invoke_cpu = [](const ps_kernel_invocation_v9* inv,
                           ps_kernel_status_v8* status) {
      auto& probe = **static_cast<const std::shared_ptr<Probe>*>(
          inv->views.prepared_context);
      if (probe.prefix) {
        *status = probe.prefix->invoke(*inv);
        return;
      }
      {
        std::unique_lock<std::mutex> lock(probe.mutex);
        if (probe.wait_for_cancel) {
          ++probe.entered;
          probe.changed.notify_all();
          if (!probe.changed.wait_for(lock, std::chrono::seconds(5),
                                      [&] { return probe.release; })) {
            *status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                         "external cancellation timeout");
            return;
          }
          lock.unlock();
          auto charge = [&](unsigned index) {
            probe.after_cancel[index] =
                inv->work.consume(inv->work.context, 10, 2);
          };
          std::thread helper(charge, 1);
          charge(0);
          helper.join();
          *status = probe.after_cancel[0];
          return;
        }
        if (probe.barrier) {
          ++probe.entered;
          ++probe.active;
          probe.peak = std::max(probe.peak, probe.active);
          probe.changed.notify_all();
          if (!probe.changed.wait_for(lock, std::chrono::seconds(5),
                                      [&] { return probe.entered >= 2; })) {
            probe.timed_out = true;
            --probe.active;
            *status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                         "concurrency barrier timeout");
            return;
          }
        }
      }
      *status = inv->work.consume(inv->work.context, 10, 2);
      {
        std::unique_lock<std::mutex> lock(probe.mutex);
        if (probe.barrier)
          --probe.active;
        if (status->code && probe.hold_rejection) {
          probe.rejected = true;
          probe.rejection_held = true;
          probe.changed.notify_all();
          if (!probe.changed.wait_for(lock, std::chrono::seconds(5),
                                      [&] { return probe.release; })) {
            probe.timed_out = true;
            probe.rejection_held = false;
            *status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                         "rejection release timeout");
            return;
          }
          probe.rejection_held = false;
        }
        if (status->code && probe.return_ok) {
          *status = {};
          return;
        }
      }
      if (status->code)
        return;
      for (unsigned i = 0; i < inv->views.output_count; ++i) {
        const auto& output = inv->views.outputs[i];
        auto* data = static_cast<std::uint8_t*>(output.allocation);
        for (std::uint64_t x = 0; x < output.layout->shape[0]; ++x)
          data[output.byte_offset + x] = 17;
      }
    };
    return ps::Result<ps_prepared_kernel_v9>(result);
  };
  return definition;
}
int malformed_preparation() {
  ps_prepared_kernel_v9 raw{};
  raw.struct_size = sizeof(raw);
  raw.abi_version = 9;
  raw.invoke_cpu = [](const ps_kernel_invocation_v9*,
                      ps_kernel_status_v8* status) { *status = {}; };
  auto prepared = ps::PreparedKernel::adopt(raw, {});
  PS_REQUIRE_OK(prepared);
  ps_kernel_invocation_v8 legacy{};
  prepared.value().bind(&legacy);
  PS_CHECK(prepared.value().invoke(legacy).code ==
           PS_KERNEL_INVALID_ARGUMENT_V8);
  ps_kernel_invocation_v9 inv{};
  prepared.value().bind(&inv);
  PS_CHECK(prepared.value().invoke(inv).code == PS_KERNEL_INVALID_ARGUMENT_V8);
  inv.struct_size--;
  PS_CHECK(prepared.value().invoke(inv).reason ==
           PS_KERNEL_REASON_MALFORMED_ENVELOPE_V8);
  raw.struct_size--;
  PS_CHECK(!ps::PreparedKernel::adopt(raw, {}).ok());
  raw.struct_size = sizeof(raw);
  raw.abi_version = 8;
  PS_CHECK(!ps::PreparedKernel::adopt(raw, {}).ok());
  return 0;
}
int private_scratch_contract(const ps::ExecutorRegistry& providers,
                             const char* provider) {
  constexpr std::uint64_t bytes = UINT64_C(8) * 1024 * 1024;
  auto registry = std::make_shared<ps::OperationRegistry>();
  static constexpr bool overwrite = true;
  for (bool marked : {true, false}) {
    auto op = operation(std::make_shared<Probe>());
    op.key = marked ? "scratch.owner" : "scratch.ordinary";
    op.traits.outputs[0].result_schema->tensors[0].descriptor.shape = {1};
    const auto lower = op.lower;
    op.lower = [lower](const auto& query) -> ps::Result<ps::OperationProgram> {
      auto made = lower(query);
      if (!made.ok())
        return made;
      auto program = made.take_value();
      for (auto& task : program.program.tasks)
        task.scratch[0] = bytes;
      auto status = ps::physical::finalize_program(&program.program);
      if (!status.ok())
        return ps::Result<ps::OperationProgram>(status);
      return ps::Result<ps::OperationProgram>(std::move(program));
    };
    op.prepare_kernel_v9 = [marked](const auto&, const auto&, const auto&,
                                    const auto&, const auto*) {
      ps_prepared_kernel_v9 kernel{};
      kernel.struct_size = sizeof(kernel);
      kernel.abi_version = 9;
      kernel.context = marked ? &overwrite : nullptr;
      kernel.release = [](const void*) {};
      kernel.invoke_cpu = [](const ps_kernel_invocation_v9* inv,
                             ps_kernel_status_v8* status) {
        const auto& views = inv->views;
        if (views.scratch_count != 1 || views.scratch[0].bytes != bytes ||
            views.scratch[0].domain != PS_KERNEL_DOMAIN_HOST_V8) {
          *status = ps::kernel_failure(ps::ErrorCode::Internal,
                                       "Host scratch size or domain changed");
          return;
        }
        auto* scratch = static_cast<std::uint8_t*>(views.scratch[0].allocation);
        if (!views.prepared_context &&
            !std::all_of(scratch, scratch + bytes,
                         [](auto value) { return value == 0; })) {
          *status = ps::kernel_failure(ps::ErrorCode::Internal,
                                       "ordinary scratch was not zeroed");
          return;
        }
        scratch[0] = 0x5a;
        *status = inv->work.consume(inv->work.context, 2, 0);
        if (status->code)
          return;
        std::memset(scratch, 0x5a, bytes);
        auto& output = views.outputs[0];
        static_cast<std::uint8_t*>(output.allocation)[output.byte_offset] =
            scratch[bytes - 1];
        *status = {};
      };
      return ps::Result<ps_prepared_kernel_v9>(kernel);
    };
    if (marked)
      op = ps::plugin_internal::initialized_host_scratch_operation(
          std::move(op));
    PS_REQUIRE_OK(registry->register_operation(std::move(op)));
  }
  PS_REQUIRE_OK(registry->freeze());
  ps::ExecutionContext context(registry, {}, providers, provider);
  for (auto key : {"scratch.owner", "scratch.ordinary"}) {
    ps::WorkflowDocument doc;
    doc.nodes = {{1, key, {}, {}}};
    doc.outputs = {{"out", 1, "out0"}};
    ps::GraphContext graph(doc);
    auto compiled = ps::Compiler(registry).compile(graph);
    PS_REQUIRE_OK(compiled);
    auto plan = context.prepare(*compiled.value().plan);
    PS_REQUIRE_OK(plan);
    auto run = context.submit(plan.value());
    PS_REQUIRE_OK(run);
    auto joined = run.value().join();
    PS_REQUIRE_OK(joined);
    const auto& output = joined.value().results.at("out");
    auto facts = output.descriptor();
    PS_REQUIRE_OK(facts);
    std::uint8_t sample = 0;
    PS_REQUIRE_OK(output.read_tensor(facts.value(), 0, {0}, &sample, 1));
    PS_CHECK(sample == 0x5a);
    auto root = context.resource_budget();
    PS_REQUIRE_OK(root);
    const auto live = root.value().statistics().live[ps::ResourceKind::Payload];
    ps::ExecutionOptions limited;
    limited.maximum_work = joined.value().diagnostics.issued_work.work - 1;
    auto denied = context.submit(plan.value(), {}, {}, limited);
    PS_REQUIRE_OK(denied);
    auto failed = denied.value().join();
    PS_CHECK(!failed.ok() &&
             failed.status().code == ps::ErrorCode::ResourceExhausted &&
             failed.status().reason == ps::FailureReason::WorkLimit);
    const auto stopped = denied.value().observation().snapshot();
    PS_CHECK(stopped.submitted_tasks == 1 && stopped.completed_tasks == 1 &&
             stopped.issued_work.work + 2 ==
                 joined.value().diagnostics.issued_work.work);
    PS_CHECK(root.value().statistics().live[ps::ResourceKind::Payload] == live);
  }
  return 0;
}
}  // namespace
int main(int argc, char** argv) {
  ps::ExecutorRegistry providers;
  const auto* provider = "physical";
  if (argc == 2) {
    PS_REQUIRE_OK(providers.load_plugin(argv[1]));
  } else {
    PS_REQUIRE_OK(providers.add_physical());
  }
  providers.freeze();
  PS_CHECK(malformed_preparation() == 0);
  PS_CHECK(private_scratch_contract(providers, provider) == 0);
  auto registry = std::make_shared<ps::OperationRegistry>();
  auto probe = std::make_shared<Probe>();
  PS_REQUIRE_OK(registry->register_operation(operation(probe)));
  auto whole_op = operation(probe);
  whole_op.key = "budgeted_whole";
  whole_op.traits.outputs[0].result_schema->tensors[0].descriptor.shape = {
      8192};
  PS_REQUIRE_OK(registry->register_operation(std::move(whole_op)));
  PS_REQUIRE_OK(registry->freeze());
  ps::WorkflowDocument doc;
  doc.nodes = {{1, "budgeted", {}, {}}, {2, "budgeted", {}, {}}};
  doc.outputs = {{"one", 1, "out0"}, {"two", 2, "out0"}};
  ps::GraphContext graph(doc);
  ps::PlanningOptions planning;
  planning.tile_extent = 2;
  auto compiled = ps::Compiler(registry).compile(graph, planning);
  PS_REQUIRE_OK(compiled);
  for (const auto& kernel : compiled.value().plan->program().kernels)
    PS_CHECK(kernel.abi_version == 9);
  ps::ExecutionContextConfig config;
  config.cpu_workers = 2;
  ps::ExecutionContext context(registry, config, providers, provider);
  auto prepared = context.prepare(*compiled.value().plan);
  PS_REQUIRE_OK(prepared);
  ps::ExecutionOptions options;
  options.maximum_parallelism = 1;
  options.maximum_work = UINT64_MAX;
  auto first = context.submit(prepared.value(), {}, {}, options);
  PS_REQUIRE_OK(first);
  auto succeeded = first.value().join();
  PS_REQUIRE_OK(succeeded);
  PS_CHECK(succeeded.value().diagnostics.completed_tasks == 4);
  const auto issued = succeeded.value().diagnostics.issued_work;
  PS_CHECK(issued.work >= 40 && issued.stages == 8);
  const auto check_prefixes = [&](const ps::ExecutionPlan& tested_plan,
                                  std::uint64_t fixed) {
    for (auto mode :
         {PrefixLimit::RunWork, PrefixLimit::RootWork, PrefixLimit::Cancel,
          PrefixLimit::Stage, PrefixLimit::BothRun, PrefixLimit::BothRoot}) {
      const bool root_limited =
          mode == PrefixLimit::RootWork || mode == PrefixLimit::BothRoot;
      const bool cancelled = mode == PrefixLimit::Cancel;
      auto trial_config = config;
      ps::ResourceLimits limits;
      if (root_limited)
        limits.maximum_work = 1u << 20;
      if (mode == PrefixLimit::BothRoot)
        limits.maximum_stages = 0;
      trial_config.managed_resources = limits;
      ps::ExecutionContext trial(registry, trial_config, providers, provider);
      auto linked = trial.prepare(tested_plan);
      PS_REQUIRE_OK(linked);
      auto budget = trial.resource_budget();
      PS_REQUIRE_OK(budget);
      ps::CancellationSource cancellation;
      PrefixProbe prefix{budget.value(), cancellation, mode,
                         root_limited ? limits.maximum_work : 0};
      probe->prefix = &prefix;
      auto trial_options = options;
      if (mode == PrefixLimit::RunWork)
        trial_options.maximum_work = fixed + 6;
      if (mode == PrefixLimit::BothRun)
        trial_options.maximum_work = fixed + 3;
      if (mode == PrefixLimit::BothRun || mode == PrefixLimit::Stage)
        trial_options.maximum_refinement_stages = 0;
      auto handle =
          trial.submit(linked.value(), {}, cancellation.token(), trial_options);
      PS_REQUIRE_OK(handle);
      auto terminal = handle.value().join();
      probe->prefix = nullptr;
      PS_CHECK(!terminal.ok());
      const auto code =
          cancelled ? PS_KERNEL_CANCELLED_V8 : PS_KERNEL_RESOURCE_EXHAUSTED_V8;
      const auto reason = cancelled ? PS_KERNEL_REASON_CANCELLED_V8
                          : mode == PrefixLimit::Stage
                              ? PS_KERNEL_REASON_STAGE_LIMIT_V8
                              : PS_KERNEL_REASON_WORK_LIMIT_V8;
      const auto rejected =
          std::count_if(prefix.attempted.begin(), prefix.attempted.end(),
                        [code, reason](const auto& s) {
                          return s.code == code && s.reason == reason;
                        });
      PS_CHECK(rejected == (cancelled ? 2 : 1));
      PS_CHECK(prefix.zero.code == code && prefix.positive.code == code &&
               prefix.zero.reason == reason &&
               prefix.positive.reason == reason);
      PS_CHECK(std::count(prefix.tls.begin(), prefix.tls.end(),
                          ps::ErrorCode::ResourceExhausted) ==
               (root_limited ? 1 : 0));
      const unsigned paid =
          mode == PrefixLimit::RootWork || mode == PrefixLimit::RunWork ? 5 : 3;
      const auto snapshot = handle.value().observation().snapshot();
      PS_CHECK(snapshot.submitted_tasks == snapshot.completed_tasks &&
               snapshot.completed_tasks == 1 + prefix.drained_callbacks);
      PS_CHECK(snapshot.backends[0].inflight == 0);
      const auto charged = snapshot.issued_work;
      PS_CHECK(charged.work == fixed + paid && charged.stages == 0);
      PS_CHECK(prefix.prefix_recorded && prefix.drain_consistent &&
               prefix.root_after - prefix.root_before == paid);
      PS_CHECK(budget.value().consume({1}).ok() ==
               (mode != PrefixLimit::BothRoot));
    }
    return 0;
  };
  PS_CHECK(check_prefixes(*compiled.value().plan, issued.work - 40) == 0);
  // One ABI 9 invocation writes a complete 8 KiB tile on its only lane.
  ps::WorkflowDocument whole_doc;
  whole_doc.nodes = {{1, "budgeted_whole", {}, {}}};
  whole_doc.outputs = {{"whole", 1, "out0"}};
  ps::GraphContext whole_graph(whole_doc);
  auto whole_planning = planning;
  whole_planning.tile_extent = 8192;
  auto whole = ps::Compiler(registry).compile(whole_graph, whole_planning);
  PS_REQUIRE_OK(whole);
  PS_CHECK(whole.value().plan->program().tasks.size() == 1);
  auto single = context.prepare(*whole.value().plan);
  PS_REQUIRE_OK(single);
  auto run = context.submit(single.value(), {}, {}, options);
  PS_REQUIRE_OK(run);
  auto baseline = run.value().join();
  PS_REQUIRE_OK(baseline);
  const auto& diag = baseline.value().diagnostics;
  PS_CHECK(diag.completed_tasks == 1 && diag.issued_work.work >= 10 &&
           diag.issued_work.stages == 2);
  PS_CHECK(check_prefixes(*whole.value().plan, diag.issued_work.work - 10) ==
           0);
  auto second = context.submit(prepared.value(), {}, {}, options);
  PS_REQUIRE_OK(second);
  auto repeated = second.value().join();
  PS_REQUIRE_OK(repeated);
  PS_CHECK(repeated.value().diagnostics.issued_work.work == issued.work);
  PS_CHECK(repeated.value().diagnostics.issued_work.stages == issued.stages);
  auto low = options;
  low.maximum_refinement_stages = 7;
  auto failed_run = context.submit(prepared.value(), {}, {}, low);
  PS_REQUIRE_OK(failed_run);
  auto failed = failed_run.value().join();
  PS_CHECK(!failed.ok());
  PS_CHECK(failed.status().code == ps::ErrorCode::ResourceExhausted);
  PS_CHECK(failed.status().reason == ps::FailureReason::StageLimit);
  PS_CHECK(failed.status().detail.origin == ps::FailureOrigin::Resource);
  PS_CHECK(failed.status().detail.scope == ps::FailureScope::Run);
  PS_CHECK(failed.status().detail.node_id != 0 &&
           failed.status().detail.task_id);
  auto observation = failed_run.value().observation().snapshot();
  PS_CHECK(observation.issued_work.stages == 6);
  PS_CHECK(observation.abort_drain && observation.abort_drain->finished);
  low = options;
  low.maximum_work = issued.work - 1;
  auto work_run = context.submit(prepared.value(), {}, {}, low);
  PS_REQUIRE_OK(work_run);
  auto work_failed = work_run.value().join();
  PS_CHECK(!work_failed.ok() &&
           work_failed.status().reason == ps::FailureReason::WorkLimit);
  PS_CHECK(work_run.value().observation().snapshot().issued_work.work <=
           low.maximum_work);
  {
    std::lock_guard<std::mutex> lock(probe->mutex);
    probe->barrier = true;
    probe->entered = probe->active = probe->peak = 0;
  }
  auto concurrent_low = context.submit(prepared.value(), {}, {}, low);
  auto concurrent_ok = context.submit(prepared.value(), {}, {}, options);
  PS_REQUIRE_OK(concurrent_low);
  PS_REQUIRE_OK(concurrent_ok);
  PS_CHECK(!concurrent_low.value().join().ok());
  PS_REQUIRE_OK(concurrent_ok.value().join());
  PS_CHECK(probe->peak == 2 && probe->active == 0 && !probe->timed_out);
  for (bool cancel : {false, true}) {
    {
      std::lock_guard<std::mutex> lock(probe->mutex);
      probe->barrier = true;
      probe->entered = probe->active = probe->peak = 0;
      probe->hold_rejection = true;
      probe->rejected = probe->release = probe->rejection_held = false;
      probe->timed_out = false;
      probe->return_ok = true;
    }
    auto parallel = options;
    parallel.maximum_parallelism = 2;
    parallel.maximum_refinement_stages = 3;
    auto run = context.submit(prepared.value(), {}, {}, parallel);
    PS_REQUIRE_OK(run);
    bool rejected;
    {
      std::unique_lock<std::mutex> lock(probe->mutex);
      rejected = probe->changed.wait_for(lock, std::chrono::seconds(5),
                                         [&] { return probe->rejected; });
    }
    bool aborted = false;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto snapshot = run.value().observation().snapshot();
      if (snapshot.abort_drain) {
        aborted = true;
        break;
      }
      std::this_thread::yield();
    }
    bool held;
    {
      std::lock_guard<std::mutex> lock(probe->mutex);
      held = probe->rejection_held && !probe->timed_out;
    }
    if (cancel)
      run.value().request_cancel();
    {
      std::lock_guard<std::mutex> lock(probe->mutex);
      probe->release = true;
    }
    probe->changed.notify_all();
    auto terminal = run.value().join();
    PS_CHECK(rejected && aborted && held && probe->peak == 2 &&
             probe->active == 0 && !probe->timed_out);
    PS_CHECK(!terminal.ok());
    PS_CHECK(
        terminal.status().code ==
        (cancel ? ps::ErrorCode::Cancelled : ps::ErrorCode::ResourceExhausted));
    const auto issued_parallel =
        run.value().observation().snapshot().issued_work;
    PS_CHECK(issued_parallel.stages == 2);
    PS_CHECK(issued_parallel.work == issued.work - 30);
  }
  {
    std::lock_guard<std::mutex> lock(probe->mutex);
    probe->barrier = probe->hold_rejection = probe->return_ok = false;
    probe->wait_for_cancel = true;
    probe->release = false;
    probe->entered = 0;
  }
  ps::CancellationSource external;
  auto interrupted =
      context.submit(prepared.value(), {}, external.token(), options);
  PS_REQUIRE_OK(interrupted);
  {
    std::unique_lock<std::mutex> lock(probe->mutex);
    PS_CHECK(probe->changed.wait_for(lock, std::chrono::seconds(5),
                                     [&] { return probe->entered == 1; }));
    const auto before =
        interrupted.value().observation().snapshot().issued_work;
    PS_CHECK(external.cancel());
    probe->release = true;
    lock.unlock();
    probe->changed.notify_all();
    const auto terminal = interrupted.value().join();
    PS_CHECK(!terminal.ok() &&
             terminal.status().code == ps::ErrorCode::Cancelled);
    for (const auto& response : probe->after_cancel)
      PS_CHECK(response.code == PS_KERNEL_CANCELLED_V8 &&
               response.reason == PS_KERNEL_REASON_CANCELLED_V8);
    const auto after = interrupted.value().observation().snapshot().issued_work;
    PS_CHECK(after.work == before.work && after.stages == before.stages);
  }
  probe->wait_for_cancel = false;
  ps::ResourceLimits limits;
  limits.maximum_stages = 12;
  config.managed_resources = limits;
  ps::ExecutionContext shared_root(registry, config, providers, provider);
  auto shared_prepared = shared_root.prepare(*compiled.value().plan);
  PS_REQUIRE_OK(shared_prepared);
  auto a = shared_root.submit(shared_prepared.value(), {}, {}, options);
  PS_REQUIRE_OK(a);
  PS_REQUIRE_OK(a.value().join());
  auto b = shared_root.submit(shared_prepared.value(), {}, {}, options);
  PS_REQUIRE_OK(b);
  auto shared_failure = b.value().join();
  PS_CHECK(!shared_failure.ok() &&
           shared_failure.status().reason == ps::FailureReason::StageLimit);
  auto root = shared_root.resource_budget();
  PS_REQUIRE_OK(root);
  PS_CHECK(root.value().statistics().issued.stages == 12);
  std::cout << "Run v9 work/stage isolation, cumulative admission, abort drain "
               "and ABI checks PASS\n";
  return 0;
}
