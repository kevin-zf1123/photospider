#include "plugins/executors/physical/task_schedule.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>

namespace ps::execution_internal {
namespace {
constexpr std::size_t failure_bytes = 256;
std::size_t completion_words(std::size_t count) noexcept {
  return count / 64 + (count % 64 != 0);
}
void copy_failure(Status* target, const Status& source) {
  target->code = source.code;
  target->reason = source.reason;
  target->detail = source.detail;
  target->message.assign(source.message.data(),
                         std::min(source.message.size(), failure_bytes));
}
unsigned priority(const Status& status) {
  if (status.ok())
    return 0;
  if (status.code == ErrorCode::Cancelled)
    return 3;
  if (status.code == ErrorCode::Stale)
    return 2;
  return 1;
}
}  // namespace

TaskSchedule::TaskSchedule(const physical::Program& program, physical::Id block,
                           std::uint64_t run, std::uint64_t activation,
                           std::uint64_t first_submission,
                           std::uint64_t first_sequence, ResourceLease metadata,
                           bool compact_range, const CompiledPlanCode* code)
    : code_(code),
      program_(program),
      block_(program.blocks.at(block)),
      run_(run),
      activation_(activation),
      first_submission_(first_submission),
      next_submission_(first_submission),
      next_sequence_(first_sequence),
      allocation_(std::move(metadata)),
      compact_range_(compact_range),
      failure_cut_(static_cast<physical::Id>(block_.calls.size())),
      suppressed_from_(static_cast<physical::Id>(block_.calls.size())),
      unsettled_(block_.tasks.size()) {
  calls_.resize(program.calls.size());
  allocation_.commit(calls_.capacity() * sizeof(Call));
  static_assert(sizeof(std::string) < failure_bytes);
  // Retirement publishes the earliest failed call and its lowest failed
  // task ID. Later failures keep their task state and diagnostic trace.
  for (auto* status : {&abort_, &retirement_failure_, &boundary_status_}) {
    status->message.reserve(failure_bytes);
    allocation_.commit(status->message.capacity() + 1);
  }
  // Validate counters before any task can issue, including empty blocks.
  if (!run || !activation || activation == UINT64_MAX ||
      block_.tasks.size() > UINT64_MAX - first_submission ||
      block_.calls.size() > UINT64_MAX - first_sequence) {
    abort_.code = ErrorCode::ResourceExhausted;
    abort_.message.assign("Run identity or sequence exhausted");
  }
  for (auto ci : block_.calls)
    calls_[ci].unsettled =
        static_cast<physical::Id>(program.calls[ci].tasks.size());
  if (compact_range_) {
    ordered_cpu_ = true;
    completed_words_.resize(completion_words(block_.tasks.size()));
    allocation_.commit(completed_words_.capacity() * sizeof(std::uint64_t));
    if (aborted()) {
      skip_from(0);
    } else {
      ordered_ready_at_ = std::chrono::steady_clock::now();
      ordered_wait_ = waits_[0].sample(ordered_ready_at_);
    }
    return;
  }
  tasks_.resize(program.tasks.size());
  allocation_.commit(tasks_.capacity() * sizeof(Task));
  skipped_.reserve(block_.tasks.size());
  allocation_.commit(skipped_.capacity() * sizeof(physical::Id));
  ordered_cpu_ = block_.calls.size() == 1;
  physical::Id previous = physical::none;
  for (auto ti : block_.tasks) {
    const auto& task = program.tasks[ti];
    ordered_cpu_ =
        ordered_cpu_ && task.call == block_.calls.front() &&
        task.predecessors.empty() && task.kind != physical::TaskKind::Effect &&
        program.placements[task.placement].backend == physical::Backend::Cpu &&
        (previous == physical::none || ti > previous);
    previous = ti;
    tasks_[ti].state = TaskState::Waiting;
    tasks_[ti].pending = static_cast<physical::Id>(task.predecessors.size());
  }
  if (aborted()) {
    skip_from(0);
    return;
  }
  if (ordered_cpu_) {
    ordered_ready_at_ = std::chrono::steady_clock::now();
    ordered_wait_ = waits_[0].sample(ordered_ready_at_);
    for (auto ti : block_.tasks)
      tasks_[ti].state = TaskState::Ready;
    return;
  }
  submissions_.reserve(block_.tasks.size());
  allocation_.commit(submissions_.capacity() * sizeof(physical::Id));
  for (auto& queue : ready_) {
    queue.reserve(block_.tasks.size());
    allocation_.commit(queue.capacity() * sizeof(physical::Id));
  }
  for (auto ti : block_.tasks)
    if (!tasks_[ti].pending)
      make_ready(ti);
}

std::uint64_t TaskSchedule::metadata_bytes(const physical::Program& program,
                                           physical::Id block,
                                           bool compact_range) {
  if (compact_range)
    return sizeof(TaskSchedule) + 3 * std::uint64_t{512} +
           completion_words(program.blocks.at(block).tasks.size()) *
               sizeof(std::uint64_t) +
           program.calls.size() * sizeof(Call);
  return sizeof(TaskSchedule) + 3 * std::uint64_t{512} +
         program.tasks.size() * sizeof(Task) +
         program.calls.size() * sizeof(Call) +
         program.blocks.at(block).tasks.size() * 4 * sizeof(physical::Id);
}

bool TaskSchedule::lower_priority(physical::Id a, physical::Id b) const {
  auto ordinal = [&](auto ti) {
    auto ci = program_.tasks[ti].call;
    return ci == physical::none ? physical::none : program_.calls[ci].ordinal;
  };
  auto a_call = ordinal(a);
  auto b_call = ordinal(b);
  return a_call == b_call ? a > b : a_call > b_call;
}

ReadyWait TaskSchedule::WaitClock::sample(
    std::chrono::steady_clock::time_point now) noexcept {
  const auto ns = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now - last).count());
  if (reason == AdmissionWait::Lane)
    elapsed.lane_ns += ns;
  else if (reason == AdmissionWait::Context)
    elapsed.context_ns += ns;
  last = now;
  return elapsed;
}
void TaskSchedule::waiting(physical::Backend backend,
                           AdmissionWait reason) noexcept {
  auto& clock = waits_[static_cast<unsigned>(backend)];
  clock.sample(std::chrono::steady_clock::now());
  clock.reason = reason;
}

void TaskSchedule::admitted() noexcept {
  const auto now = std::chrono::steady_clock::now();
  if (ordered_cpu_) {
    ordered_ready_at_ = now;
    ordered_wait_ = waits_[0].sample(now);
    return;
  }
  for (unsigned backend = 0; backend < 2; ++backend) {
    const auto baseline = waits_[backend].sample(now);
    for (auto ti : ready_[backend]) {
      tasks_[ti].ready_at = now;
      tasks_[ti].wait = baseline;
    }
  }
}

void TaskSchedule::make_ready(physical::Id ti) {
  auto& state = tasks_[ti];
  if (state.state != TaskState::Waiting)
    return;
  state.state = TaskState::Ready;
  const auto& task = program_.tasks[ti];
  if (task.call == physical::none && head_ != block_.calls.size())
    return;
  if (task.kind == physical::TaskKind::Effect &&
      program_.calls[task.call].ordinal != head_)
    return;
  auto backend = program_.placements[task.placement].backend;
  auto& queue = ready_[static_cast<unsigned>(backend)];
  state.ready_at = std::chrono::steady_clock::now();
  state.wait = waits_[static_cast<unsigned>(backend)].sample(state.ready_at);
  queue.push_back(ti);
  std::push_heap(queue.begin(), queue.end(),
                 [this](auto a, auto b) { return lower_priority(a, b); });
}

void TaskSchedule::activate_effect() {
  if (head_ >= block_.calls.size() || head_ >= failure_cut_ || aborted())
    return;
  auto ti = program_.calls[block_.calls[head_]].effect_task;
  if (ti == physical::none || tasks_[ti].state != TaskState::Ready)
    return;
  auto backend = program_.placements[program_.tasks[ti].placement].backend;
  auto& queue = ready_[static_cast<unsigned>(backend)];
  tasks_[ti].ready_at = std::chrono::steady_clock::now();
  tasks_[ti].wait =
      waits_[static_cast<unsigned>(backend)].sample(tasks_[ti].ready_at);
  queue.push_back(ti);
  std::push_heap(queue.begin(), queue.end(),
                 [this](auto a, auto b) { return lower_priority(a, b); });
}

void TaskSchedule::activate_boundary() {
  if (compact_range_ || head_ != block_.calls.size() ||
      failure_cut_ != block_.calls.size() || aborted())
    return;
  for (auto ti : block_.tasks) {
    if (program_.tasks[ti].call != physical::none ||
        tasks_[ti].state != TaskState::Ready)
      continue;
    tasks_[ti].state = TaskState::Waiting;
    make_ready(ti);
  }
}

bool TaskSchedule::has_ready(physical::Backend backend) {
  if (aborted())
    return false;
  if (static_cast<unsigned>(backend) > 1) {
    abort({ErrorCode::Internal, "invalid execution backend"});
    return false;
  }
  if (ordered_cpu_) {
    if (backend != physical::Backend::Cpu)
      return false;
    while (!compact_range_ && cursor_ < block_.tasks.size() &&
           tasks_[block_.tasks[cursor_]].state != TaskState::Ready)
      ++cursor_;
    return cursor_ < block_.tasks.size();
  }
  auto& queue = ready_[static_cast<unsigned>(backend)];
  while (!queue.empty()) {
    if (tasks_[queue.front()].state == TaskState::Ready)
      return true;
    std::pop_heap(queue.begin(), queue.end(),
                  [this](auto a, auto b) { return lower_priority(a, b); });
    queue.pop_back();
  }
  return false;
}

std::optional<Submission> TaskSchedule::issue_next(physical::Backend backend) {
  const auto ti = next_ready(backend);
  if (ti == physical::none)
    return std::nullopt;
  if (ordered_cpu_) {
    ++cursor_;
  } else {
    auto& queue = ready_[static_cast<unsigned>(backend)];
    std::pop_heap(queue.begin(), queue.end(),
                  [this](auto a, auto b) { return lower_priority(a, b); });
    queue.pop_back();
    submissions_.push_back(ti);
  }
  const auto elapsed = waits_[static_cast<unsigned>(backend)].sample(
      std::chrono::steady_clock::now());
  const auto baseline = ordered_cpu_ ? ordered_wait_ : tasks_[ti].wait;
  ReadyWait wait{elapsed.lane_ns - baseline.lane_ns,
                 elapsed.context_ns - baseline.context_ns};
  if (!compact_range_)
    tasks_[ti].state = TaskState::Submitted;
  ++inflight_;
  return Submission{{run_, activation_, next_submission_++}, ti, wait};
}

CpuPacket TaskSchedule::issue_cpu_packet(std::size_t limit,
                                         const std::atomic<bool>& rejected) {
  if (!ordered_cpu_ || !has_ready(physical::Backend::Cpu))
    return {};
  CpuPacket packet{block_.tasks.data() + cursor_,
                   {run_, activation_, next_submission_},
                   0,
                   {}};
  limit = std::min(limit, block_.tasks.size() - cursor_);
  const auto elapsed = waits_[0].sample(std::chrono::steady_clock::now());
  packet.wait = {elapsed.lane_ns - ordered_wait_.lane_ns,
                 elapsed.context_ns - ordered_wait_.context_ns};
  while (packet.count < limit && !rejected.load(std::memory_order_acquire)) {
    if (!compact_range_)
      tasks_[packet.tasks[packet.count]].state = TaskState::Submitted;
    ++packet.count;
  }
  cursor_ += packet.count;
  inflight_ += packet.count;
  next_submission_ += packet.count;
  return packet;
}

void TaskSchedule::skip_from(physical::Id ordinal) {
  if (compact_range_) {
    if (ordinal == 0 && cursor_ < block_.tasks.size()) {
      skipped_suffix_ = block_.tasks.size() - cursor_;
      cursor_ = block_.tasks.size();
      calls_[block_.calls.front()].unsettled -=
          static_cast<physical::Id>(skipped_suffix_);
      unsettled_ -= skipped_suffix_;
    }
    return;
  }
  for (auto i = ordinal; i < suppressed_from_; ++i) {
    auto ci = block_.calls[i];
    for (auto ti : program_.calls[ci].tasks) {
      auto& state = tasks_[ti].state;
      if (state != TaskState::Ready && state != TaskState::Waiting)
        continue;
      state = TaskState::Skipped;
      skipped_.push_back(ti);
      --calls_[ci].unsettled;
      --unsettled_;
    }
  }
  if (!boundary_suppressed_) {
    boundary_suppressed_ = true;
    for (auto ti : block_.tasks) {
      if (program_.tasks[ti].call != physical::none)
        continue;
      auto& state = tasks_[ti].state;
      if (state != TaskState::Ready && state != TaskState::Waiting)
        continue;
      state = TaskState::Skipped;
      skipped_.push_back(ti);
      --unsettled_;
    }
  }
  suppressed_from_ = std::min(suppressed_from_, ordinal);
}

void TaskSchedule::abort(const Status& status) {
  const Status invalid{ErrorCode::Internal, {}};
  const auto& cause = status.ok() ? invalid : status;
  const bool first = !aborted();
  if (priority(cause) > priority(abort_)) {
    copy_failure(&abort_, cause);
    if (status.ok())
      abort_.message.assign("abort requires a failure");
  }
  if (first)
    skip_from(0);
}

Status TaskSchedule::complete(CompletionKey key, const Status& status) {
  if (key.run != run_ || key.activation != activation_ ||
      key.submission < first_submission_ ||
      key.submission >= next_submission_) {
    Status failure{ErrorCode::Internal, {}, FailureReason::MalformedEnvelope};
    abort(failure);
    return failure;
  }
  const auto offset =
      static_cast<std::size_t>(key.submission - first_submission_);
  // An ordered call can only skip its entire unissued suffix.
  auto ti = ordered_cpu_ ? block_.tasks[offset] : submissions_[offset];
  // Range keys identify the issued prefix. A bit records terminal delivery
  // even when packets finish out of order or an abort suppresses the suffix.
  const auto bit = std::uint64_t{1} << (offset % 64);
  if (compact_range_ ? (completed_words_[offset / 64] & bit) != 0
                     : tasks_[ti].state != TaskState::Submitted) {
    Status failure{ErrorCode::Internal, {}, FailureReason::MalformedEnvelope};
    abort(failure);
    return failure;
  }
  if (compact_range_)
    completed_words_[offset / 64] |= bit;
  else
    tasks_[ti].state = status.ok() ? TaskState::Succeeded : TaskState::Failed;
  auto ci = program_.tasks[ti].call;
  --inflight_;
  --unsettled_;
  if (ci != physical::none)
    --calls_[ci].unsettled;
  if (status.ok()) {
    const auto release_successor = [](void* context, physical::Id successor) {
      auto& schedule = *static_cast<TaskSchedule*>(context);
      auto& next = schedule.tasks_[successor];
      if (next.state == TaskState::Waiting && --next.pending == 0)
        schedule.make_ready(successor);
    };
    if (code_)
      code_->successors(ti, this, release_successor);
    else
      for (auto successor : program_.tasks[ti].successors)
        release_successor(this, successor);
  } else {
    if (ci == physical::none) {
      if (ti < boundary_failure_) {
        boundary_failure_ = ti;
        copy_failure(&boundary_status_, status);
      }
      skip_from(static_cast<physical::Id>(block_.calls.size()));
    } else {
      auto& call = calls_[ci];
      auto ordinal = program_.calls[ci].ordinal;
      if (ordinal < failure_cut_ ||
          (ordinal == failure_cut_ && ti < call.first_failed))
        copy_failure(&retirement_failure_, status);
      call.first_failed = std::min(call.first_failed, ti);
      if (ordinal < failure_cut_) {
        failure_cut_ = ordinal;
        skip_from(ordinal);
      }
    }
  }
  return Status::success();
}

std::optional<CallRetirement> TaskSchedule::retire_next() {
  if (aborted() || head_ >= block_.calls.size() || head_ > failure_cut_)
    return std::nullopt;
  auto ci = block_.calls[head_];
  const auto& call = calls_[ci];
  if (call.unsettled)
    return std::nullopt;
  CallRetirement record;
  record.sequence = next_sequence_++;
  record.activation = activation_;
  record.call = ci;
  record.source_call = program_.calls[ci].source_call;
  record.failed_task = call.first_failed;
  record.state = head_ == failure_cut_              ? CallState::Failed
                 : program_.calls[ci].tasks.empty() ? CallState::Elided
                                                    : CallState::Succeeded;
  ++head_;
  activate_effect();
  activate_boundary();
  return record;
}

Status TaskSchedule::settled_status() const {
  if (!drained())
    return {ErrorCode::Internal, "block has unsettled tasks"};
  if (aborted())
    return abort_;
  if (failure_cut_ < block_.calls.size()) {
    if (head_ != failure_cut_ + 1)
      return {ErrorCode::Internal, "failure has not retired"};
    return retirement_failure_;
  }
  if (head_ != block_.calls.size())
    return {ErrorCode::Internal, "block has unretired calls"};
  if (boundary_failure_ != physical::none)
    return boundary_status_;
  return Status::success();
}
void TaskSchedule::copy_settled_status(Status* target) const {
  if (drained() && aborted()) {
    copy_failure(target, abort_);
    return;
  }
  if (drained() && failure_cut_ < block_.calls.size() &&
      head_ == failure_cut_ + 1) {
    copy_failure(target, retirement_failure_);
    return;
  }
  if (drained() && head_ == block_.calls.size() &&
      boundary_failure_ != physical::none) {
    copy_failure(target, boundary_status_);
    return;
  }
  target->code = ErrorCode::Ok;
  target->reason = FailureReason::None;
  target->detail = {};
  target->message.clear();
  const char* error =
      !drained()                           ? "block has unsettled tasks"
      : failure_cut_ < block_.calls.size() ? "failure has not retired"
      : head_ != block_.calls.size()       ? "block has unretired calls"
                                           : nullptr;
  if (error) {
    target->code = ErrorCode::Internal;
    target->message.assign(error);
  }
}
}  // namespace ps::execution_internal
