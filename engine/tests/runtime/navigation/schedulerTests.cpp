#include "../../testHarness.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobCapture.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/navigation/planScheduler.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Every check here holds however fast the machine runs: the schedulers go by
// a test clock that only moves when a test moves it, and a test waits on what
// it checks, never for a while. Something that should happen and never does
// shows as a hang, which ctest's timeout reports.
using namespace sfs::nav;
using Clock = PlanScheduler::Clock;
using namespace std::chrono_literals;

namespace
{
Clock::duration toDuration(double seconds)
{
  return std::chrono::duration_cast<Clock::duration>(
      std::chrono::duration<double>(seconds));
}

// The time a scheduler under test goes by: still unless a test moves it.
struct TestClock
{
  std::atomic<Clock::rep> ticks{Clock::now().time_since_epoch().count()};

  void advance(double seconds) { ticks += toDuration(seconds).count(); }

  Clock::time_point in(double seconds) const
  {
    return now() + toDuration(seconds);
  }

  Clock::time_point now() const
  {
    return Clock::time_point(Clock::duration(ticks.load()));
  }
};

// Waits till `done()` says so.
template <typename Done>
void waitUntil(Done done)
{
  while (!done())
    std::this_thread::sleep_for(1ms);
}

// A worker held till it's let go (the queue builds up behind it).
struct Gate
{
  std::atomic<bool> open{false};
  std::atomic<bool> holding{false};

  void hold(PlanScheduler& s, Clock::time_point deadline, uint64_t owner = 999)
  {
    s.submitOne(owner,
                "gate",
                deadline,
                [this](const std::atomic<bool>&)
                {
                  holding = true;
                  waitUntil([this] { return open.load(); });
                  return std::any(0);
                });
    waitUntil([this] { return holding.load(); });
  }
};

PlanScheduler::Settings on(TestClock& clock, unsigned threads)
{
  PlanScheduler::Settings settings;
  settings.threads = threads;
  settings.now = [&clock] { return clock.now(); };
  return settings;
}

// A scheduler on a lockstep job system, its pool `threads` real threads,
// played a frame at a time on a test clock.
struct Lockstep
{
  Lockstep(unsigned threads,
           const sfs::JobSystem::LockstepTiming& timing,
           unsigned reserve = 1)
      : pool(threads), jobs(&pool)
  {
    jobs.setLockstep(true);
    jobs.setLockstepTiming(timing);
    PlanScheduler::Settings settings = on(clock, 0);
    settings.jobs = &jobs;
    settings.pace = [this] { return pace; };
    settings.reserve = reserve;
    scheduler = std::make_unique<PlanScheduler>(std::move(settings));
  }

  // Moves the clock on and plays the frame boundary.
  void frame(double seconds)
  {
    clock.advance(seconds);
    jobs.deliver();
  }

  // Plays frames of `seconds` till `at` seconds after the start, collecting
  // every job each frame: what each delivered, and at which frame.
  std::vector<std::pair<int, int>>
  playTo(double at,
         double seconds,
         const std::vector<PlanScheduler::JobId>& ids)
  {

    std::vector<std::pair<int, int>> delivered;

    for (int f = 1; f * seconds <= at + 1e-9; ++f)
    {
      frame(seconds);

      for (const PlanScheduler::JobId id : ids)
        for (const std::any& leg : scheduler->collect(id).legs)
          delivered.emplace_back(f, std::any_cast<int>(leg));
    }

    return delivered;
  }

  TestClock clock;
  // Game seconds a real second.
  double pace = 1.0;
  sfs::WorkerPool pool;
  sfs::JobSystem jobs;
  std::unique_ptr<PlanScheduler> scheduler;
};

// Some real work, the time it takes varying with the thread's luck.
int busyWork(int seed)
{
  uint64_t x = static_cast<uint64_t>(seed) + 1;

  for (int i = 0; i < 20000 + (seed % 7) * 5000; ++i)
    x = x * 6364136223846793005ull + 1442695040888963407ull;

  return static_cast<int>(x % 1000);
}

// What a lockstep run of a busy mix of jobs (several steps, forks, look-ahead
// and submits from steps) delivers, frame by frame.
std::vector<std::pair<int, int>> busyRun(unsigned threads, uint64_t seed)
{
  sfs::JobSystem::LockstepTiming timing;
  timing.jitter = 0.5;
  timing.latency = sfs::JobSystem::LockstepTiming::Latency::Estimate;
  timing.seed = seed;
  timing.workers = 3;
  Lockstep run(threads, timing);
  std::vector<PlanScheduler::JobId> ids;
  std::mutex idsMutex;

  for (int j = 0; j < 8; ++j)
  {
    PlanScheduler::Request r;
    r.deadline = PlanScheduler::Deadline::in(0.5 * j);
    r.estimate = 0.1f + 0.05f * static_cast<float>(j % 3);
    r.label = "busy";
    r.lookAhead = j % 3 == 0;
    r.owner = static_cast<uint64_t>(j % 4);
    r.step = [j, steps = 0, &run, &ids, &idsMutex](
                 PlanScheduler::Context& ctx) mutable
    {
      ++steps;
      ctx.fork([j, steps](const std::atomic<bool>&) { busyWork(j + steps); });
      ctx.publish(std::any(j * 100 + steps * 10 + busyWork(j) % 10));

      // One step submits a job of its own, delivered with it.
      if (j == 2 && steps == 1)
      {
        const PlanScheduler::JobId id = run.scheduler->submitOne(
            9,
            "inner",
            PlanScheduler::Deadline(),
            [](const std::atomic<bool>&) { return std::any(9999); });
        const std::lock_guard lock(idsMutex);
        ids.push_back(id);
      }

      return steps < 3 ? PlanScheduler::Step::More : PlanScheduler::Step::Done;
    };
    ids.push_back(run.scheduler->submit(std::move(r)));
  }

  std::vector<std::pair<int, int>> delivered;

  for (int f = 1; f <= 60; ++f)
  {
    run.frame(0.05);
    const std::lock_guard lock(idsMutex);

    for (const PlanScheduler::JobId id : ids)
      for (const std::any& leg : run.scheduler->collect(id).legs)
        delivered.emplace_back(f, std::any_cast<int>(leg));
  }

  return delivered;
}

// The ids a lockstep run's background jobs get for what they submit to the
// scheduler, in the order the jobs were started, each job submitting two.
std::vector<PlanScheduler::JobId> heldIds(unsigned threads)
{
  Lockstep run(threads, {});
  std::vector<
      sfs::AsyncResult<std::pair<PlanScheduler::JobId, PlanScheduler::JobId>>>
      results;

  for (int j = 0; j < 16; ++j)
    results.push_back(run.jobs.submit(
        [j, &run]
        {
          busyWork(j);
          const auto work = [](const std::atomic<bool>&)
          { return std::any(1); };
          const PlanScheduler::JobId first = run.scheduler->submitOne(
              1, "held", PlanScheduler::Deadline(), work);
          const PlanScheduler::JobId second = run.scheduler->submitOne(
              2, "held", PlanScheduler::Deadline(), work);
          return std::pair(first, second);
        }));

  run.frame(0.05);
  std::vector<PlanScheduler::JobId> ids;

  for (const auto& result : results)
  {
    ids.push_back(result.get().first);
    ids.push_back(result.get().second);
  }

  return ids;
}

// Waits till the job's done or failed.
void waitFor(PlanScheduler& s, PlanScheduler::JobId id)
{
  waitUntil(
      [&]
      {
        const PlanScheduler::State st = s.state(id);
        return st == PlanScheduler::State::Done ||
               st == PlanScheduler::State::Failed;
      });
}
} // namespace

int main()
{
  TEST("its pool should be the machine's hardware threads - 2, at least 2")
  {
    PlanScheduler s;
    CHECK(s.threads() == PlanScheduler::defaultThreads());
    CHECK(s.threads() >= 2u);
  }

  TEST("earliest deadline first")
  {
    TestClock clock;
    PlanScheduler s(on(clock, 1));
    Gate gate;
    gate.hold(s, clock.now());
    std::mutex m;
    std::vector<int> order;
    std::vector<PlanScheduler::JobId> ids;
    const double deadlines[] = {3.0, 1.0, 4.0, 2.0};

    for (int i = 0; i < 4; ++i)
      ids.push_back(s.submitOne(static_cast<uint64_t>(i + 1),
                                "job",
                                clock.in(deadlines[i]),
                                [&, i](const std::atomic<bool>&)
                                {
                                  const std::lock_guard lock(m);
                                  order.push_back(i);
                                  return std::any(i);
                                }));

    gate.open = true;

    for (const auto id : ids)
      waitFor(s, id);

    CHECK(order == std::vector<int>({1, 3, 0, 2}));
    CHECK(s.stats().escalated == 1u); // (the gate only: asked for now)
  }

  TEST("a job that will miss its deadline is escalated to the top")
  {
    TestClock clock;
    PlanScheduler s(on(clock, 1));
    Gate gate;
    gate.hold(s, clock.now());
    std::mutex m;
    std::vector<int> order;
    const auto record = [&](int i)
    {
      return [&, i](PlanScheduler::Context& ctx)
      {
        const std::lock_guard lock(m);
        order.push_back(i);
        ctx.publish(i);
        return PlanScheduler::Step::Done;
      };
    };
    // 0: needed in 0.5 s, a quick one. 1: needed later, in 1 s, but its step
    // takes 2 s: it can't make it, its deadline's now.
    PlanScheduler::Request quick;
    quick.owner = 1;
    quick.deadline = clock.in(0.5);
    quick.step = record(0);
    PlanScheduler::Request slow;
    slow.owner = 2;
    slow.deadline = clock.in(1.0);
    slow.estimate = 2.0f;
    slow.step = record(1);
    const auto a = s.submit(quick);
    const auto b = s.submit(slow);
    gate.open = true;
    waitFor(s, a);
    waitFor(s, b);
    CHECK(order == std::vector<int>({1, 0}));
    CHECK(s.stats().escalated == 2u); // (the gate and the slow one)
  }

  TEST("fairness: one owner's work never holds every worker, so another's "
       "short job runs beside it")
  {
    // Two workers, one kept back: an owner holds at most one.
    TestClock clock;
    PlanScheduler s(on(clock, 2));
    std::atomic<bool> released{false};
    std::atomic<int> started{0}, running{0}, mostRunning{0};
    // Owner 1's work, each part held till it's let go.
    const auto held = [&]
    {
      ++started;
      const int now = ++running;
      int most = mostRunning;

      while (now > most && !mostRunning.compare_exchange_weak(most, now))
      {
      }

      waitUntil([&] { return released.load(); });
      --running;
    };
    // Owner 1: a coverage plan's shape (as many parallel tasks as there are
    // workers) and six plain plans, all needed now.
    std::vector<PlanScheduler::JobId> big;
    PlanScheduler::Request coverage;
    coverage.owner = 1;
    coverage.label = "coverage";
    coverage.deadline = clock.now();
    coverage.step =
        [&, forked = std::make_shared<bool>(false)](PlanScheduler::Context& ctx)
    {
      if (*forked)
        return PlanScheduler::Step::Done;

      *forked = true;

      for (unsigned i = 0; i < s.threads(); ++i)
        ctx.fork([&](const std::atomic<bool>&) { held(); });

      return PlanScheduler::Step::More;
    };
    big.push_back(s.submit(coverage));

    for (int i = 0; i < 6; ++i)
      big.push_back(s.submitOne(1,
                                "big",
                                clock.now(),
                                [&](const std::atomic<bool>&)
                                {
                                  held();
                                  return std::any(0);
                                }));

    waitUntil([&] { return started.load() > 0; });
    // Owner 2: one short one, asked after them all. It's done while owner 1's
    // one running part is still held.
    const auto small =
        s.submitOne(2,
                    "short",
                    clock.now(),
                    [](const std::atomic<bool>&) { return std::any(0); });
    waitFor(s, small);
    CHECK(started == 1);
    released = true;

    for (const auto id : big)
      waitFor(s, id);

    CHECK(mostRunning == 1);
  }

  TEST("streamed legs come in order, each once, never changed, the first "
       "before the job's done")
  {
    PlanScheduler s;
    PlanScheduler::Request r;
    r.owner = 1;
    r.label = "stream";
    // Each step waits for its leg to be collected, so the job's still running
    // when the first one is.
    std::atomic<std::size_t> seen{0};
    auto next = std::make_shared<std::size_t>(0);
    r.step = [next, &seen](PlanScheduler::Context& ctx)
    {
      ctx.publish(std::vector<int>(3, static_cast<int>(*next))); // (a leg)
      const std::size_t published = ++*next;
      waitUntil([&] { return seen.load() >= published; });
      return published < 5 ? PlanScheduler::Step::More
                           : PlanScheduler::Step::Done;
    };
    const auto id = s.submit(r);
    std::vector<std::vector<int>> legs;
    bool firstBeforeDone = false;

    for (;;)
    {
      const PlanScheduler::Collected c = s.collect(id);

      for (const std::any& leg : c.legs)
        legs.push_back(std::any_cast<std::vector<int>>(leg));

      seen = legs.size();

      if (!legs.empty() && c.state == PlanScheduler::State::Running)
        firstBeforeDone = true;

      if (c.state == PlanScheduler::State::Done ||
          c.state == PlanScheduler::State::Unknown)
        break;

      std::this_thread::sleep_for(1ms);
    }

    CHECK(firstBeforeDone);
    CHECK(legs.size() == 5u);

    for (std::size_t i = 0; i < legs.size(); ++i)
      CHECK(legs[i] == std::vector<int>(3, static_cast<int>(i)));

    // (Collected and done: forgotten.)
    CHECK(s.state(id) == PlanScheduler::State::Unknown);
  }

  TEST("cancel: a queued job never runs, a running one stops and publishes "
       "nothing more")
  {
    TestClock clock;
    PlanScheduler s(on(clock, 2));
    std::atomic<int> ranQueued{0};
    std::atomic<int> steps{0};
    std::atomic<bool> sawCancel{false};
    PlanScheduler::Request r;
    r.owner = 1;
    r.deadline = clock.now();
    r.step = [&](PlanScheduler::Context& ctx)
    {
      ++steps;
      waitUntil([&] { return ctx.cancelled(); });
      sawCancel = true;
      ctx.publish(1);
      return PlanScheduler::Step::More;
    };
    const auto running = s.submit(r);
    waitUntil([&] { return steps.load() > 0; });
    Gate gate;
    gate.hold(s, clock.now(), 7); // (the other worker held)
    // Both workers are busy, so this one's still queued when it's cancelled.
    const auto queued = s.submitOne(2,
                                    "queued",
                                    clock.now(),
                                    [&](const std::atomic<bool>&)
                                    {
                                      ++ranQueued;
                                      return std::any(0);
                                    });
    s.cancel(queued);
    s.cancel(running);
    gate.open = true;
    waitUntil([&] { return s.pending() == 0u; });
    CHECK(ranQueued == 0);
    CHECK(sawCancel);
    CHECK(steps == 1);
    CHECK(s.state(running) == PlanScheduler::State::Unknown);
    CHECK(s.collect(running).legs.empty());
  }

  TEST("wanted: a job that's no longer wanted runs no further step")
  {
    TestClock clock;
    PlanScheduler s(on(clock, 2));
    std::atomic<bool> wanted{true};
    std::atomic<int> steps{0};
    PlanScheduler::Request r;
    r.owner = 1;
    r.deadline = clock.now();
    r.wanted = [&] { return wanted.load(); };
    // The third step ends once the job's no longer wanted.
    r.step = [&](PlanScheduler::Context& ctx)
    {
      ctx.publish(++steps);

      if (steps == 3)
        waitUntil([&] { return !wanted.load(); });

      return steps < 1000 ? PlanScheduler::Step::More
                          : PlanScheduler::Step::Done;
    };
    const auto job = s.submit(r);
    waitUntil([&] { return steps.load() == 3; });
    wanted = false;
    waitUntil([&] { return s.state(job) == PlanScheduler::State::Unknown; });
    waitUntil([&] { return s.pending() == 0u; });
    CHECK(steps == 3);
    // One never wanted never runs: it's dropped before the job asked after it
    // is taken.
    std::atomic<int> ran{0};
    PlanScheduler::Request never;
    never.owner = 2;
    never.deadline = clock.now();
    never.wanted = [] { return false; };
    never.step = [&](PlanScheduler::Context&)
    {
      ++ran;
      return PlanScheduler::Step::Done;
    };
    const auto dropped = s.submit(never);
    const auto after =
        s.submitOne(3,
                    "after",
                    clock.now(),
                    [](const std::atomic<bool>&) { return std::any(0); });
    waitFor(s, after);
    CHECK(ran == 0);
    CHECK(s.state(dropped) == PlanScheduler::State::Unknown);
  }

  TEST("under load, look-ahead work with plenty of slack is deferred first; "
       "it runs once the load drops")
  {
    TestClock clock;
    PlanScheduler::Settings settings = on(clock, 2);
    settings.shedSlack = 5.0f;
    PlanScheduler s(settings);
    Gate gate;
    // (One worker busy: the last one's kept for what's needed.)
    gate.hold(s, clock.now());
    std::atomic<bool> aheadRan{false}, urgentRan{false}, closeRan{false};
    const auto ahead = s.submitOne(
        1,
        "ahead",
        clock.in(30.0),
        [&](const std::atomic<bool>&)
        {
          aheadRan = true;
          return std::any(0);
        },
        true);
    const auto close = s.submitOne(
        2,
        "ahead, close",
        clock.in(1.0), // (within shedSlack: not deferred)
        [&](const std::atomic<bool>&)
        {
          closeRan = true;
          return std::any(0);
        },
        true);
    const auto urgent = s.submitOne(3,
                                    "urgent",
                                    clock.now(),
                                    [&](const std::atomic<bool>&)
                                    {
                                      urgentRan = true;
                                      return std::any(0);
                                    });
    waitFor(s, urgent);
    waitFor(s, close);
    CHECK(urgentRan);
    CHECK(closeRan);
    CHECK(!aheadRan);
    CHECK(s.stats().deferred == 1u);
    gate.open = true; // (the load drops)
    waitFor(s, ahead);
    CHECK(aheadRan);
  }

  TEST("parallel tasks inside a job: they run side by side, and its next "
       "step waits for all of them")
  {
    // A worker for each task whatever the machine. Each task waits till all
    // three have started, so they only finish if they ran side by side.
    PlanScheduler::Settings settings;
    settings.threads = 4;
    PlanScheduler s(settings);
    auto results = std::make_shared<std::vector<int>>(3, 0);
    auto arrived = std::make_shared<std::atomic<int>>(0);
    auto phase = std::make_shared<int>(0);
    PlanScheduler::Request r;
    r.owner = 1;
    r.step = [results, arrived, phase](PlanScheduler::Context& ctx)
    {
      if ((*phase)++ == 0)
      {
        for (int i = 0; i < 3; ++i)
          ctx.fork(
              [results, arrived, i](const std::atomic<bool>&)
              {
                ++*arrived;
                waitUntil([&] { return arrived->load() == 3; });
                (*results)[static_cast<std::size_t>(i)] = i + 1;
              });

        return PlanScheduler::Step::More;
      }

      ctx.publish((*results)[0] + (*results)[1] + (*results)[2]);
      return PlanScheduler::Step::Done;
    };
    const auto id = s.submit(r);
    int sum = 0;

    for (;;)
    {
      const PlanScheduler::Collected c = s.collect(id);

      for (const std::any& leg : c.legs)
        sum = std::any_cast<int>(leg);

      if (c.state == PlanScheduler::State::Done)
        break;

      std::this_thread::sleep_for(1ms);
    }

    CHECK(sum == 6);
  }

  TEST("a step that throws fails its job, logged; nothing escapes")
  {
    PlanScheduler s;
    const auto id = s.submitOne(1,
                                "throws",
                                Clock::now(),
                                [](const std::atomic<bool>&) -> std::any
                                { throw std::runtime_error("test error"); });
    waitFor(s, id);
    CHECK(s.collect(id).state == PlanScheduler::State::Failed);
    // (And it goes on.)
    const auto ok =
        s.submitOne(1,
                    "fine",
                    Clock::now(),
                    [](const std::atomic<bool>&) { return std::any(1); });
    waitFor(s, ok);
    CHECK(s.collect(ok).state == PlanScheduler::State::Done);
  }

  TEST("a leg published after its deadline is a miss, counted")
  {
    TestClock clock;
    PlanScheduler s(on(clock, 2));
    // On time: no miss.
    const auto onTime =
        s.submitOne(1,
                    "on time",
                    clock.now(),
                    [](const std::atomic<bool>&) { return std::any(0); });
    waitFor(s, onTime);
    CHECK(s.stats().misses == 0u);
    // Its search takes 0.3 s.
    const auto late = s.submitOne(1,
                                  "late",
                                  clock.now(),
                                  [&clock](const std::atomic<bool>&)
                                  {
                                    clock.advance(0.3);
                                    return std::any(0);
                                  });
    waitFor(s, late);
    CHECK(s.stats().misses == 1u);
    CHECK(std::abs(s.stats().latestMiss - 0.3) < 1e-6);
  }

  TEST("release: what's let go is freed on a worker, never the caller's "
       "thread; a job forgotten (collected finished, cancelled) the same")
  {
    struct Heavy
    {
      explicit Heavy(std::atomic<std::thread::id>* f) : freedOn(f) {}
      Heavy(const Heavy&) = delete;
      std::atomic<std::thread::id>* freedOn;
      ~Heavy() { freedOn->store(std::this_thread::get_id()); }
    };
    PlanScheduler s;
    std::atomic<std::thread::id> freed{};
    s.release(std::make_shared<Heavy>(&freed));
    waitUntil([&] { return freed.load() != std::thread::id{}; });
    CHECK(freed.load() != std::this_thread::get_id());
    // (A finished job's step held it last: collected, freed on a worker.)
    std::atomic<std::thread::id> jobFreed{};
    {
      auto held = std::make_shared<Heavy>(&jobFreed);
      const PlanScheduler::JobId id =
          s.submitOne(1,
                      "holds",
                      Clock::now(),
                      [held](const std::atomic<bool>&) { return std::any(0); });
      held.reset();
      waitFor(s, id);
      s.collect(id);
    }
    waitUntil([&] { return jobFreed.load() != std::thread::id{}; });
    CHECK(jobFreed.load() != std::this_thread::get_id());
  }

  TEST("collected false: a job is forgotten as it ends (done, failed, "
       "cancelled), what it holds freed on a worker")
  {
    struct Heavy
    {
      explicit Heavy(std::atomic<int>* f, std::atomic<bool>* other)
          : freed(f), onOtherThread(other), made(std::this_thread::get_id())
      {
      }
      Heavy(const Heavy&) = delete;
      std::atomic<int>* freed;
      std::atomic<bool>* onOtherThread;
      std::thread::id made;
      ~Heavy()
      {
        if (std::this_thread::get_id() != made)
          *onOtherThread = true;

        ++*freed;
      }
    };
    PlanScheduler::Settings settings;
    settings.threads = 2;
    PlanScheduler s(settings);
    std::atomic<int> freed{0};
    std::atomic<bool> onWorker{false};
    std::atomic<int> ended{0};
    const auto uncollected = [&](uint64_t owner, int outcome)
    {
      PlanScheduler::Request r;
      r.owner = owner;
      r.label = "answers by responder";
      r.collected = false;
      r.step = [held = std::make_shared<Heavy>(&freed, &onWorker),
                outcome,
                &ended](PlanScheduler::Context& ctx)
      {
        if (outcome == 2)
        {
          waitUntil([&] { return ctx.cancelled(); });
          return PlanScheduler::Step::Done;
        }

        ++ended;

        if (outcome == 1)
          throw std::runtime_error("no way through");

        return PlanScheduler::Step::Done;
      };
      return s.submit(std::move(r));
    };
    const PlanScheduler::JobId done = uncollected(1, 0);
    const PlanScheduler::JobId failed = uncollected(2, 1);
    const PlanScheduler::JobId cancelled = uncollected(3, 2);
    waitUntil([&] { return ended.load() == 2; });
    s.cancel(cancelled);
    waitUntil([&] { return freed.load() == 3; });
    CHECK(onWorker.load());
    CHECK(s.state(done) == PlanScheduler::State::Unknown);
    CHECK(s.state(failed) == PlanScheduler::State::Unknown);
    CHECK(s.state(cancelled) == PlanScheduler::State::Unknown);
    waitUntil([&] { return s.pending() == 0u; });
    // A collected job (the default) still waits for its collect().
    const PlanScheduler::JobId kept =
        s.submitOne(4,
                    "kept",
                    Clock::now(),
                    [](const std::atomic<bool>&) { return std::any(1); });
    waitFor(s, kept);
    CHECK(s.state(kept) == PlanScheduler::State::Done);
    CHECK(s.collect(kept).legs.size() == 1u);
    CHECK(s.state(kept) == PlanScheduler::State::Unknown);
  }

  TEST("lockstep: 1 and 8 real threads should deliver the same legs at the "
       "same frames")
  {
    const std::vector<std::pair<int, int>> one = busyRun(1, 7);
    const std::vector<std::pair<int, int>> eight = busyRun(8, 7);
    // Every job's three steps and the inner job.
    CHECK(one.size() == 8u * 3u + 1u);
    CHECK(one == eight);
    // Spread over frames by the estimates, not all at the first.
    CHECK(!one.empty() && one.back().first > one.front().first);
  }

  TEST("lockstep: background jobs' submits should get the same ids on 1 and "
       "8 real threads")
  {
    const std::vector<PlanScheduler::JobId> one = heldIds(1);
    CHECK(one.size() == 32u);
    CHECK(one == heldIds(8));
    std::vector<PlanScheduler::JobId> sorted = one;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
  }

  TEST("lockstep: the jitter should be the same for a seed, another's not")
  {
    CHECK(busyRun(4, 11) == busyRun(2, 11));
    CHECK(busyRun(4, 11) != busyRun(4, 12));
  }

  TEST("lockstep: with no latency every step is delivered at the next frame")
  {
    Lockstep run(4, {});
    PlanScheduler::Request r;
    r.label = "three steps";
    r.step = [steps = 0](PlanScheduler::Context& ctx) mutable
    {
      ctx.publish(std::any(++steps));
      return steps < 3 ? PlanScheduler::Step::More : PlanScheduler::Step::Done;
    };
    const PlanScheduler::JobId id = run.scheduler->submit(std::move(r));
    CHECK(run.scheduler->state(id) == PlanScheduler::State::Queued);
    CHECK(run.playTo(0.1, 0.1, {id}) ==
          (std::vector<std::pair<int, int>>{{1, 1}, {1, 2}, {1, 3}}));
  }

  TEST("lockstep: the estimate latency should delay delivery by the estimate "
       "times the scale")
  {
    sfs::JobSystem::LockstepTiming timing;
    timing.latency = sfs::JobSystem::LockstepTiming::Latency::Estimate;
    timing.scale = 2.0;
    Lockstep run(4, timing);
    PlanScheduler::Request r;
    r.estimate = 0.25f;
    r.label = "half a second";
    r.step = [](PlanScheduler::Context& ctx)
    {
      ctx.publish(std::any(1));
      return PlanScheduler::Step::Done;
    };
    const PlanScheduler::JobId id = run.scheduler->submit(std::move(r));
    // Started as it was asked, done 0.5 s on: at the fifth frame's boundary.
    CHECK(run.playTo(1.0, 0.1, {id}) ==
          (std::vector<std::pair<int, int>>{{5, 1}}));
  }

  TEST("lockstep: escalation should go by virtual time")
  {
    sfs::JobSystem::LockstepTiming timing;
    timing.latency = sfs::JobSystem::LockstepTiming::Latency::Estimate;
    timing.workers = 1;
    Lockstep run(8, timing, 0);
    const auto job = [&run](int value, double neededIn, float estimate)
    {
      PlanScheduler::Request r;
      r.deadline = run.clock.in(neededIn);
      r.estimate = estimate;
      r.label = "job";
      r.owner = static_cast<uint64_t>(value);
      r.step = [value](PlanScheduler::Context& ctx)
      {
        ctx.publish(std::any(value));
        return PlanScheduler::Step::Done;
      };
      return run.scheduler->submit(std::move(r));
    };
    // The later deadline will miss it: it goes first, done 5 s on, and the
    // other after it, at 6 s.
    const PlanScheduler::JobId soon = job(1, 3.0, 1.0f);
    const PlanScheduler::JobId missing = job(2, 4.0, 5.0f);
    CHECK(run.playTo(8.0, 1.0, {soon, missing}) ==
          (std::vector<std::pair<int, int>>{{5, 2}, {6, 1}}));
    CHECK(run.scheduler->stats().escalated == 2u);
  }

  TEST("lockstep: look-ahead work should be shed under load till its due "
       "virtual time")
  {
    sfs::JobSystem::LockstepTiming timing;
    timing.latency = sfs::JobSystem::LockstepTiming::Latency::Estimate;
    timing.workers = 2;
    Lockstep run(8, timing);
    const auto job = [&run](
                         int value, double neededIn, float estimate, bool ahead)
    {
      PlanScheduler::Request r;
      r.deadline = run.clock.in(neededIn);
      r.estimate = estimate;
      r.label = "job";
      r.lookAhead = ahead;
      r.owner = static_cast<uint64_t>(value);
      r.step = [value](PlanScheduler::Context& ctx)
      {
        ctx.publish(std::any(value));
        return PlanScheduler::Step::Done;
      };
      return run.scheduler->submit(std::move(r));
    };
    const PlanScheduler::JobId busy = job(1, 0.0, 30.0f, false);
    // Due at 20 - 1 - shedSlack (5): starts 14 s on, done at 15 s.
    const PlanScheduler::JobId ahead = job(2, 20.0, 1.0f, true);
    CHECK(run.playTo(31.0, 1.0, {busy, ahead}) ==
          (std::vector<std::pair<int, int>>{{15, 2}, {30, 1}}));
    CHECK(run.scheduler->stats().deferred == 1u);
  }

  TEST("lockstep: a job cancelled while it runs in virtual time delivers "
       "nothing, its cancel flag never raised while it ran")
  {
    sfs::JobSystem::LockstepTiming timing;
    timing.latency = sfs::JobSystem::LockstepTiming::Latency::Estimate;
    Lockstep run(4, timing);
    std::atomic<bool> sawCancel = false;
    std::atomic<bool> readsLive = false;
    std::atomic<int> innerRan = 0;
    PlanScheduler::Request r;
    r.estimate = 5.0f;
    r.label = "cancelled";
    r.step = [&](PlanScheduler::Context& ctx)
    {
      const sfs::detail::JobCapture* capture =
          sfs::detail::JobCapture::current();
      readsLive = capture && capture->readsLive();
      ctx.publish(std::any(1));
      run.scheduler->submitOne(2,
                               "inner",
                               PlanScheduler::Deadline(),
                               [&innerRan](const std::atomic<bool>&)
                               {
                                 ++innerRan;
                                 return std::any(2);
                               });
      sawCancel = ctx.cancelled();
      return PlanScheduler::Step::Done;
    };
    const PlanScheduler::JobId id = run.scheduler->submit(std::move(r));
    run.frame(1.0);
    CHECK(run.scheduler->state(id) == PlanScheduler::State::Running);
    CHECK(run.scheduler->pending() == 1u);
    run.scheduler->cancel(id);
    CHECK(run.playTo(10.0, 1.0, {id}).empty());
    CHECK(!sawCancel);
    // What it read of the game is as it stood at the boundary.
    CHECK(readsLive);
    CHECK(innerRan.load() == 0);
    CHECK(run.scheduler->state(id) == PlanScheduler::State::Unknown);
    CHECK(run.scheduler->pending() == 0u);
  }

  TEST("lockstep: a game-seconds deadline should go by the pace")
  {
    sfs::JobSystem::LockstepTiming timing;
    timing.latency = sfs::JobSystem::LockstepTiming::Latency::Estimate;
    timing.workers = 2;
    Lockstep run(4, timing);
    run.pace = 2.0;
    const auto job = [&run](int value,
                            PlanScheduler::Deadline deadline,
                            float estimate,
                            bool ahead)
    {
      PlanScheduler::Request r;
      r.deadline = deadline;
      r.estimate = estimate;
      r.label = "job";
      r.lookAhead = ahead;
      r.owner = static_cast<uint64_t>(value);
      r.step = [value](PlanScheduler::Context& ctx)
      {
        ctx.publish(std::any(value));
        return PlanScheduler::Step::Done;
      };
      return run.scheduler->submit(std::move(r));
    };
    const PlanScheduler::JobId busy = job(1, {}, 30.0f, false);
    // 16 game seconds at twice real time: needed 8 s on, so due 8 - 1 - 5 s
    // on, and done at 3 s (at the game's own pace, 11 s).
    const PlanScheduler::JobId ahead =
        job(2, PlanScheduler::Deadline::in(16.0), 1.0f, true);
    CHECK(run.playTo(5.0, 1.0, {busy, ahead}) ==
          (std::vector<std::pair<int, int>>{{3, 2}}));
  }

  TEST("a job's tasks should be timed as job/ and its label's kind")
  {
    const std::filesystem::path report =
        std::filesystem::temp_directory_path() / "sfs-scheduler-kinds.json";
    sfs::profiling::configure({.report = report});
    TestClock clock;
    {
      PlanScheduler s(on(clock, 2));
      const auto work = [](const std::atomic<bool>&) { return std::any(0); };
      const PlanScheduler::JobId trip =
          s.submitOne(1, "Sweeper 1: trip", clock.now(), work);
      const PlanScheduler::JobId graph =
          s.submitOne(2, "coarse graph", clock.now(), work);
      waitUntil(
          [&] { return s.collect(trip).state == PlanScheduler::State::Done; });
      waitUntil(
          [&] { return s.collect(graph).state == PlanScheduler::State::Done; });
    }
    sfs::profiling::endFrame();
    sfs::profiling::finish();
    sfs::profiling::configure({});
    std::ifstream in(report);
    const nlohmann::json rows = nlohmann::json::parse(in, nullptr, false)
                                    .value("scopes", nlohmann::json());
    const auto calls = [&rows](const std::string& name)
    {
      for (const nlohmann::json& row : rows)
        if (row.value("name", "") == name)
          return row.value("calls", 0);

      return 0;
    };
    CHECK(calls("job/trip") == 1);
    CHECK(calls("job/coarse graph") == 1);
    std::filesystem::remove(report);
  }

  return testing::report("schedulerTests");
}
