#include "engine/core/ecs/stepClock.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>

namespace sfs
{

// How long, in real seconds, a measured pace takes to settle: long enough to
// smooth one slow frame out, short enough to follow a change of time scale.
constexpr double PACE_EASING_SECONDS = 0.25;

StepClock::Steps StepClock::beginFrame(double realSeconds, bool fixed)
{
  m_fixed.store(fixed, std::memory_order_relaxed);
  m_frame.fetch_add(1, std::memory_order_relaxed);
  m_realTime.store(realTime() + realSeconds, std::memory_order_relaxed);

  Steps steps;
  steps.gameTime = realSeconds * m_timeScale;

  if (m_maxTimeStep > 0.0 && steps.gameTime > m_maxTimeStep)
  {
    steps.count =
        std::min(static_cast<int>(std::ceil(steps.gameTime / m_maxTimeStep)),
                 m_mostTimeSteps);
    steps.gameTime = std::min(steps.gameTime, m_maxTimeStep * steps.count);
  }

  steps.step = steps.gameTime / steps.count;

  if (realSeconds <= 0.0)
    return steps;

  const double pace = steps.gameTime / realSeconds;

  if (fixed || frame() == 1)
  {
    m_pace.store(pace, std::memory_order_relaxed);
    return steps;
  }

  const double ease = 1.0 - std::exp(-realSeconds / PACE_EASING_SECONDS);
  const double eased = this->pace();
  m_pace.store(eased + (pace - eased) * ease, std::memory_order_relaxed);
  return steps;
}

StepClock::Clock::time_point StepClock::realNow() const
{
  if (!m_fixed.load(std::memory_order_relaxed) && frame() > 0)
    return Clock::now();

  return m_started + std::chrono::duration_cast<Clock::duration>(
                         std::chrono::duration<double>(realTime()));
}

void StepClock::setMaxTimeStep(double seconds, int mostSteps)
{
  m_maxTimeStep = seconds > 0.0 ? seconds : 0.0;
  m_mostTimeSteps = mostSteps > 1 ? mostSteps : 1;
}

void StepClock::setTimeScale(double scale)
{
  m_timeScale = scale > 0.0 ? scale : 0.0;

  if (frame() == 0)
    m_pace.store(m_timeScale, std::memory_order_relaxed);
}

} // namespace sfs
