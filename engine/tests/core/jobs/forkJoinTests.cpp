#include "../../testHarness.h"
#include "engine/core/jobs/forkJoin.h"
#include "engine/core/jobs/workerPool.h"

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>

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
} // namespace

int main()
{
  TEST("a fork with no pool should run on the thread that joins it")
  {
    std::thread::id ranOn;
    Fork fork(nullptr, [&] { ranOn = std::this_thread::get_id(); });
    CHECK(!fork.done());
    fork.join();
    CHECK(fork.done());
    CHECK(ranOn == std::this_thread::get_id());
  }

  TEST("a fork a free thread takes should run there, and the join wait for "
       "it")
  {
    WorkerPool pool(2);
    std::atomic<bool> started = false;
    std::atomic<bool> release = false;
    std::thread::id ranOn;
    Fork fork(&pool,
              [&]
              {
                started = true;
                waitFor([&] { return release.load(); });
                ranOn = std::this_thread::get_id();
              });
    waitFor([&] { return started.load(); });
    std::thread releaser(
        [&]
        {
          std::this_thread::sleep_for(std::chrono::milliseconds(20));
          release = true;
        });
    fork.join();
    releaser.join();
    CHECK(fork.done());
    CHECK(ranOn != std::this_thread::get_id());
  }

  TEST("joining a fork no thread has started should run it here, never wait "
       "for the pool")
  {
    // The pool's only thread is held, so the fork queued behind it never
    // starts there: the join runs it, and the queued copy then does nothing.
    WorkerPool pool(1);
    std::atomic<bool> release = false;
    std::atomic<bool> holding = false;
    pool.submit(
        [&]
        {
          holding = true;
          waitFor([&] { return release.load(); });
        });
    waitFor([&] { return holding.load(); });
    std::atomic<int> ran = 0;
    std::thread::id ranOn;
    {
      Fork fork(&pool,
                [&]
                {
                  ++ran;
                  ranOn = std::this_thread::get_id();
                });
      fork.join();
    }
    CHECK(ranOn == std::this_thread::get_id());
    release = true;
    waitFor([&] { return pool.pending() == 0u; });
    CHECK(ran == 1);
  }

  TEST("a fork cancelled before any thread started it should never run")
  {
    WorkerPool pool(1);
    std::atomic<bool> release = false;
    std::atomic<bool> holding = false;
    pool.submit(
        [&]
        {
          holding = true;
          waitFor([&] { return release.load(); });
        });
    waitFor([&] { return holding.load(); });
    std::atomic<int> ran = 0;
    Fork fork(&pool, [&] { ++ran; });
    fork.cancel();
    CHECK(fork.done());
    fork.join();
    release = true;
    waitFor([&] { return pool.pending() == 0u; });
    CHECK(ran == 0);
  }

  TEST("an exception the work throws should be thrown again by the join")
  {
    WorkerPool pool(2);
    Fork fork(&pool, [] { throw std::runtime_error("broken"); });
    bool caught = false;

    try
    {
      fork.join();
    }
    catch (const std::runtime_error&)
    {
      caught = true;
    }

    CHECK(caught);
  }

  TEST("a fork going out of scope should join it, and a moved one be joined "
       "once")
  {
    WorkerPool pool(2);
    std::atomic<int> ran = 0;
    {
      Fork first(&pool, [&] { ++ran; });
      Fork moved(std::move(first));
      Fork other(nullptr, [&] { ++ran; });
      other = std::move(moved);
    }
    CHECK(ran == 2);
  }

  return testing::report("forkJoinTests");
}
