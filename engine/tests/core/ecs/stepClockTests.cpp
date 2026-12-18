#include "../../testHarness.h"
#include "engine/core/ecs/stepClock.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <thread>

using namespace sfs;

namespace
{
bool near(double a, double b) { return std::abs(a - b) < 1e-12; }

double since(const StepClock& clock, StepClock::Clock::time_point from)
{
  return std::chrono::duration<double>(clock.realNow() - from).count();
}
} // namespace

int main()
{
  TEST("a frame should be one step of its scaled time without a step cap")
  {
    StepClock clock;
    clock.setTimeScale(2.0);
    const StepClock::Steps steps = clock.beginFrame(0.1, true);
    CHECK(steps.count == 1);
    CHECK(near(steps.gameTime, 0.2));
    CHECK(near(steps.step, 0.2));
    CHECK(clock.frame() == 1);
    CHECK(near(clock.realTime(), 0.1));
  }

  TEST("a frame longer than the step cap should split into equal steps, "
       "no more than the most allowed")
  {
    StepClock clock;
    clock.setMaxTimeStep(0.02, 4);
    const StepClock::Steps split = clock.beginFrame(0.05, true);
    CHECK(split.count == 3);
    CHECK(near(split.step * split.count, 0.05));

    const StepClock::Steps capped = clock.beginFrame(1.0, true);
    CHECK(capped.count == 4);
    CHECK(near(capped.gameTime, 0.08));
  }

  TEST("game time should be what the steps advanced it by")
  {
    StepClock clock;
    clock.setMaxTimeStep(1.0 / 120.0, 8);

    for (int frame = 0; frame < 60; ++frame)
    {
      const StepClock::Steps steps = clock.beginFrame(1.0 / 60.0, true);

      for (int i = 0; i < steps.count; ++i)
        clock.beginStep(steps.step);
    }

    CHECK(std::abs(clock.gameTime() - 1.0) < 1e-9);
    CHECK(clock.frame() == 60);
  }

  TEST("the step count should count every step of every frame, and none "
       "before the first")
  {
    StepClock clock;
    CHECK(clock.step() == 0);
    clock.setMaxTimeStep(0.02, 4);
    uint64_t begun = 0;

    for (const double frame : {0.05, 0.01, 1.0})
    {
      const StepClock::Steps steps = clock.beginFrame(frame, true);

      for (int i = 0; i < steps.count; ++i)
      {
        clock.beginStep(steps.step);
        ++begun;
        CHECK(clock.step() == begun);
      }
    }

    // Three steps, one, then four at the cap.
    CHECK(clock.step() == 8);
    CHECK(clock.frame() == 3);
  }

  TEST("under fixed frames the pace should be the time scale at once, and "
       "the real clock the start plus the frames' time")
  {
    StepClock clock;
    clock.setTimeScale(3.0);
    clock.beginFrame(0.5, true);
    CHECK(near(clock.pace(), 3.0));

    const StepClock::Clock::time_point start = clock.realNow();
    clock.beginFrame(0.25, true);
    CHECK(std::abs(since(clock, start) - 0.25) < 1e-6);
  }

  TEST("under measured frames the pace should ease toward a new time scale")
  {
    StepClock clock;
    clock.beginFrame(1.0 / 60.0, false);
    CHECK(near(clock.pace(), 1.0));

    clock.setTimeScale(4.0);
    clock.beginFrame(1.0 / 60.0, false);
    CHECK(clock.pace() > 1.0 && clock.pace() < 4.0);

    for (int frame = 0; frame < 600; ++frame)
      clock.beginFrame(1.0 / 60.0, false);

    CHECK(std::abs(clock.pace() - 4.0) < 1e-6);
  }

  TEST("a clock no frame has begun on should pace at its time scale")
  {
    StepClock clock;
    clock.setTimeScale(0.5);
    CHECK(near(clock.pace(), 0.5));
    CHECK(clock.frame() == 0);
  }

  TEST("before its first frame its real now should stay when it was made")
  {
    StepClock clock;
    const StepClock::Clock::time_point made = clock.realNow();
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(clock.realNow() == made);
  }

  TEST("a worker should read its real now and pace while frames begin")
  {
    StepClock clock;
    std::atomic<bool> stop = false;
    std::atomic<int> backwards = 0;
    std::thread worker(
        [&]
        {
          StepClock::Clock::time_point last = clock.realNow();

          while (!stop)
          {
            const StepClock::Clock::time_point now = clock.realNow();
            backwards += now < last;
            last = now;
            backwards += clock.pace() <= 0.0;
          }
        });

    for (int i = 0; i < 2000; ++i)
      clock.beginFrame(0.001, true);

    stop = true;
    worker.join();
    CHECK(backwards.load() == 0);
  }

  return testing::report("stepClockTests");
}
