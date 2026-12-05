#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "photospider/execution/execution.hpp"
#include "photospider/plugin/bounded_cpu.hpp"
#include "support/fixed_operation_fixture.hpp"
#include "support/status_check.hpp"

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto timeout = std::chrono::seconds(5);
constexpr std::uint64_t host_limit = 16U * 1024U * 1024U;
template <class T>
T take(ps::Result<T> result) {
  if (!result.ok())
    throw std::runtime_error(result.status().message.c_str());
  return result.take_value();
}
void check(const ps::Status& status) {
  if (!status.ok())
    throw std::runtime_error(status.message.c_str());
}
struct ReleaseBarrier {
  std::mutex mutex;
  std::condition_variable changed;
  unsigned arrived = 0;
  void wait() {
    std::unique_lock<std::mutex> lock(mutex);
    ++arrived;
    changed.notify_all();
    if (!changed.wait_for(lock, timeout, [&] { return arrived == 2; }))
      std::terminate();
  }
};
struct Probe {
  std::mutex mutex;
  std::condition_variable changed;
  unsigned prepared = 0, entered = 0, cancelled_in_kernel = 0;
  bool invoke_open = false, release_open = false, fail = false;
  bool fail_consumer = false, gate_last_producer = false,
       consumer_entered = false;
  unsigned blocked_release = 8, self_release = 8, exit_release = 8;
  bool exit_entered = false, exit_open = false, exit_done = false;
  std::function<void()> thread_exit;
  std::weak_ptr<ps::ExecutionContext> context;
  std::shared_ptr<ReleaseBarrier> release_barrier;
  std::array<bool, 8> releasing{}, released{};
  std::array<std::thread::id, 8> invoke_threads{}, release_threads{};
};
struct ThreadExit {
  std::function<void()> callback;
  ~ThreadExit() {
    if (callback)
      callback();
  }
};
ps::OperationDefinition operation(const std::shared_ptr<Probe>& probe) {
  auto definition = ps::test::fixed_fixture::operation("lifetime", 0);
  const auto prepare = definition.prepare_kernel;
  definition.prepare_kernel = [prepare, probe](
                                  const auto& kernel, const auto& placement,
                                  const auto& query, const auto& resources,
                                  const ps_native_gpu_service_v2* device)
      -> ps::Result<ps_prepared_kernel_v8> {
    auto base = prepare(kernel, placement, query, resources, device);
    if (!base.ok())
      return base;
    struct State {
      ps_prepared_kernel_v8 inner;
      std::shared_ptr<Probe> probe;
      unsigned index;
      std::shared_ptr<ps::ExecutionContext> context;
      ~State() {
        if (inner.release)
          inner.release(inner.context);
      }
    };
    const auto index = probe->prepared++;
    if (index >= probe->released.size())
      throw std::runtime_error("unexpected preparation count");
    auto raw = base.take_value();
    raw.context = new State{
        raw, probe, index,
        index == probe->self_release ? probe->context.lock() : nullptr};
    raw.release = [](const void* context) {
      const auto* state = static_cast<const State*>(context);
      auto probe = state->probe;
      const auto index = state->index;
      if (index == probe->exit_release) {
        static thread_local ThreadExit thread_exit;
        thread_exit.callback = probe->thread_exit;
      }
      {
        std::unique_lock<std::mutex> lock(probe->mutex);
        probe->release_threads[index] = std::this_thread::get_id();
        probe->releasing[index] = true;
        probe->changed.notify_all();
        if (index == probe->blocked_release &&
            !probe->changed.wait_for(lock, timeout,
                                     [&] { return probe->release_open; }))
          std::terminate();
      }
      if (probe->release_barrier)
        probe->release_barrier->wait();
      // Dropping the last public Context owner here is legal: invocation and
      // observer delivery have finished. No fixture mutex crosses destruction.
      delete state;
      {
        std::lock_guard<std::mutex> lock(probe->mutex);
        probe->released[index] = true;
      }
      probe->changed.notify_all();
    };
    raw.invoke_cpu = [](const ps_kernel_invocation_v8* invocation,
                        ps_kernel_status_v8* status) {
      const auto& state =
          *static_cast<const State*>(invocation->prepared_context);
      auto& probe = *state.probe;
      {
        std::unique_lock<std::mutex> lock(probe.mutex);
        probe.invoke_threads[state.index] = std::this_thread::get_id();
        ++probe.entered;
        probe.changed.notify_all();
        const auto deadline = Clock::now() + timeout;
        while (!probe.invoke_open && !invocation->cancellation.is_cancelled(
                                         invocation->cancellation.context)) {
          if (Clock::now() >= deadline) {
            *status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                         "invocation gate timed out");
            return;
          }
          probe.changed.wait_for(lock, std::chrono::milliseconds(1));
        }
      }
      if (probe.fail) {
        *status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                     "injected kernel failure");
        return;
      }
      auto mapped = *invocation;
      mapped.prepared_context = state.inner.context;
      state.inner.invoke_cpu(&mapped, status);
    };
    return ps::Result<ps_prepared_kernel_v8>(raw);
  };
  return definition;
}
ps::WorkflowDocument document() {
  ps::WorkflowDocument result;
  result.nodes = {{1, "lifetime", {}, {}}};
  result.outputs = {{"value", 1, "out0"}};
  return result;
}
const char* physical_module = nullptr;
ps::ExecutorRegistry physical_providers() {
  ps::ExecutorRegistry providers;
  check(physical_module ? providers.load_plugin(physical_module)
                        : providers.add_physical());
  providers.freeze();
  return providers;
}
struct Fixture {
  std::shared_ptr<Probe> probe = std::make_shared<Probe>();
  std::shared_ptr<ps::OperationRegistry> registry =
      std::make_shared<ps::OperationRegistry>();
  ps::GraphContext graph{document()};
  ps::ExecutionPlan plan;
  Fixture() {
    check(registry->register_operation(operation(probe)));
    check(registry->freeze());
    ps::PlanningOptions planning;
    planning.tile_extent = 4;
    plan = take(ps::Compiler(registry).compile(graph, planning)).plan.value();
  }
  std::shared_ptr<ps::ExecutionContext> context(bool builtin = false) {
    ps::ExecutionContextConfig config;
    config.cpu_workers = 4;
    config.maximum_runs = 8;
    config.maximum_live_bytes = host_limit;
    ps::ResourceLimits limits;
    limits.capacity[ps::ResourceKind::Host] = host_limit;
    limits.capacity[ps::ResourceKind::Metadata] = host_limit;
    limits.cleanup = {};
    config.managed_resources = limits;
    if (physical_module && !builtin) {
      auto providers = physical_providers();
      return std::make_shared<ps::ExecutionContext>(registry, config, providers,
                                                    "physical");
    }
    return std::make_shared<ps::ExecutionContext>(registry, config);
  }
  bool entered(unsigned count) {
    std::unique_lock<std::mutex> lock(probe->mutex);
    return probe->changed.wait_for(lock, timeout,
                                   [&] { return probe->entered == count; });
  }
  void open() {
    {
      std::lock_guard<std::mutex> lock(probe->mutex);
      probe->invoke_open = true;
    }
    probe->changed.notify_all();
  }
};
bool empty(const ps::ResourceBudget& root) {
  const auto stats = root.statistics();
  for (auto live : stats.live.values)
    if (live)
      return false;
  return stats.allocated_metadata_bytes == 0;
}
int immediately_reusable(unsigned count, unsigned mode, bool observe) {
  Fixture fixture;
  fixture.probe->fail = mode == 1;
  auto context = fixture.context();
  auto root = take(context->resource_budget());
  {
    ps::ExecutionOptions options;
    if (observe) {
      options.on_call_retired = [mode](const ps::CallRecord&) {
        if (mode == 3)
          throw std::runtime_error("injected observer failure");
      };
    }
    std::vector<ps::PreparedPlan> prepared;
    std::vector<ps::RunHandle> runs;
    for (unsigned i = 0; i < count; ++i) {
      prepared.push_back(take(context->prepare(fixture.plan)));
      runs.push_back(take(context->submit(prepared.back(), {}, {}, options)));
    }
    const bool started = fixture.entered(count);
    if (mode == 2)
      for (const auto& run : runs)
        run.request_cancel();
    fixture.open();
    for (const auto& run : runs) {
      const auto result = run.join();
      const auto expected = mode == 2   ? ps::ErrorCode::Cancelled
                            : mode != 0 ? ps::ErrorCode::OperationFailed
                                        : ps::ErrorCode::Ok;
      PS_CHECK(result.status().code == expected);
    }
    PS_CHECK(started);
  }
  context.reset();
  PS_CHECK(empty(root));
  // Account for the new lease itself so any residual coordinator reservation
  // makes this exact full-root reuse fail rather than hiding in spare capacity.
  auto full = root.reserve(ps::ResourceCapacity::host(
      host_limit - ps::ResourceBudget::lease_metadata_bytes()));
  PS_REQUIRE_OK(full);
  return 0;
}
int cleanup_barrier(unsigned blocked) {
  Fixture fixture;
  fixture.probe->blocked_release = blocked;
  auto context = fixture.context();
  auto root = take(context->resource_budget());
  std::vector<ps::PreparedPlan> prepared;
  std::vector<ps::RunHandle> runs;
  for (unsigned i = 0; i < 3; ++i) {
    prepared.push_back(take(context->prepare(fixture.plan)));
    runs.push_back(take(context->submit(prepared.back())));
  }
  const bool started = fixture.entered(3);
  runs.clear();
  prepared.clear();
  fixture.open();
  bool releasing;
  {
    std::unique_lock<std::mutex> lock(fixture.probe->mutex);
    releasing = fixture.probe->changed.wait_for(
        lock, timeout, [&] { return fixture.probe->releasing[blocked]; });
  }
  auto destroying =
      std::async(std::launch::async,
                 [context = std::move(context)]() mutable { context.reset(); });
  const bool waited = destroying.wait_for(std::chrono::milliseconds(30)) ==
                      std::future_status::timeout;
  {
    std::lock_guard<std::mutex> lock(fixture.probe->mutex);
    fixture.probe->release_open = true;
  }
  fixture.probe->changed.notify_all();
  destroying.get();
  PS_CHECK(started && releasing && waited);
  PS_CHECK(empty(root));
  for (unsigned i = 0; i < 3; ++i) {
    PS_CHECK(fixture.probe->released[i]);
    PS_CHECK(fixture.probe->release_threads[i] !=
             fixture.probe->invoke_threads[i]);
  }
  return 0;
}
int self_release(unsigned count) {
  Fixture fixture;
  const auto last = count - 1;
  fixture.probe->self_release = last;
  auto context = fixture.context();
  fixture.probe->context = context;
  auto root = take(context->resource_budget());
  std::vector<ps::PreparedPlan> prepared;
  std::vector<ps::RunHandle> runs;
  for (unsigned i = 0; i < count; ++i) {
    prepared.push_back(take(context->prepare(fixture.plan)));
    runs.push_back(take(context->submit(prepared.back())));
  }
  const bool started = fixture.entered(count);
  runs.clear();
  prepared.clear();
  context.reset();
  fixture.open();
  bool released;
  {
    std::unique_lock<std::mutex> lock(fixture.probe->mutex);
    released = fixture.probe->changed.wait_for(
        lock, timeout, [&] { return fixture.probe->released[last]; });
  }
  PS_CHECK(started && released && fixture.probe->context.expired());
  PS_CHECK(fixture.probe->release_threads[last] != std::this_thread::get_id());
  PS_CHECK(fixture.probe->release_threads[last] !=
           fixture.probe->invoke_threads[last]);
  // The currently executing provider destructor cannot join its own thread.
  // Its retained slot and final ContextState owner retire after it unwinds.
  const auto deadline = Clock::now() + timeout;
  while (!empty(root) && Clock::now() < deadline)
    std::this_thread::yield();
  PS_CHECK(empty(root));
  return 0;
}
int cross_context_release() {
  Fixture first, second;
  auto a = first.context(true), b = second.context();
  auto a_root = take(a->resource_budget());
  auto b_root = take(b->resource_budget());
  first.probe->self_release = second.probe->self_release = 0;
  first.probe->context = b;
  second.probe->context = a;
  first.probe->release_barrier = second.probe->release_barrier =
      std::make_shared<ReleaseBarrier>();
  auto pa = take(a->prepare(first.plan));
  auto pb = take(b->prepare(second.plan));
  auto ra = take(a->submit(pa)), rb = take(b->submit(pb));
  const bool started = first.entered(1) && second.entered(1);
  pa = {};
  pb = {};
  ra = {};
  rb = {};
  a.reset();
  b.reset();
  first.open();
  second.open();
  bool released = true;
  for (const auto& probe : {first.probe, second.probe}) {
    std::unique_lock<std::mutex> lock(probe->mutex);
    released &= probe->changed.wait_for(lock, timeout,
                                        [&] { return probe->released[0]; });
  }
  PS_CHECK(started && released);
  PS_CHECK(first.probe->context.expired() && second.probe->context.expired());
  const auto deadline = Clock::now() + timeout;
  while ((!empty(a_root) || !empty(b_root)) && Clock::now() < deadline)
    std::this_thread::yield();
  PS_CHECK(empty(a_root) && empty(b_root));
  return 0;
}
int reuse_after_overflow(bool preparing) {
  Fixture fixture;
  auto context = fixture.context();
  auto root = take(context->resource_budget());
  const auto baseline = root.statistics().live[ps::ResourceKind::Host];
  std::vector<ps::PreparedPlan> prepared;
  prepared.push_back(take(context->prepare(fixture.plan)));
  const auto preparation_bytes =
      root.statistics().live[ps::ResourceKind::Host] - baseline;
  const auto preparation_peak =
      root.statistics().peak[ps::ResourceKind::Host] - baseline;
  std::uint64_t run_bytes;
  {
    auto run = take(context->submit(prepared[0]));
    const bool started = fixture.entered(1);
    run_bytes = root.statistics().peak[ps::ResourceKind::Host] - baseline -
                preparation_bytes;
    fixture.open();
    PS_REQUIRE_OK(run.join());
    PS_CHECK(started);
  }
  {
    std::lock_guard<std::mutex> lock(fixture.probe->mutex);
    fixture.probe->entered = 0;
    fixture.probe->invoke_open = false;
  }
  std::vector<ps::RunHandle> runs;
  for (unsigned i = 0; i < 4; ++i) {
    if (i)
      prepared.push_back(take(context->prepare(fixture.plan)));
    runs.push_back(take(context->submit(prepared[i])));
  }
  const bool started = fixture.entered(4);
  fixture.open();
  for (const auto& run : runs)
    PS_REQUIRE_OK(run.join());
  runs.clear();
  prepared.resize(preparing ? 0 : 1);
  const auto retained = baseline + (preparing ? 0 : preparation_bytes);
  const auto required = preparing ? preparation_peak : run_bytes;
  const auto capacity =
      ps::ResourceCapacity::host(host_limit - retained - required -
                                 ps::ResourceBudget::lease_metadata_bytes());
  ps::ResourceLease occupied;
  const auto deadline = Clock::now() + timeout;
  // Provider release can still be on a coordinator stack. Once only completed
  // overflow slots remain, there is room for this external reservation.
  do {
    auto lease = root.reserve(capacity);
    if (lease.ok())
      occupied = lease.take_value();
    else
      std::this_thread::yield();
  } while (!occupied.valid() && Clock::now() < deadline);
  bool reused = false;
  do {
    if (preparing) {
      auto next = context->prepare(fixture.plan);
      reused = next.ok();
      if (!reused)
        PS_CHECK(next.status().code == ps::ErrorCode::ResourceExhausted);
    } else {
      auto next = context->submit(prepared[0]);
      if (next.ok()) {
        PS_REQUIRE_OK(next.value().join());
        reused = true;
      } else {
        PS_CHECK(next.status().code == ps::ErrorCode::ResourceExhausted);
      }
    }
    if (!reused)
      std::this_thread::yield();
  } while (!reused && Clock::now() < deadline);
  PS_CHECK(started && occupied.valid() && reused);
  occupied = {};
  prepared.clear();
  context.reset();
  PS_CHECK(empty(root));
  return 0;
}
int thread_exit_reentry(bool preparing) {
  Fixture fixture;
  auto context = fixture.context();
  auto root = take(context->resource_budget());
  fixture.probe->exit_release = 2;
  fixture.probe->thread_exit = [&] {
    {
      std::unique_lock<std::mutex> lock(fixture.probe->mutex);
      fixture.probe->exit_entered = true;
      fixture.probe->changed.notify_all();
      if (!fixture.probe->changed.wait_for(
              lock, timeout, [&] { return fixture.probe->exit_open; }))
        std::terminate();
    }
    // One-shot serve() has returned, but this thread has not exited. Reaping
    // it while holding the Context mutex would deadlock this legal reentry.
    auto prepared = context->prepare(fixture.plan);
    if (!prepared.ok())
      std::terminate();
  };
  std::vector<ps::PreparedPlan> prepared;
  std::vector<ps::RunHandle> runs;
  for (unsigned i = 0; i < 3; ++i) {
    prepared.push_back(take(context->prepare(fixture.plan)));
    runs.push_back(take(context->submit(prepared.back())));
  }
  const bool started = fixture.entered(3);
  auto retained = prepared[0];
  prepared.clear();
  runs.clear();
  fixture.open();
  {
    std::unique_lock<std::mutex> lock(fixture.probe->mutex);
    if (!fixture.probe->changed.wait_for(
            lock, timeout, [&] { return fixture.probe->exit_entered; }))
      std::terminate();
  }
  auto admission = std::async(std::launch::async, [&] {
    if (preparing)
      return context->prepare(fixture.plan).ok();
    auto next = context->submit(retained);
    return next.ok() && next.value().join().ok();
  });
  const bool waited = admission.wait_for(std::chrono::milliseconds(30)) ==
                      std::future_status::timeout;
  {
    std::lock_guard<std::mutex> lock(fixture.probe->mutex);
    fixture.probe->exit_open = true;
  }
  fixture.probe->changed.notify_all();
  if (admission.wait_for(timeout) != std::future_status::ready) {
    std::fputs("coordinator thread-exit reentry timed out\n", stderr);
    std::terminate();
  }
  PS_CHECK(started && waited && admission.get());
  fixture.probe->thread_exit = {};
  retained = {};
  context.reset();
  PS_CHECK(empty(root));
  return 0;
}
int cross_context_thread_exit() {
  Fixture first, second;
  auto a = first.context(true), b = second.context();
  auto a_root = take(a->resource_budget());
  auto b_root = take(b->resource_budget());
  auto barrier = std::make_shared<ReleaseBarrier>();
  for (auto* fixture : {&first, &second}) {
    fixture->probe->exit_release = 2;
    fixture->probe->thread_exit = [&, fixture] {
      barrier->wait();
      auto& other = fixture == &first ? second : first;
      auto& target = fixture == &first ? b : a;
      // Both one-shot threads are idle in their TLS destructors. Internal
      // admission must leave them tracked, rather than join each other.
      if (!target->prepare(other.plan).ok())
        std::terminate();
      {
        std::lock_guard<std::mutex> lock(fixture->probe->mutex);
        fixture->probe->exit_done = true;
      }
      fixture->probe->changed.notify_all();
    };
  }
  std::vector<ps::PreparedPlan> prepared;
  std::vector<ps::RunHandle> runs;
  for (unsigned i = 0; i < 3; ++i) {
    prepared.push_back(take(a->prepare(first.plan)));
    runs.push_back(take(a->submit(prepared.back())));
    prepared.push_back(take(b->prepare(second.plan)));
    runs.push_back(take(b->submit(prepared.back())));
  }
  const bool started = first.entered(3) && second.entered(3);
  prepared.clear();
  runs.clear();
  first.open();
  second.open();
  for (const auto& probe : {first.probe, second.probe}) {
    std::unique_lock<std::mutex> lock(probe->mutex);
    if (!probe->changed.wait_for(lock, timeout,
                                 [&] { return probe->exit_done; })) {
      std::fputs("cross-Context thread-exit reentry timed out\n", stderr);
      std::terminate();
    }
  }
  PS_CHECK(started);
  a.reset();
  b.reset();
  first.probe->thread_exit = second.probe->thread_exit = {};
  PS_CHECK(empty(a_root) && empty(b_root));
  return 0;
}
// A temporary observer may reenter the host from a TLS destructor while its
// coordinator is closing the lane. The context must not try to reap that slot.
int observer_thread_exit_reentry() {
  Fixture fixture;
  auto context = fixture.context();
  auto prep = take(context->prepare(fixture.plan));
  ps::ExecutionOptions options;
  auto& probe = *fixture.probe;
  options.on_call_retired = [&](const auto&) {
    static thread_local ThreadExit on_exit;
    on_exit.callback = [&] {
      if (!context->prepare(fixture.plan).ok())
        std::terminate();
      std::lock_guard<std::mutex> lock(probe.mutex);
      probe.exit_done = true;
      probe.changed.notify_all();
    };
  };
  auto first = take(context->submit(prep)),
       second = take(context->submit(prep));
  auto third = take(context->submit(prep, {}, {}, options));
  PS_CHECK(fixture.entered(3));
  fixture.open();
  PS_REQUIRE_OK(first.join());
  PS_REQUIRE_OK(second.join());
  PS_REQUIRE_OK(third.join());
  std::unique_lock<std::mutex> lock(probe.mutex);
  PS_CHECK(
      probe.changed.wait_for(lock, timeout, [&] { return probe.exit_done; }));
  return 0;
}
// Returned and observed values may escape the Frame. Unobserved intermediate
// tiles must remain page aligned, initially zero, and live through each read.
int intermediate_chain() {
  constexpr unsigned length = 260;
  struct Probe {
    mutable unsigned invoked = 0;
    ps::CancellationSource* cancel = nullptr;
    unsigned fail_at = 0;
    mutable std::array<std::uint64_t, length> input_ids{};
  } probe;
  auto registry = std::make_shared<ps::OperationRegistry>();
  for (unsigned ports : {0U, 1U}) {
    auto op =
        ps::test::fixed_fixture::operation(ports ? "step" : "start", ports);
    op.lower = [lower = op.lower](const ps::OperationLowering& q) {
      auto program = take(lower(q));
      program.program.calls[0].returns = program.outputs;
      check(ps::physical::finalize_program(&program.program));
      return ps::Result<ps::OperationProgram>(std::move(program));
    };
    op.prepare_kernel = [&probe](const auto&, const auto&, const auto&,
                                 const auto&, const auto*) {
      ps_prepared_kernel_v8 kernel{};
      kernel.struct_size = sizeof(kernel);
      kernel.abi_version = 8;
      kernel.context = &probe;
      kernel.release = [](const void*) {};
      kernel.invoke_cpu = [](const ps_kernel_invocation_v8* inv,
                             ps_kernel_status_v8* status) {
        const auto& state = *static_cast<const Probe*>(inv->prepared_context);
        const auto index = state.invoked++;
        if (state.cancel && index == length / 2)
          state.cancel->cancel();
        const auto& out = inv->outputs[0];
        auto* bytes = static_cast<std::uint8_t*>(out.allocation);
        if (index == state.fail_at ||
            reinterpret_cast<std::uintptr_t>(bytes) %
                ps::host_page_alignment() ||
            !std::all_of(bytes, bytes + out.bytes,
                         [](auto byte) { return byte == 0; })) {
          *status = ps::kernel_failure(ps::ErrorCode::OperationFailed,
                                       "invalid or rejected output");
          return;
        }
        if (inv->input_count) {
          state.input_ids[index] = inv->input_object_ids[0];
          const auto& in = inv->inputs[0];
          bytes[out.byte_offset] =
              static_cast<const std::uint8_t*>(in.allocation)[in.byte_offset] +
              1;
        }
        *status = {};
      };
      return ps::Result<ps_prepared_kernel_v8>(kernel);
    };
    check(registry->register_operation(std::move(op)));
  }
  check(registry->freeze());
  ps::WorkflowDocument doc;
  doc.nodes = {{1, "start", {}, {}}};
  for (unsigned i = 1; i < length; ++i)
    doc.nodes.push_back(
        {i + 1, "step", {ps::WorkflowNodeOutput{i, "out0"}}, {}});
  doc.outputs = {{"out", length, "out0"}};
  ps::GraphContext graph(doc);
  auto plan = take(ps::Compiler(registry).compile(graph));
  auto providers = physical_providers();
  ps::ResourceBudget root;
  ps::ResultRef escaped;
  {
    ps::ExecutionContextConfig config;
    config.cpu_workers = 1;
    config.maximum_live_bytes =
        plan.plan->program().blocks.front().reservation.outputs[0];
    {
      auto insufficient = config;
      --insufficient.maximum_live_bytes;
      ps::ExecutionContext limited(registry, insufficient, providers,
                                   "physical");
      auto executable = take(limited.prepare(*plan.plan));
      auto rejected = take(limited.submit(executable));
      PS_CHECK(
          rejected.join().status().code == ps::ErrorCode::ResourceExhausted &&
          !probe.invoked && !rejected.observation().snapshot().submitted_tasks);
    }
    ps::ExecutionContext context(registry, config, providers, "physical");
    root = take(context.resource_budget());
    auto prepared = take(context.prepare(*plan.plan));
    std::uint64_t first_id = 0;
    enum class RunMode { Normal, Fail, Cancel, Observe };
    for (auto mode :
         {RunMode::Normal, RunMode::Fail, RunMode::Cancel, RunMode::Observe}) {
      ps::CancellationSource cancel;
      probe.cancel = mode == RunMode::Cancel ? &cancel : nullptr;
      probe.invoked = 0;
      probe.fail_at = mode == RunMode::Fail ? length / 2 : length;
      ps::ExecutionOptions options;
      std::vector<std::uint64_t> observed;
      if (mode == RunMode::Observe) {
        options.on_call_retired = [&](const ps::CallRecord& record) {
          if (record.values.size() != 1)
            throw std::runtime_error("missing chain export");
          observed.push_back(record.values.begin()->second.object_id());
          if (record.call == 1)
            escaped = record.values.begin()->second;
        };
      }
      auto handle = take(context.submit(prepared, {}, cancel.token(), options));
      auto result = handle.join();
      const auto memory = handle.observation().snapshot().memory;
      if (mode == RunMode::Cancel || mode == RunMode::Fail) {
        PS_CHECK(memory.live_bytes_by_domain[0] == 0 &&
                 memory.reserved_bytes_by_domain[0] == 0);
      }
      if (mode == RunMode::Cancel) {
        PS_CHECK(result.status().code == ps::ErrorCode::Cancelled &&
                 probe.invoked == length / 2 + 1);
        continue;
      }
      if (mode == RunMode::Fail) {
        PS_CHECK(result.status().code == ps::ErrorCode::OperationFailed &&
                 probe.invoked == length / 2 + 1);
        continue;
      }
      PS_REQUIRE_OK(result);
      PS_CHECK(probe.invoked == length);
      const auto& out = result.value().results.at("out");
      std::uint8_t v = 0;
      check(out.read_tensor(take(out.descriptor()), 0, {0}, &v, 1));
      PS_CHECK(v == static_cast<std::uint8_t>(length - 1));
      if (mode == RunMode::Normal) {
        first_id = out.object_id();
      } else {
        PS_CHECK(observed.size() == length &&
                 observed.back() == out.object_id() &&
                 out.object_id() != first_id &&
                 std::equal(observed.begin(), observed.end() - 1,
                            probe.input_ids.begin() + 1));
      }
    }
  }
  std::uint8_t v = 0;
  check(escaped.read_tensor(take(escaped.descriptor()), 0, {0}, &v, 1));
  PS_CHECK(v == 1);
  escaped = {};
  PS_CHECK(empty(root));
  return 0;
}
int serial_cpu_delivery() {
  struct Entry {
    mutable std::thread::id invoked;
    std::promise<void>* finished = nullptr;
  } first, second;
  std::promise<void> finished;
  auto signal = finished.get_future();
  second.finished = &finished;
  auto registry = std::make_shared<ps::OperationRegistry>();
  for (auto* entry : {&first, &second}) {
    const bool bounded = entry == &first;
    auto op = ps::test::fixed_fixture::operation(
        bounded ? "test.bounded" : "test.ordinary", bounded ? 0 : 1);
    op.prepare_kernel = [entry](const auto&, const auto&, const auto&,
                                const auto&, const auto*) {
      ps_prepared_kernel_v8 kernel{};
      kernel.struct_size = sizeof(kernel);
      kernel.abi_version = 8;
      kernel.context = entry;
      kernel.release = [](const void*) {};
      kernel.invoke_cpu = [](const ps_kernel_invocation_v8* inv,
                             ps_kernel_status_v8* status) {
        const auto& state = *static_cast<const Entry*>(inv->prepared_context);
        state.invoked = std::this_thread::get_id();
        auto* dst = static_cast<std::uint8_t*>(inv->outputs[0].allocation) +
                    inv->outputs[0].byte_offset;
        for (unsigned i = 0; i < 4; ++i)
          dst[i] =
              inv->input_count
                  ? 1 + static_cast<const std::uint8_t*>(
                            inv->inputs[0]
                                .allocation)[inv->inputs[0].byte_offset + i]
                  : i;
        if (state.finished)
          state.finished->set_value();
        *status = {};
      };
      return ps::Result<ps_prepared_kernel_v8>(kernel);
    };
    if (bounded)
      op = ps::plugin_internal::bounded_cpu_operation(std::move(op));
    check(registry->register_operation(std::move(op)));
  }
  check(registry->freeze());
  ps::WorkflowDocument doc;
  doc.nodes = {{1, "test.bounded", {}, {}},
               {2, "test.ordinary", {ps::WorkflowNodeOutput{1, "out0"}}, {}}};
  doc.outputs = {{"result", 2, "out0"}};
  ps::GraphContext graph(doc);
  auto plan = take(ps::Compiler(registry).compile(graph, {}));
  auto providers = physical_providers();
  ps::ExecutionContextConfig config;
  config.cpu_workers = 1;
  ps::ExecutionContext context(registry, config, providers, "physical");
  auto prepared = take(context.prepare(*plan.plan));
  ps::ExecutionOptions options;
  std::vector<ps::physical::Id> retired;
  options.trace_capacity = 2;
  options.on_call_retired = [&](const ps::CallRecord& r) {
    if (r.call == 0 && signal.wait_for(timeout) != std::future_status::ready)
      throw std::runtime_error("retirement blocked the successor");
    retired.push_back(r.call);
  };
  auto run = take(context.submit(prepared, {}, {}, options));
  auto result = take(run.join());
  const char* mode = std::getenv("PHOTOSPIDER_PHYSICAL_INLINE_CPU");
  const bool uses_coordinator = !mode || std::string_view(mode) == "bounded" ||
                                std::string_view(mode) == "serial";
  PS_CHECK((first.invoked != second.invoked) == uses_coordinator);
  PS_CHECK(retired == std::vector<ps::physical::Id>({0, 1}) &&
           result.diagnostics.completed_tasks == 2 &&
           result.diagnostics.task_timing_count == 2);
  auto value = result.results.at("result");
  std::uint8_t sample = 0;
  check(value.read_tensor(take(value.descriptor()), 0, {3}, &sample, 1));
  PS_CHECK(sample == 4);
  return 0;
}
int reprepare_indexed_inputs() {
  auto registry = std::make_shared<ps::OperationRegistry>();
  check(registry->register_operation(
      ps::test::fixed_fixture::operation("indexed_increment", 1)));
  check(registry->freeze());
  const auto schema = ps::test::fixed_fixture::schema();
  ps::WorkflowDocument doc;
  doc.inputs = {
      {1, "data", std::make_shared<const ps::SchemaTemplate>(schema)}};
  doc.nodes = {{1, "indexed_increment", {ps::WorkflowInputReference{1}}, {}}};
  doc.outputs = {{"sum", 1, "out0"}};
  ps::GraphContext graph(doc);
  auto compiled = take(ps::Compiler(registry).compile(graph));
  auto providers = physical_providers();
  ps::ExecutionContext context(registry, {}, providers, "physical");

  ps::ResourceBudget input_budget;
  auto builder = take(ps::ResultBuilder::start(input_budget, schema, "data"));
  const std::uint8_t pixels[] = {2, 4, 6, 8};
  check(builder.publish_tensor(0, ps::Region::whole({4}), {pixels, 4}));
  ps::ExecutionBindings bindings;
  bindings.inputs = {{"data", take(builder.seal())}};

  for (unsigned i = 0; i < 3; ++i) {
    auto prepared = take(context.prepare(*compiled.plan));
    const auto before = input_budget.statistics().issued.work;
    auto result = take(take(context.submit(prepared, bindings)).join());
    const auto charged = input_budget.statistics().issued.work - before;
    // A rank-one lookup costs two work units. A loaded provider also receives
    // a separately validated submission from the host.
    PS_CHECK(charged == (physical_module ? 4U : 2U));
    const auto& output = result.results.at("sum");
    std::uint8_t value = 0;
    check(output.read_tensor(take(output.descriptor()), 0, {3}, &value, 1));
    PS_CHECK(value == 9);
  }
  // Rebinding a Plan with identical geometry and input names must still
  // check a different declared schema against the retained publication.
  auto different = schema;
  different.tensors[0].key = "another-member";
  doc.inputs[0].result_schema =
      std::make_shared<const ps::SchemaTemplate>(different);
  ps::GraphContext other_graph(doc);
  auto other = take(ps::Compiler(registry).compile(other_graph));
  auto prepared = take(context.prepare(*other.plan));
  auto invalid = context.submit(prepared, bindings);
  PS_CHECK(!invalid.ok() &&
           invalid.status().code == ps::ErrorCode::TypeMismatch);
  return 0;
}
// Keep a shared input live while independent tasks read different tiles of
// the other input. Replacing one source tile invalidates just its consumer.
int shared_input_range() {
  constexpr unsigned width = 257;
  auto registry = std::make_shared<ps::OperationRegistry>();
  auto row = ps::test::fixed_fixture::schema();
  row.tensors[0].descriptor.shape = {width};
  auto scalar = row;
  scalar.tensors[0].descriptor.shape = {1};
  auto op = ps::test::fixed_fixture::operation("shared_add", 2);
  op.reusable_tiles = true;
  op.traits.outputs[0].result_schema = row;
  op.lower =
      [](const ps::OperationLowering& q) -> ps::Result<ps::OperationProgram> {
    ps::OperationProgramBuilder builder(q);
    for (auto tile : q.requests[0].members.at(0)) {
      auto task = take(builder.add_task("increment", "increment-v1", {}));
      check(builder.read_input(task, 0, 0, (tile + 1) % width));
      check(builder.read_input(task, 1, 0, 0));
      check(builder.write_output(task, 0, 0, tile));
    }
    return builder.finish();
  };
  check(registry->register_operation(std::move(op)));
  check(registry->freeze());
  ps::WorkflowDocument doc;
  doc.inputs = {
      {1, "row", std::make_shared<const ps::SchemaTemplate>(row)},
      {2, "scalar", std::make_shared<const ps::SchemaTemplate>(scalar)}};
  doc.nodes = {{1,
                "shared_add",
                {ps::WorkflowInputReference{1}, ps::WorkflowInputReference{2}},
                {}}};
  doc.outputs = {{"sum", 1, "out0"}};
  ps::GraphContext graph(doc);
  ps::PlanningOptions planning;
  planning.tile_extent = 1;
  auto compiled = take(ps::Compiler(registry).compile(graph, planning));
  auto providers = physical_providers();
  for (bool cache : {false, true}) {
    ps::ExecutionContextConfig config;
    config.cpu_workers = 4;
    config.tile_cache_bytes = cache ? 1U << 20 : 0;
    ps::ExecutionContext context(registry, config, providers, "physical");
    auto prepared = take(context.prepare(*compiled.plan));
    std::vector<std::shared_ptr<const ps::CpuStorage>> previous(width);
    for (unsigned pass = 0; pass < 3; ++pass) {
      auto data =
          take(ps::ResultBuilder::start(ps::ResourceBudget{}, row, "row"));
      for (unsigned i = 0; i < width; ++i) {
        const auto v = static_cast<std::uint8_t>(i + (pass && i == width / 2));
        check(data.publish_tensor(0, ps::Region({{i, 1}}), {&v, 1}));
      }
      const auto bias = static_cast<std::uint8_t>(7 + (pass == 2));
      auto shared = take(
          ps::ResultBuilder::start(ps::ResourceBudget{}, scalar, "scalar"));
      check(shared.publish_tensor(0, ps::Region::whole({1}), {&bias, 1}));
      ps::ExecutionBindings inputs;
      inputs.inputs = {{"row", take(data.seal())},
                       {"scalar", take(shared.seal())}};
      auto result = take(take(context.submit(prepared, inputs)).join());
      const auto& sum = result.results.at("sum");
      auto descriptor = take(sum.descriptor());
      for (unsigned i = 0; i < width; ++i) {
        auto view =
            take(sum.acquire_tensor(descriptor, 0, ps::Region({{i, 1}})));
        auto span = take(view.affine_view());
        const auto source = (i + 1) % width;
        const auto expected = static_cast<std::uint8_t>(
            1 + bias + source + (pass && source == width / 2));
        std::uint8_t actual = 0;
        check(sum.read_tensor(descriptor, 0, {i}, &actual, 1));
        PS_CHECK(actual == expected);
        if (pass) {
          const bool reused = cache && pass == 1 && source != width / 2;
          PS_CHECK((span.storage() == previous[i]) == reused);
        }
        previous[i] = span.storage();
      }
    }
  }
  return 0;
}
// Two concurrent Runs use the same read geometry with different samples and
// ObjectIds. Both arrays must rotate together and be bound to the owning Run.
int concurrent_rotated_inputs() {
  constexpr unsigned width = 8;
  struct Inputs {
    std::array<std::array<std::uint64_t, 2>, 2> ids{};
    mutable ReleaseBarrier overlap;
  } inputs;
  auto registry = std::make_shared<ps::OperationRegistry>();
  auto schema = ps::test::fixed_fixture::schema();
  schema.tensors[0].descriptor.shape = {width};
  auto op = ps::test::fixed_fixture::operation("rotated", 2);
  op.traits.outputs[0].result_schema = schema;
  op.lower = [](const ps::OperationLowering& q) {
    ps::OperationProgramBuilder builder(q);
    for (auto tile : q.requests[0].members.at(0)) {
      auto task = take(builder.add_task("rotate", "rotate-v1", {}));
      for (unsigned i = 0; i < width; ++i) {
        const auto index = (tile + i) % width;
        check(builder.read_input(task, index % 2, 0, index));
      }
      check(builder.write_output(task, 0, 0, tile));
    }
    return builder.finish();
  };
  op.prepare_kernel = [&inputs](const auto&, const auto&, const auto&,
                                const auto&, const auto*) {
    ps_prepared_kernel_v8 kernel{};
    kernel.struct_size = sizeof(kernel);
    kernel.abi_version = 8;
    kernel.context = &inputs;
    kernel.release = [](const void*) {};
    kernel.invoke_cpu = [](const ps_kernel_invocation_v8* inv,
                           ps_kernel_status_v8* status) {
      const auto& expected = *static_cast<const Inputs*>(inv->prepared_context);
      const auto& out = inv->outputs[0];
      if (!out.tile_index)
        expected.overlap.wait();
      unsigned pass = 0;
      bool valid = inv->input_count == width;
      for (unsigned i = 0; valid && i < width; ++i) {
        const auto& read = inv->inputs[i];
        const auto sample =
            static_cast<const std::uint8_t*>(read.allocation)[read.byte_offset];
        if (!i)
          pass = sample / 32;
        const auto index = (out.tile_index + i) % width;
        valid = pass < 2 && read.port == index % 2 &&
                read.tile_index == index && read.layout->origin[0] == index &&
                sample == pass * 32 + index &&
                inv->input_object_ids[i] == expected.ids[pass][read.port];
      }
      static_cast<std::uint8_t*>(out.allocation)[out.byte_offset] =
          valid ? 1 + pass : 0;
      *status = {};
    };
    return ps::Result<ps_prepared_kernel_v8>(kernel);
  };
  check(registry->register_operation(std::move(op)));
  check(registry->freeze());
  ps::WorkflowDocument doc;
  const auto type = std::make_shared<const ps::SchemaTemplate>(schema);
  doc.inputs = {{1, "a", type}, {2, "b", type}};
  doc.nodes = {{1,
                "rotated",
                {ps::WorkflowInputReference{1}, ps::WorkflowInputReference{2}},
                {}}};
  doc.outputs = {{"out", 1, "out0"}};
  ps::PlanningOptions planning;
  planning.tile_extent = 1;
  ps::GraphContext graph(doc);
  auto plan = take(ps::Compiler(registry).compile(graph, planning));
  auto providers = physical_providers();
  ps::ExecutionContextConfig config;
  config.cpu_workers = 4;
  config.maximum_runs = 2;
  ps::ExecutionContext context(registry, config, providers, "physical");
  auto prepared = take(context.prepare(*plan.plan));
  std::array<ps::ExecutionBindings, 2> bindings;
  for (unsigned pass = 0; pass < 2; ++pass) {
    for (unsigned port = 0; port < 2; ++port) {
      auto name = port ? "b" : "a";
      auto builder =
          take(ps::ResultBuilder::start(ps::ResourceBudget{}, schema, name));
      for (unsigned x = 0; x < width; ++x) {
        const auto sample = static_cast<std::uint8_t>(pass * 32 + x);
        check(builder.publish_tensor(0, ps::Region({{x, 1}}), {&sample, 1}));
      }
      auto input = take(builder.seal());
      inputs.ids[pass][port] = input.object_id();
      bindings[pass].inputs.push_back({name, std::move(input)});
    }
  }
  auto first = take(context.submit(prepared, bindings[0]));
  auto second = take(context.submit(prepared, bindings[1]));
  unsigned pass = 0;
  for (auto* handle : {&first, &second}) {
    auto result = take(handle->join());
    const auto& out = result.results.at("out");
    auto facts = take(out.descriptor());
    for (unsigned x = 0; x < width; ++x) {
      std::uint8_t sample{};
      check(out.read_tensor(facts, 0, {x}, &sample, 1));
      PS_CHECK(sample == 1 + pass);
    }
    ++pass;
  }
  return 0;
}
int concurrent_unindexed_range_bindings() {
  constexpr unsigned width = 65;
  auto registry = std::make_shared<ps::OperationRegistry>();
  auto schema = ps::test::fixed_fixture::schema();
  schema.tensors[0].descriptor.shape = {width};
  auto op = ps::test::fixed_fixture::operation("range_increment", 1);
  op.traits.outputs[0].result_schema = schema;
  op.lower =
      [](const ps::OperationLowering& q) -> ps::Result<ps::OperationProgram> {
    ps::OperationProgramBuilder builder(q);
    for (auto tile : q.requests[0].members.at(0)) {
      auto task = builder.add_task("increment", "increment-v1", {});
      if (!task.ok())
        return ps::Result<ps::OperationProgram>(task.status());
      auto status = builder.read_input(task.value(), 0, 0, tile);
      if (status.ok())
        status = builder.write_output(task.value(), 0, 0, tile);
      if (!status.ok())
        return ps::Result<ps::OperationProgram>(status);
    }
    return builder.finish();
  };
  check(registry->register_operation(std::move(op)));
  check(registry->freeze());
  ps::WorkflowDocument doc;
  doc.inputs = {
      {1, "data", std::make_shared<const ps::SchemaTemplate>(schema)}};
  doc.nodes = {{1, "range_increment", {ps::WorkflowInputReference{1}}, {}}};
  doc.outputs = {{"sum", 1, "out0"}};
  ps::GraphContext graph(doc);
  ps::PlanningOptions planning;
  planning.tile_extent = 1;
  auto plan = take(ps::Compiler(registry).compile(graph, planning));
  auto providers = physical_providers();
  ps::ExecutionContextConfig config;
  config.cpu_workers = 2;
  config.maximum_runs = 2;
  auto context = std::make_unique<ps::ExecutionContext>(registry, config,
                                                        providers, "physical");
  PS_CHECK(plan.plan->program().tasks.size() == width);
  auto prepared = take(context->prepare(*plan.plan));
  auto unused = take(context->prepare(*plan.plan));
  // Keep the Context allocation alive across both plan releases below.
  auto anchor = take(context->prepare(*plan.plan));
  std::array<std::future<ps::ExecutionResult>, 2> runs;
  std::promise<void> start;
  auto gate = start.get_future().share();
  for (unsigned i = 0; i < runs.size(); ++i) {
    auto builder =
        take(ps::ResultBuilder::start(ps::ResourceBudget{}, schema, "data"));
    // Reverse publication order forces checked window lookup even though the
    // sealed DirectTiles result covers every tile of this range.
    for (unsigned x = width; x-- > 0;) {
      const auto value = static_cast<std::uint8_t>(x + 40 * i);
      check(builder.publish_tensor(0, ps::Region({{x, 1}}), {&value, 1}));
    }
    ps::ExecutionBindings bindings;
    bindings.inputs = {{"data", take(builder.seal())}};
    runs[i] = std::async(std::launch::async, [&context, &prepared, gate,
                                              bindings = std::move(bindings)] {
      gate.get();
      return take(take(context->submit(prepared, bindings)).join());
    });
  }
  start.set_value();
  for (unsigned i = 0; i < runs.size(); ++i) {
    auto result = runs[i].get();
    const auto& output = result.results.at("sum");
    auto facts = take(output.descriptor());
    for (unsigned x = 0; x < width; ++x) {
      std::uint8_t value{};
      check(output.read_tensor(facts, 0, {x}, &value, 1));
      PS_CHECK(value == x + 40 * i + 1);
    }
  }
  const auto root = take(context->resource_budget());
  context.reset();
  const auto both = root.statistics().allocated_metadata_bytes;
  unused = {};
  const auto active = root.statistics().allocated_metadata_bytes;
  prepared = {};
  const auto neither = root.statistics().allocated_metadata_bytes;
  std::vector<ps::Region> directory;
  directory.reserve(width);
  std::vector<ps::RegionDimension> axis;
  axis.reserve(1);
  const auto geometry = directory.capacity() * sizeof(ps::Region) +
                        width * axis.capacity() * sizeof(ps::RegionDimension);
  PS_CHECK(active - neither == both - active + geometry);
  anchor = {};
  return 0;
}
int independent_tile_runs(unsigned queue_capacity, unsigned mode, bool chain) {
  constexpr unsigned tile_count = 35;
  const bool cancel = mode == 1 || mode >= 5;
  auto probe = std::make_shared<Probe>();
  auto registry = std::make_shared<ps::OperationRegistry>();
  const bool failure = mode == 2 || mode == 3;
  probe->fail = failure;
  probe->gate_last_producer = mode == 4;
  probe->fail_consumer = mode == 3;
  auto op = operation(probe);
  op.traits.outputs.front().result_schema->tensors.front().descriptor.shape = {
      tile_count};
  op.lower =
      [](const ps::OperationLowering& q) -> ps::Result<ps::OperationProgram> {
    ps::OperationProgramBuilder builder(q);
    for (auto index : q.requests[0].members.at(0)) {
      auto task = builder.add_task("increment", "increment-v1", {}, {64, 0, 0});
      if (!task.ok())
        return ps::Result<ps::OperationProgram>(task.status());
      if (!q.inputs.empty()) {
        auto read = builder.read_input(task.value(), 0, 0, index);
        if (!read.ok())
          return ps::Result<ps::OperationProgram>(read);
      }
      auto status = builder.write_output(task.value(), 0, 0, index);
      if (!status.ok())
        return ps::Result<ps::OperationProgram>(status);
    }
    return builder.finish();
  };
  // One prepared context per tile, with no teardown gates.
  op.prepare_kernel = [probe](const auto&, const auto&, const auto&,
                              const auto&, const ps_native_gpu_service_v2*)
      -> ps::Result<ps_prepared_kernel_v8> {
    ps_prepared_kernel_v8 kernel{};
    kernel.struct_size = sizeof(kernel);
    kernel.abi_version = 8;
    kernel.context = new std::shared_ptr<Probe>(probe);
    kernel.release = [](const void* ptr) {
      delete static_cast<const std::shared_ptr<Probe>*>(ptr);
    };
    kernel.invoke_cpu = [](const ps_kernel_invocation_v8* inv,
                           ps_kernel_status_v8* status) {
      auto& state =
          **static_cast<const std::shared_ptr<Probe>*>(inv->prepared_context);
      auto index = inv->outputs[0].tile_index;
      auto* scratch = static_cast<std::uint8_t*>(inv->scratch[0].allocation);
      scratch[0] = static_cast<std::uint8_t>(index);
      std::unique_lock<std::mutex> lock(state.mutex);
      ++state.entered;
      state.changed.notify_all();
      if (!state.changed.wait_for(lock, timeout,
                                  [&] { return state.invoke_open; })) {
        *status = ps::kernel_failure(ps::ErrorCode::OperationFailed);
        return;
      }
      if (inv->cancellation.is_cancelled(inv->cancellation.context)) {
        ++state.cancelled_in_kernel;
        *status = ps::kernel_failure(ps::ErrorCode::Cancelled);
        return;
      }
      const bool consumer = inv->input_count != 0;
      if (state.gate_last_producer) {
        if (consumer && !index) {
          state.consumer_entered = true;
          state.changed.notify_all();
        } else if (!consumer && index + 1 == tile_count &&
                   !state.changed.wait_for(
                       lock, timeout, [&] { return state.consumer_entered; })) {
          *status = ps::kernel_failure(ps::ErrorCode::Internal);
          return;
        }
      }
      if (state.fail && index < 2 && state.fail_consumer == consumer) {
        *status = ps::kernel_failure(ps::ErrorCode::OperationFailed);
        return;
      }
      if (consumer) {
        const auto& in = inv->inputs[0];
        if (static_cast<const std::uint8_t*>(in.allocation)[in.byte_offset] !=
            index) {
          *status = ps::kernel_failure(ps::ErrorCode::Internal);
          return;
        }
      }
      const auto& out = inv->outputs[0];
      if (scratch[0] != index || !out.layout || out.port != 0 ||
          out.layout->rank != 1 || out.layout->shape[0] != 1 ||
          out.layout->origin[0] != index || out.layout->strides[0] != 1) {
        *status = ps::kernel_failure(ps::ErrorCode::Internal);
        return;
      }
      static_cast<std::uint8_t*>(
          inv->outputs[0].allocation)[inv->outputs[0].byte_offset] =
          scratch[0] + consumer;
      *status = {};
    };
    return ps::Result<ps_prepared_kernel_v8>(kernel);
  };
  auto doc = document();
  if (chain) {
    auto consumer = op;
    consumer.key = "consume_tiles";
    consumer.traits.input_count = 1;
    consumer.traits.input_schema =
        ps::test::fixed_fixture::operation("consume_tiles", 1)
            .traits.input_schema;
    check(registry->register_operation(std::move(consumer)));
    doc.nodes.push_back(
        {2, "consume_tiles", {ps::WorkflowNodeOutput{1, "out0"}}, {}});
    doc.outputs = {{"value", 2, "out0"}};
  }
  check(registry->register_operation(std::move(op)));
  check(registry->freeze());
  ps::GraphContext graph(doc);
  ps::PlanningOptions planning;
  planning.tile_extent = 1;
  auto plan = take(ps::Compiler(registry).compile(graph, planning));
  auto providers = physical_providers();
  ps::ExecutionContextConfig config;
  config.cpu_workers = 2;
  config.maximum_queued_tasks = queue_capacity;
  ps::ExecutionContext context(registry, config, providers, "physical");
  auto prepared = take(context.prepare(*plan.plan));
  ps::ExecutionOptions options;
  options.maximum_parallelism = 2;
  const auto total_tasks = tile_count * (chain ? 2 : 1);
  options.trace_capacity = total_tasks;
  using Retired = std::pair<ps::physical::Id, ps::CallOutcome>;
  std::array<std::vector<Retired>, 2> retired;
  std::array<ps::physical::Id, 2> failed_tasks{ps::physical::none,
                                               ps::physical::none};
  std::array<ps::RunHandle, 2> runs;
  const auto run_count = mode >= 4 ? 1U : 2U;
  ps::CancellationSource external, second;
  ps::CancellationToken token;
  if (mode == 5)
    token = external.token();
  if (mode == 6)
    token = take(
        ps::CancellationToken::combine({second.token(), external.token()}));

  for (std::size_t i = 0; i < run_count; ++i) {
    options.on_call_retired = [&, i](const ps::CallRecord& call) {
      retired[i].emplace_back(call.call, call.outcome);
      if (call.outcome == ps::CallOutcome::Failed)
        failed_tasks[i] = call.failed_task;
    };
    runs[i] = take(context.submit(prepared, {}, token, options));
  }
  {
    std::unique_lock<std::mutex> lock(probe->mutex);
    PS_CHECK(probe->changed.wait_for(lock, timeout,
                                     [&] { return probe->entered >= 2; }));
    if (mode == 5 || mode == 6)
      external.cancel();
    else if (cancel)
      runs[0].request_cancel();
    probe->invoke_open = true;
  }
  probe->changed.notify_all();
  for (std::size_t i = 0; i < run_count; ++i) {
    auto result = runs[i].join();
    auto stats = runs[i].observation().snapshot();
    PS_CHECK(stats.completed_tasks == stats.submitted_tasks &&
             !stats.backends[0].inflight &&
             stats.backends[0].peak_inflight <= 2);
    if (cancel && !i) {
      PS_CHECK(result.status().code == ps::ErrorCode::Cancelled);
      if (mode >= 5)
        PS_CHECK(probe->cancelled_in_kernel > 0);
      continue;
    }
    if (failure) {
      const auto call = static_cast<ps::physical::Id>(mode == 3);
      std::vector<ps::ExecutionTaskTiming> trace(stats.task_timing_count);
      PS_CHECK(runs[i].observation().copy_task_timings(
                   trace.data(), trace.size()) == trace.size());
      auto lowest = ps::physical::none;
      for (const auto& timing : trace)
        if (timing.call == call &&
            timing.status == ps::ErrorCode::OperationFailed)
          lowest = std::min(lowest, timing.task);
      PS_CHECK(lowest != ps::physical::none &&
               result.status().code == ps::ErrorCode::OperationFailed &&
               result.status().detail.task_id == lowest &&
               failed_tasks[i] == lowest);
      PS_CHECK(retired[i].size() == call + 1 &&
               retired[i].back() == Retired(call, ps::CallOutcome::Failed));
      if (call)
        PS_CHECK(retired[i].front() == Retired(0, ps::CallOutcome::Succeeded));
      continue;
    }
    PS_REQUIRE_OK(result);
    PS_CHECK(stats.completed_tasks == total_tasks &&
             stats.task_timing_count == total_tasks);
    std::vector<ps::ExecutionTaskTiming> trace(stats.task_timing_count);
    PS_CHECK(runs[i].observation().copy_task_timings(
                 trace.data(), trace.size()) == total_tasks);
    std::sort(trace.begin(), trace.end(), [](const auto& a, const auto& b) {
      return a.submission < b.submission;
    });
    for (std::size_t n = 0; n < trace.size(); ++n) {
      const auto& t = trace[n];
      PS_CHECK(t.ready_ns <= t.submit_ns && t.submit_ns <= t.cpu_start_ns &&
               t.cpu_start_ns <= t.completion_ns &&
               t.completion_ns <= t.consumed_ns);
      PS_CHECK(t.lane_wait_ns <= t.submit_ns - t.ready_ns &&
               t.context_wait_ns <= t.submit_ns - t.ready_ns - t.lane_wait_ns);
      PS_CHECK(t.submit_ns - t.ready_ns ==
               t.lane_wait_ns + t.context_wait_ns + t.coordinator_delay_ns);
      if (n) {
        PS_CHECK(t.submission == trace[n - 1].submission + 1);
        if (!chain)
          PS_CHECK(trace[n - 1].task < t.task);
      }
    }
    const char* group = std::getenv("PHOTOSPIDER_PHYSICAL_CPU_GROUP");
    const char* ready = std::getenv("PHOTOSPIDER_PHYSICAL_GROUP_READY");
    if (queue_capacity == 64 && group && std::atoi(group) >= 4 &&
        (!chain || (ready && std::string_view(ready) == "1")))
      PS_CHECK(stats.peak_active_tasks > stats.backends[0].peak_inflight);
    PS_CHECK(retired[i].size() == (chain ? 2U : 1U));
    for (std::size_t n = 0; n < retired[i].size(); ++n)
      PS_CHECK(retired[i][n] == Retired(n, ps::CallOutcome::Succeeded));
    auto out = result.value().results.at("value");
    auto facts = take(out.descriptor());
    for (unsigned x = 0; x < tile_count; ++x) {
      std::uint8_t byte = 0;
      check(out.read_tensor(facts, 0, {x}, &byte, 1));
      PS_CHECK(byte == x + chain);
    }
  }
  if (chain && mode == 0 && queue_capacity == 3) {
    ps::TileRequest request;
    request.members[0] = take(ps::TileSet::range(ps::ResourceBudget{}, 0, 2));
    auto selected = take(plan.plan->select_outputs({{"value", request}}));
    const auto& program = selected.program();
    PS_CHECK(program.tasks.size() == 4);
    const auto bytes = program.blocks[0].reservation.outputs[0] + 2 * 64;
    config.cpu_workers = 4;
    ps::ExecutionOptions budget_options;
    budget_options.maximum_parallelism = 4;
    for (bool sufficient : {true, false}) {
      config.maximum_live_bytes = sufficient ? bytes : bytes - 1;
      ps::ExecutionContext limited(registry, config, providers, "physical");
      auto executable = take(limited.prepare(selected));
      {
        std::lock_guard<std::mutex> lock(probe->mutex);
        probe->entered = 0;
        probe->invoke_open = !sufficient;
      }
      auto handle = take(limited.submit(executable, {}, {}, budget_options));
      bool concurrent = false;
      if (sufficient) {
        std::unique_lock<std::mutex> lock(probe->mutex);
        concurrent = probe->changed.wait_for(
            lock, timeout, [&] { return probe->entered == 2; });
        probe->invoke_open = true;
        lock.unlock();
        probe->changed.notify_all();
      }
      auto finished = handle.join();
      const auto observed = handle.observation().snapshot();
      if (sufficient) {
        PS_REQUIRE_OK(finished);
        PS_CHECK(concurrent && observed.completed_tasks == 4 &&
                 observed.memory.peak_reserved_bytes_by_domain[0] == bytes);
      } else {
        PS_CHECK(!finished.ok() &&
                 finished.status().code == ps::ErrorCode::ResourceExhausted &&
                 !observed.submitted_tasks && !probe->entered &&
                 observed.last_block_admission_failure &&
                 observed.last_block_admission_failure->capacity
                         .requested[ps::ResourceKind::Payload] == bytes);
      }
    }
  }
  return 0;
}
int zeroed_host_outputs(std::uint64_t side, std::uint64_t extent,
                        unsigned repetitions) {
  auto registry = std::make_shared<ps::OperationRegistry>();
  auto op = ps::test::fixed_fixture::operation("lifetime", 0);
  auto& tensor = op.traits.outputs.front().result_schema->tensors.front();
  tensor.descriptor.shape = {side + 1, side + 2};
  tensor.layout.spatial = true;
  tensor.layout.channel_axis.reset();
  op.lower =
      [](const ps::OperationLowering& q) -> ps::Result<ps::OperationProgram> {
    ps::OperationProgramBuilder builder(q);
    for (auto index : q.requests[0].members.at(0)) {
      auto task = builder.add_task("zero-test", "zero-test-v1");
      if (!task.ok())
        return ps::Result<ps::OperationProgram>(task.status());
      auto status = builder.write_output(task.value(), 0, 0, index);
      if (!status.ok())
        return ps::Result<ps::OperationProgram>(status);
    }
    return builder.finish();
  };
  op.prepare_kernel =
      [](const auto&, const auto&, const auto&, const auto&,
         const ps_native_gpu_service_v2*) -> ps::Result<ps_prepared_kernel_v8> {
    ps_prepared_kernel_v8 kernel{};
    kernel.struct_size = sizeof(kernel);
    kernel.abi_version = 8;
    kernel.invoke_cpu = [](const ps_kernel_invocation_v8* inv,
                           ps_kernel_status_v8* status) {
      const auto& out = inv->outputs[0];
      auto* bytes = static_cast<std::uint8_t*>(out.allocation);
      if (!std::all_of(bytes, bytes + out.bytes,
                       [](auto value) { return value == 0; })) {
        *status = ps::kernel_failure(ps::ErrorCode::Internal);
        return;
      }
      for (std::uint64_t y = 0; y < out.layout->shape[0]; ++y)
        std::memset(bytes + out.byte_offset + y * out.layout->strides[0], 0xa5,
                    out.layout->shape[1]);
      *status = {};
    };
    return ps::Result<ps_prepared_kernel_v8>(kernel);
  };
  check(registry->register_operation(std::move(op)));
  check(registry->freeze());
  ps::GraphContext graph(document());
  ps::PlanningOptions planning;
  planning.tile_extent = extent;
  auto plan =
      take(ps::Compiler(registry).compile(graph, planning)).plan.value();
  auto providers = physical_providers();
  ps::ExecutionContextConfig config;
  config.cpu_workers = 2;
  ps::ExecutionContext context(registry, config, providers, "physical");
  auto prepared = take(context.prepare(plan));
  for (unsigned i = 0; i < repetitions; ++i) {
    auto run = take(context.submit(prepared));
    auto output = take(run.join()).results.at("value");
    auto facts = take(output.descriptor());
    auto grid =
        take(ps::TileGrid::from_schema(output.schema(), plan.tile_extent()));
    for (ps::TileIndex tile = 0; tile < grid.tile_count(); ++tile) {
      auto region = take(grid.region(tile));
      auto window = take(output.acquire_tensor(facts, 0, region));
      const auto span = take(window.affine_view());
      const auto bytes = span.storage()->bytes();
      std::vector<std::uint8_t> expected(bytes.size(), 0);
      const auto& dims = region.dimensions();
      for (auto y = dims[0].offset; y < dims[0].offset + dims[0].extent; ++y) {
        const auto offset = take(span.byte_address({y, dims[1].offset}));
        std::fill_n(expected.begin() + offset, dims[1].extent, 0xa5);
      }
      PS_CHECK(std::equal(expected.begin(), expected.end(), bytes.begin()));
    }
  }
  return 0;
}
int retained_owners() {
  Fixture fixture;
  fixture.open();
  auto context = fixture.context();
  auto root = take(context->resource_budget());
  auto prepared = take(context->prepare(fixture.plan));
  auto run = take(context->submit(prepared));
  auto result = take(run.join());
  context.reset();
  std::uint8_t value = 0;
  const auto& output = result.results.at("value");
  check(output.read_tensor(take(output.descriptor()), 0, {0}, &value, 1));
  PS_CHECK(value == 1 && !empty(root));
  prepared = {};
  run = {};
  result = {};
  PS_CHECK(empty(root));
  return 0;
}
}  // namespace
int main(int argc, char** argv) {
  if (argc == 2)
    physical_module = argv[1];
  for (unsigned repeat = 0; repeat < 8; ++repeat) {
    for (unsigned count : {1U, 2U, 4U})
      for (bool observe : {false, true})
        for (unsigned mode = 0; mode < (observe ? 4U : 3U); ++mode)
          PS_CHECK(immediately_reusable(count, mode, observe) == 0);
    PS_CHECK(self_release(1) == 0);
    PS_CHECK(self_release(3) == 0);
  }
  PS_CHECK(cleanup_barrier(0) == 0);
  PS_CHECK(cleanup_barrier(2) == 0);
  PS_CHECK(cross_context_release() == 0);
  PS_CHECK(reuse_after_overflow(true) == 0);
  PS_CHECK(reuse_after_overflow(false) == 0);
  PS_CHECK(thread_exit_reentry(true) == 0);
  PS_CHECK(thread_exit_reentry(false) == 0);
  PS_CHECK(cross_context_thread_exit() == 0);
  PS_CHECK(observer_thread_exit_reentry() == 0);
  PS_CHECK(serial_cpu_delivery() == 0);
  PS_CHECK(intermediate_chain() == 0);
  PS_CHECK(concurrent_rotated_inputs() == 0);
  PS_CHECK(concurrent_unindexed_range_bindings() == 0);
  PS_CHECK(shared_input_range() == 0);
  PS_CHECK(reprepare_indexed_inputs() == 0);
  for (auto capacity : {1U, 3U, 64U})
    for (bool chain : {false, true})
      for (unsigned mode = 0; mode < (chain ? 4U : 3U); ++mode)
        PS_CHECK(independent_tile_runs(capacity, mode, chain) == 0);
  PS_CHECK(independent_tile_runs(64, 4, true) == 0);
  for (unsigned mode : {5U, 6U, 7U})
    PS_CHECK(independent_tile_runs(64, mode, false) == 0);
  PS_CHECK(zeroed_host_outputs(128, 128, 16) == 0);
  // Hundreds of small tiles include both complete tiles and padded edges.
  PS_CHECK(zeroed_host_outputs(272, 16, 3) == 0);
  PS_CHECK(retained_owners() == 0);
  return 0;
}
