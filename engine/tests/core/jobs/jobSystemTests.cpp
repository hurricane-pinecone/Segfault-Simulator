#include "../../testHarness.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobCapture.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/logger/logger.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace sfs;

namespace
{
// Waits until `done` holds. Something that never happens shows as a hang,
// which ctest's timeout reports.
template <typename Done>
void waitFor(Done done)
{
  while (!done())
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

void sleepMs(int ms)
{
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
} // namespace

int main()
{
  std::vector<std::string> lines;
  const Logger::SinkId sink =
      Logger::addSink([&lines](Logger::Level, const std::string& line)
                      { lines.push_back(line); });

  TEST("a job's result should be ready once it has run, off the calling "
       "thread")
  {
    JobSystem jobs(2);
    const std::thread::id caller = std::this_thread::get_id();
    AsyncResult<bool> elsewhere =
        jobs.submit([caller] { return std::this_thread::get_id() != caller; });
    waitFor([&] { return elsewhere.ready(); });
    CHECK(!elsewhere.failed());
    CHECK(elsewhere.get());
    CHECK(elsewhere.take());
    CHECK(!elsewhere.valid());

    std::atomic<int> ran = 0;
    AsyncResult<void> done = jobs.submit([&ran] { ++ran; });
    done.wait();
    CHECK(done.ready());
    CHECK(ran == 1);
  }

  TEST("a job that throws should be logged and failed, its result the "
       "default")
  {
    JobSystem jobs(1);
    lines.clear();
    AsyncResult<int> broken = jobs.submit(
        []() -> int { throw std::runtime_error("a broken build"); });
    broken.wait();
    CHECK(broken.failed());
    CHECK(broken.get() == 0);
    CHECK(lines.size() == 1u &&
          lines[0].find("a broken build") != std::string::npos);
  }

  TEST("in lockstep a job's result should be ready at the next boundary, "
       "however long it took")
  {
    JobSystem jobs(4);
    jobs.setLockstep(true);
    AsyncResult<int> slow = jobs.submit(
        []
        {
          sleepMs(60);
          return 1;
        });
    AsyncResult<int> fast = jobs.submit([] { return 2; });
    // Long after the fast one has run, neither is ready before the boundary.
    sleepMs(20);
    CHECK(!fast.ready());
    CHECK(!slow.ready());
    // The boundary waits for the slow one.
    jobs.deliver();
    CHECK(fast.ready() && fast.get() == 2);
    CHECK(slow.ready() && slow.get() == 1);

    // One submitted after the boundary waits for the next.
    AsyncResult<int> next = jobs.submit([] { return 3; });
    sleepMs(20);
    CHECK(!next.ready());
    jobs.deliver();
    CHECK(next.ready() && next.get() == 3);
  }

  TEST("in lockstep the jobs' log lines should be written at the boundary, "
       "in submission order, across 8 threads")
  {
    JobSystem jobs(8);
    jobs.setLockstep(true);
    lines.clear();
    std::vector<AsyncResult<void>> results;

    // Later ones finish first.
    for (int i = 0; i < 32; ++i)
      results.push_back(jobs.submit(
          [i]
          {
            sleepMs((32 - i) % 5);
            LOG_INFO("job " + std::to_string(i) + " says hello");
          }));

    sleepMs(30);
    CHECK(lines.empty());
    jobs.deliver();
    CHECK(lines.size() == 32u);
    bool ordered = lines.size() == 32u;

    for (std::size_t i = 0; ordered && i < lines.size(); ++i)
      ordered = lines[i].find("job " + std::to_string(i) + " says") !=
                std::string::npos;

    CHECK(ordered);
  }

  TEST("in lockstep a job's own submit should start once it's delivered")
  {
    JobSystem jobs(2);
    jobs.setLockstep(true);
    AsyncResult<int> inner;
    std::atomic<bool> innerRan = false;
    AsyncResult<void> outer = jobs.submit(
        [&]
        {
          inner = jobs.submit(
              [&innerRan]
              {
                innerRan = true;
                return 7;
              });
        });
    sleepMs(20);
    CHECK(!innerRan);
    jobs.deliver();
    CHECK(outer.ready());
    CHECK(inner.valid() && !inner.ready());
    jobs.deliver();
    CHECK(innerRan);
    CHECK(inner.ready() && inner.get() == 7);
  }

  TEST("runNow should run a batch in parallel, wait for it, and leave what "
       "it held to its caller")
  {
    JobSystem jobs(4);
    jobs.setLockstep(true);
    lines.clear();
    std::atomic<int> inside = 0;
    std::atomic<int> most = 0;
    std::vector<std::shared_ptr<detail::JobState>> batch;
    std::vector<std::shared_ptr<detail::JobResult<int>>> runs;

    for (int i = 0; i < 4; ++i)
    {
      runs.push_back(detail::makeJob(
          [&, i]
          {
            const int now = ++inside;
            int seen = most.load();

            while (now > seen && !most.compare_exchange_weak(seen, now))
            {
            }

            // Each waits till all four are in, or a while: run in parallel.
            for (int spin = 0; spin < 200 && inside.load() < 4; ++spin)
              sleepMs(1);

            LOG_INFO("batch " + std::to_string(i));
            return i * 10;
          }));
      batch.push_back(runs.back());
    }

    jobs.runNow(batch);
    CHECK(most.load() == 4);
    CHECK(lines.empty());
    CHECK(runs[2]->value == 20);
    runs[1]->capture().commit();
    CHECK(lines.size() == 1u && lines[0].find("batch 1") != std::string::npos);
  }

  TEST("a client should be told of each frame boundary till it's detached")
  {
    struct Counter : JobSystem::Client
    {
      int boundaries = 0;

      void atFrameBoundary() override { ++boundaries; }
    };

    JobSystem jobs(1);
    Counter counter;
    jobs.attach(counter);
    jobs.deliver();
    jobs.setLockstep(true);
    jobs.deliver();
    jobs.detach(counter);
    jobs.deliver();
    CHECK(counter.boundaries == 2);
  }

  TEST("normal runs should log from the job at once and need no boundary")
  {
    JobSystem jobs(2);
    lines.clear();
    AsyncResult<void> done = jobs.submit([] { LOG_INFO("straight away"); });
    waitFor([&] { return done.ready(); });
    CHECK(lines.size() == 1u);
  }

  TEST("stopping should drop the jobs not started, and refuse new ones")
  {
    JobSystem jobs(1);
    std::atomic<bool> started = false;
    std::atomic<bool> release = false;
    AsyncResult<int> running = jobs.submit(
        [&]
        {
          started = true;
          waitFor([&] { return release.load(); });
          return 1;
        });
    AsyncResult<int> queued = jobs.submit([] { return 2; });
    waitFor([&] { return started.load(); });
    std::thread stopper([&] { jobs.stop(); });
    // Once a submit is refused, stop() has begun: the queued job won't
    // start, whenever the running one ends.
    waitFor([&] { return jobs.submit([] { return 0; }).failed(); });
    release = true;
    stopper.join();
    CHECK(running.ready() && running.get() == 1);
    CHECK(queued.failed());
    AsyncResult<int> late = jobs.submit([] { return 3; });
    CHECK(late.failed());
  }

  TEST("a lockstep job dropped unrun should be ready and failed at once, as "
       "in a normal run")
  {
    WorkerPool pool(1);
    JobSystem jobs(&pool);
    jobs.setLockstep(true);
    std::atomic<bool> release = false;
    pool.submit([&] { waitFor([&] { return release.load(); }); });
    AsyncResult<int> dropped = jobs.submit([] { return 1; });
    jobs.stop();
    release = true;
    waitFor([&] { return dropped.ready(); });
    CHECK(dropped.failed());
    CHECK(dropped.get() == 0);
  }

  TEST("job systems should share a pool, one stopping without stopping the "
       "other's jobs")
  {
    WorkerPool pool(1);
    JobSystem first(&pool);
    JobSystem second(&pool);
    std::atomic<bool> release = false;
    std::thread::id poolThread;
    pool.submit(
        [&]
        {
          poolThread = std::this_thread::get_id();
          waitFor([&] { return release.load(); });
        });
    AsyncResult<std::thread::id> dropped =
        first.submit([] { return std::this_thread::get_id(); });
    AsyncResult<std::thread::id> kept =
        second.submit([] { return std::this_thread::get_id(); });
    first.stop();
    release = true;
    waitFor([&] { return kept.ready() && dropped.failed(); });
    CHECK(kept.get() == poolThread);
    CHECK(first.submit([] { return std::thread::id(); }).failed());
  }

  Logger::removeSink(sink);
  return testing::report("jobSystemTests");
}
