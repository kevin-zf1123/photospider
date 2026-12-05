#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "plugins/executors/physical/task_schedule.hpp"
#include "support/status_check.hpp"

namespace {
using ps::execution_internal::CompletionKey;
using ps::execution_internal::TaskSchedule;
constexpr unsigned task_count = 70;
constexpr std::uint64_t first = 711;
ps::physical::Program make_program(unsigned count = task_count) {
  ps::physical::Program p;
  p.tasks.resize(count);
  p.calls.resize(1);
  p.blocks.resize(1);
  p.placements.emplace_back();
  p.blocks[0].calls = {0};
  for (unsigned i = 0; i < count; ++i) {
    p.tasks[i].call = 0;
    p.tasks[i].placement = 0;
    p.blocks[0].tasks.push_back(i);
    p.calls[0].tasks.push_back(i);
  }
  return p;
}
CompletionKey key(unsigned i) {
  return {3, 4, first + i};
}

int fail_out_of_order(const ps::physical::Program& p) {
  TaskSchedule schedule(p, 0, 3, 4, first, 8, {}, true);
  schedule.admitted();
  std::atomic<bool> rejected{true};
  PS_CHECK(schedule.issue_cpu_packet(66, rejected).count == 0);
  PS_CHECK(schedule.next_submission() == first);
  rejected = false;
  auto packet = schedule.issue_cpu_packet(65, rejected);
  PS_CHECK(packet.count == 65 && packet.first.submission == first);
  auto last = schedule.issue_next(ps::physical::Backend::Cpu);
  PS_CHECK(last && last->key.submission == first + 65 && last->task == 65);
  ps::Status failure{ps::ErrorCode::OperationFailed, "first failure"};
  PS_REQUIRE_OK(schedule.complete(key(65), failure));
  PS_CHECK(!schedule.has_ready(ps::physical::Backend::Cpu));
  PS_CHECK(schedule.skipped_count() == 4 && !schedule.retire_next());
  for (unsigned i = 0; i < 4; ++i)
    PS_CHECK(schedule.skipped_task(i) == 66 + i);
  failure.message = "lower task failed";
  PS_REQUIRE_OK(schedule.complete(key(63), failure));
  PS_REQUIRE_OK(schedule.complete(key(64), {}));
  for (unsigned i = 0; i < 63; ++i)
    PS_REQUIRE_OK(schedule.complete(key(i), {}));
  auto retired = schedule.retire_next();
  PS_CHECK(retired && retired->failed_task == 63 && retired->sequence == 8 &&
           retired->state == ps::execution_internal::CallState::Failed);
  PS_CHECK(schedule.drained() &&
           schedule.settled_status().message == failure.message);
  return 0;
}

int reject_duplicate(const ps::physical::Program& p) {
  TaskSchedule schedule(p, 0, 3, 4, first, 0, {}, true);
  schedule.admitted();
  const std::atomic<bool> accepted{false};
  PS_CHECK(schedule.issue_cpu_packet(65, accepted).count == 65);
  PS_REQUIRE_OK(schedule.complete(key(64), {}));
  auto duplicate = schedule.complete(key(64), {});
  PS_CHECK(duplicate.reason == ps::FailureReason::MalformedEnvelope &&
           schedule.inflight() == 64 && schedule.skipped_count() == 5);
  for (unsigned i = 0; i < 64; ++i)
    PS_REQUIRE_OK(schedule.complete(key(i), {}));
  PS_CHECK(schedule.drained() && !schedule.retire_next() &&
           schedule.settled_status().reason ==
               ps::FailureReason::MalformedEnvelope);
  return 0;
}
int cancel_unissued(const ps::physical::Program& p) {
  TaskSchedule schedule(p, 0, 3, 4, first, 0, {}, true);
  schedule.admitted();
  PS_CHECK(schedule.issue_next(ps::physical::Backend::Cpu));
  schedule.abort({ps::ErrorCode::Cancelled, "cancelled"});
  auto unissued = schedule.complete(key(1), {});
  PS_CHECK(unissued.reason == ps::FailureReason::MalformedEnvelope &&
           schedule.inflight() == 1 &&
           schedule.skipped_count() == task_count - 1);
  PS_REQUIRE_OK(schedule.complete(key(0), {}));
  PS_CHECK(schedule.drained() &&
           schedule.settled_status().code == ps::ErrorCode::Cancelled);
  return 0;
}

int accounted_storage() {
  const auto p = make_program(8192);
  ps::ResourceBudget root;
  std::uint64_t observed[2]{};
  for (bool compact : {false, true}) {
    const auto bytes = TaskSchedule::metadata_bytes(p, 0, compact);
    auto reservation = root.reserve(ps::ResourceCapacity::host(bytes, bytes));
    PS_REQUIRE_OK(reservation);
    const auto held = root.statistics().allocated_metadata_bytes;
    {
      TaskSchedule schedule(p, 0, 3, 4, first, 0, reservation.value(), compact);
      observed[compact] = root.statistics().allocated_metadata_bytes - held;
      PS_CHECK(observed[compact] > 0 && observed[compact] <= bytes);
      schedule.abort({ps::ErrorCode::Cancelled, "cancelled"});
      PS_CHECK(schedule.drained() &&
               schedule.skipped_count() == p.tasks.size());
      PS_CHECK(root.statistics().allocated_metadata_bytes ==
               held + observed[compact]);
    }
    PS_CHECK(root.statistics().allocated_metadata_bytes == held);
  }
  PS_CHECK(observed[1] < observed[0]);
  std::printf("8192 tasks, committed scheduler metadata: %" PRIu64
              " -> %" PRIu64 " bytes\n",
              observed[0], observed[1]);
  return 0;
}
}  // namespace
int main() {
  const auto p = make_program();
  PS_CHECK(fail_out_of_order(p) == 0);
  PS_CHECK(reject_duplicate(p) == 0);
  PS_CHECK(cancel_unissued(p) == 0);
  PS_CHECK(accounted_storage() == 0);
  return 0;
}
