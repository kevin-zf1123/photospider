#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>

#include "plugins/executors/physical/cpu_workers.hpp"
#include "plugins/executors/physical/fair_admission.hpp"
#include "support/status_check.hpp"

using ps::execution_internal::FairAdmission;

namespace {
using ps::execution_internal::CpuSubmission;
using ps::execution_internal::CpuWork;
using ps::execution_internal::CpuWorkers;
constexpr auto timeout = std::chrono::seconds(5);

void noop([[maybe_unused]] void* context) noexcept {}

struct PacketTrace {
  std::mutex mutex;
  std::condition_variable changed;
  std::array<unsigned, 32> order{};
  unsigned size = 0;
  bool valid = true;
};
struct Packet {
  Packet(PacketTrace& trace, unsigned id, unsigned size, bool gate = false)
      : trace(trace), id(id), size(size), hold_first(gate) {}
  PacketTrace& trace;
  unsigned id, size;
  bool hold_first;
  unsigned calls = 0, completions = 0;
  std::thread::id first_thread, last_thread;

  static CpuWork acquire(void* context, std::size_t available) noexcept {
    auto& p = *static_cast<Packet*>(context);
    if (p.size > available)
      return {};
    return {context, invoke, complete, p.size};
  }
  static void invoke(void* context) noexcept {
    auto& p = *static_cast<Packet*>(context);
    std::unique_lock<std::mutex> lock(p.trace.mutex);
    p.trace.valid &= !p.completions && p.calls < p.size;
    const auto index = p.calls++;
    p.last_thread = std::this_thread::get_id();
    if (!index)
      p.first_thread = p.last_thread;
    if (p.trace.size < p.trace.order.size())
      p.trace.order[p.trace.size++] = 10 * p.id + index;
    else
      p.trace.valid = false;
    p.trace.changed.notify_all();
    if (!index && p.hold_first &&
        !p.trace.changed.wait_for(lock, timeout, [&] { return !p.hold_first; }))
      p.trace.valid = false;
  }
  static void complete(void* context) noexcept {
    auto& p = *static_cast<Packet*>(context);
    std::lock_guard<std::mutex> lock(p.trace.mutex);
    p.trace.valid &= p.calls == p.size && !p.completions;
    ++p.completions;
    p.trace.changed.notify_all();
  }
  bool wait(bool terminal = false) {
    std::unique_lock<std::mutex> lock(trace.mutex);
    return trace.changed.wait_for(lock, timeout, [&] {
      return terminal ? completions != 0 : calls != 0;
    });
  }
  void release() {
    std::lock_guard<std::mutex> lock(trace.mutex);
    hold_first = false;
    trace.changed.notify_all();
  }
};

int weighted_packet_queue(unsigned runs) {
  PacketTrace trace;
  Packet a(trace, 1, 4, true), b(trace, 2, 2), c(trace, 3, 3, true);
  std::mutex mutex;
  std::condition_variable changed;
  bool notified = false;
  FairAdmission admission;
  FairAdmission::Waiter waiter(admission, {&mutex, &changed, &notified});
  const std::atomic<std::uint32_t> active{runs};
  CpuWorkers pool(1, 5, {}, admission, active);
  CpuWork inline_work;
  const auto oversized = [](void*, std::size_t available) noexcept {
    return CpuWork{nullptr, noop, noop, available + 1};
  };
  const auto zero = [](void*, std::size_t) noexcept {
    return CpuWork{nullptr, noop, noop, 0};
  };
  const auto invalid = pool.submit_ready(nullptr, oversized, &inline_work);
  const bool borrowed = inline_work.invoke != nullptr;
  if (borrowed)
    pool.execute_inline(inline_work);
  PS_CHECK(invalid == CpuSubmission::Invalid && !borrowed);
  PS_CHECK(pool.submit_ready(nullptr, zero) == CpuSubmission::Invalid);
  PS_CHECK(pool.submit_ready(&a, Packet::acquire) == CpuSubmission::Accepted);
  PS_CHECK(a.wait());
  PS_CHECK(pool.submit_ready(&b, Packet::acquire) == CpuSubmission::Accepted);
  PS_CHECK(pool.submit_ready(&c, Packet::acquire) == CpuSubmission::Accepted);
  PS_CHECK(!admission.try_acquire(waiter, [] { return false; }));
  a.release();
  PS_CHECK(c.wait());
  // When the FIFO is full, A's three remaining members cannot replace B's
  // two. At two remaining they fit. Then B's one replaces C's three and
  // makes queue credit available before C finishes.
  {
    std::lock_guard<std::mutex> lock(trace.mutex);
    const std::array<unsigned, 4> yielded{10, 11, 20, 30};
    const std::array<unsigned, 4> uninterrupted{10, 11, 12, 13};
    const auto& expected = runs > 1 ? yielded : uninterrupted;
    PS_CHECK(std::equal(expected.begin(), expected.end(), trace.order.begin()));
  }
  {
    std::lock_guard<std::mutex> lock(mutex);
    PS_CHECK(notified);
  }
  c.release();
  pool.drain();
  PS_CHECK(trace.valid && a.completions == 1 && b.completions == 1 &&
           c.completions == 1 && trace.size == 9);
  return 0;
}

int migrate_packet_during_shutdown() {
  PacketTrace trace;
  Packet a(trace, 1, 4, true), b(trace, 2, 1), c(trace, 3, 1, true);
  FairAdmission admission;
  const std::atomic<std::uint32_t> active{2};
  CpuWorkers pool(2, 5, {}, admission, active);
  CpuWork borrowed;
  PS_CHECK(pool.submit_ready(&b, Packet::acquire, &borrowed) ==
               CpuSubmission::Accepted &&
           borrowed.invoke);
  // Hold the inline credit until C has taken A's worker. Releasing it
  // then requires a different worker to finish A from the saved cursor.
  const auto accepted = pool.submit_ready(&a, Packet::acquire);
  const bool began = a.wait();
  const auto queued = pool.submit_ready(&c, Packet::acquire);
  a.release();
  const bool swapped = c.wait();
  auto closing = std::async(std::launch::async, [&] { pool.shutdown(); });
  const auto until = std::chrono::steady_clock::now() + timeout;
  auto status = CpuSubmission::Invalid;
  while (status != CpuSubmission::Closed &&
         std::chrono::steady_clock::now() < until) {
    status = pool.submit_ready(
        nullptr, [](void*, std::size_t) noexcept { return CpuWork{}; });
    std::this_thread::yield();
  }
  pool.execute_inline(borrowed);
  const bool resumed = a.wait(true);
  const auto still_waiting = closing.wait_for(std::chrono::seconds(0));
  c.release();
  closing.get();
  PS_CHECK(accepted == CpuSubmission::Accepted && began &&
           queued == CpuSubmission::Accepted && swapped && resumed);
  PS_CHECK(status == CpuSubmission::Closed &&
           still_waiting == std::future_status::timeout);
  PS_CHECK(trace.valid && a.calls == 4 && a.completions == 1 &&
           a.first_thread != a.last_thread && b.completions == 1 &&
           c.completions == 1);
  return 0;
}

int cpu_queue_credit() {
  // A holds the worker, B fills its sole queue slot. The blocked coordinator
  // must receive B's dequeue notification before B is allowed to complete.
  struct Gate {
    std::mutex mutex;
    std::condition_variable changed;
    unsigned entered = 0, released = 0;
    bool timed_out = false;
  } gate;
  auto invoke = [](void* ptr) noexcept {
    auto& g = *static_cast<Gate*>(ptr);
    std::unique_lock<std::mutex> lock(g.mutex);
    const auto entry = ++g.entered;
    g.changed.notify_all();
    if (!g.changed.wait_for(lock, std::chrono::seconds(5),
                            [&] { return g.released >= entry; }))
      g.timed_out = true;
  };
  auto step = [&](unsigned entry) {
    std::unique_lock<std::mutex> lock(gate.mutex);
    return gate.changed.wait_for(lock, std::chrono::seconds(5),
                                 [&] { return gate.entered >= entry; });
  };
  auto release = [&](unsigned entry) {
    std::lock_guard<std::mutex> lock(gate.mutex);
    gate.released = entry;
    gate.changed.notify_all();
  };
  std::mutex event_mutex;
  std::condition_variable event_changed;
  bool pending = false;
  FairAdmission admission;
  FairAdmission::Waiter waiter(admission,
                               {&event_mutex, &event_changed, &pending});
  const std::atomic<std::uint32_t> executing_runs{1};
  CpuWorkers pool(1, 1, {}, admission, executing_runs);
  const ps::execution_internal::CpuWork work{
      &gate, invoke,
      [](void* context) noexcept { static_cast<void>(context); }};
  PS_CHECK(pool.submit(work) == CpuSubmission::Accepted && step(1));
  PS_CHECK(pool.submit(work) == CpuSubmission::Accepted);
  auto attempt = [&] { return pool.submit(work) == CpuSubmission::Accepted; };
  PS_CHECK(!admission.try_acquire(waiter, attempt));
  release(1);
  PS_CHECK(step(2));
  {
    std::lock_guard<std::mutex> lock(event_mutex);
    PS_CHECK(pending);
  }
  PS_CHECK(admission.try_acquire(waiter, attempt));
  release(3);
  pool.drain();
  PS_CHECK(!gate.timed_out && gate.entered == 3);
  return 0;
}
int borrowed_cpu_credit() {
  using ps::execution_internal::CpuWork;
  FairAdmission admission;
  const std::atomic<std::uint32_t> executing_runs{1};
  CpuWorkers pool(1, 1, {}, admission, executing_runs);
  struct Trace {
    std::array<unsigned, 8> events{};
    std::atomic<unsigned> next{0};
  } trace;
  struct Task {
    Trace& trace;
    unsigned id;
  } first{trace, 0}, second{trace, 1};
  const auto acquire = [](void* p, std::size_t) noexcept -> CpuWork {
    return {p,
            [](void* ptr) noexcept {
              auto& task = *static_cast<Task*>(ptr);
              task.trace.events[task.trace.next++] = 2 * task.id;
            },
            [](void* ptr) noexcept {
              auto& task = *static_cast<Task*>(ptr);
              task.trace.events[task.trace.next++] = 2 * task.id + 1;
            }};
  };
  CpuWork borrowed;
  PS_CHECK(pool.submit_ready(&first, acquire, &borrowed) ==
               CpuSubmission::Accepted &&
           borrowed.invoke);
  CpuWork queued = borrowed;
  const auto accepted = pool.submit_ready(&second, acquire, &queued);
  // shutdown must finish both accepted items and wait for the borrowed credit.
  std::thread closer([&] { pool.shutdown(); });
  // Probe closing with an empty acquisition so it can never add work.
  const auto empty = [](void*, std::size_t) noexcept { return CpuWork{}; };
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  auto status = CpuSubmission::Busy;
  while (status != CpuSubmission::Closed &&
         std::chrono::steady_clock::now() < deadline) {
    status = pool.submit_ready(nullptr, empty);
    std::this_thread::yield();
  }
  pool.execute_inline(borrowed);
  if (queued.invoke)
    pool.execute_inline(queued);
  closer.join();
  PS_CHECK(accepted == CpuSubmission::Accepted && !queued.invoke &&
           status == CpuSubmission::Closed && pool.peak_active() == 1);
  PS_CHECK(trace.next == 4 && trace.events[0] == 0 && trace.events[1] == 1 &&
           trace.events[2] == 2 && trace.events[3] == 3);
  return 0;
}
int head_notifications() {
  std::mutex mutex;
  std::condition_variable changed;
  bool first = false, second = false;
  FairAdmission queue;
  FairAdmission::Waiter a(queue, {&mutex, &changed, &first}),
      b(queue, {&mutex, &changed, &second});
  auto busy = [] { return false; };
  auto ready = [] { return true; };
  PS_CHECK(!queue.try_acquire(a, busy) && !queue.try_acquire(b, ready));
  queue.notify_available();
  PS_CHECK(first && !second);
  first = false;
  PS_CHECK(queue.try_acquire(a, ready));
  PS_CHECK(second && !first);
  PS_CHECK(!queue.try_acquire(a, ready));
  queue.cancel(b);
  PS_CHECK(first);
  queue.cancel(a);
  first = second = false;
  queue.notify_available();
  PS_CHECK(!first && !second);
  return 0;
}
}  // namespace
int main() {
  PS_CHECK(cpu_queue_credit() == 0);
  PS_CHECK(weighted_packet_queue(1) == 0);
  PS_CHECK(weighted_packet_queue(2) == 0);
  PS_CHECK(migrate_packet_during_shutdown() == 0);
  PS_CHECK(borrowed_cpu_credit() == 0);
  PS_CHECK(head_notifications() == 0);
  FairAdmission queue;
  FairAdmission::Waiter a(queue), b(queue), c(queue);
  unsigned calls = 0;
  const auto busy = [&] {
    ++calls;
    return false;
  };
  const auto accept = [&] {
    ++calls;
    return true;
  };
  PS_CHECK(!queue.try_acquire(a, busy));
  PS_CHECK(!queue.try_acquire(b, busy));
  PS_CHECK(!queue.try_acquire(c, busy));
  PS_CHECK(calls == 1);
  for (unsigned round = 0; round < 20; ++round) {
    PS_CHECK(queue.try_acquire(a, accept));
    PS_CHECK(!queue.try_acquire(a, accept));
    PS_CHECK(queue.try_acquire(b, accept));
    PS_CHECK(!queue.try_acquire(b, accept));
    PS_CHECK(queue.try_acquire(c, accept));
    PS_CHECK(!queue.try_acquire(c, accept));
  }
  PS_CHECK(calls == 61);
  // Remove a middle waiter, then the head and the remaining tail.
  queue.cancel(b);
  queue.cancel(a);
  PS_CHECK(queue.try_acquire(c, accept));
  queue.cancel(c);
  queue.cancel(c);
  {
    FairAdmission::Waiter temporary(queue);
    PS_CHECK(!queue.try_acquire(temporary, busy));
    PS_CHECK(!queue.try_acquire(a, accept));
  }
  PS_CHECK(queue.try_acquire(a, accept));

  // Concurrent coordinators share one acquisition critical section. Each
  // embedded waiter is removed before its owning thread returns.
  std::array<std::thread, 4> threads;
  std::array<unsigned, 4> counts{};
  unsigned total = 0;
  std::atomic<bool> start{false};
  for (unsigned id = 0; id < threads.size(); ++id) {
    threads[id] = std::thread([&, id] {
      FairAdmission::Waiter waiter(queue);
      while (!start.load())
        std::this_thread::yield();
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (counts[id] < 100 && std::chrono::steady_clock::now() < deadline) {
        queue.try_acquire(waiter, [&] {
          ++total;
          ++counts[id];
          return true;
        });
        std::this_thread::yield();
      }
    });
  }
  start = true;
  for (auto& thread : threads)
    thread.join();
  PS_CHECK(total == 400);
  for (auto count : counts)
    PS_CHECK(count == 100);
  return 0;
}
