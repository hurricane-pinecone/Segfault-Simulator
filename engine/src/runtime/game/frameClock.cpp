#include "engine/runtime/game/frameClock.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace sfs
{

void FrameClock::restart() { m_frameStart = Clock::now(); }

void FrameClock::setFixedFrameTime(double seconds)
{
  m_fixedFrameTime = std::max(seconds, 0.0);
}

void FrameClock::setMaxFrameRate(double framesPerSecond)
{
  m_maxFrameRate = std::max(framesPerSecond, 0.0);
}

void FrameClock::setMaxFrameTime(double seconds)
{
  m_maxFrameTime = std::max(seconds, 0.0);
}

double FrameClock::tick()
{
  const Clock::time_point now = Clock::now();
  const double measured =
      std::chrono::duration<double>(now - m_frameStart).count();
  m_frameStart = now;

  double seconds = m_fixedFrameTime;

  if (seconds <= 0.0)
    seconds =
        m_maxFrameTime > 0.0 ? std::min(measured, m_maxFrameTime) : measured;

  m_realTime += seconds;
  return seconds;
}

void FrameClock::waitOutFrame() const
{
  if (m_maxFrameRate <= 0.0 || m_fixedFrameTime > 0.0)
    return;

  const Clock::time_point end =
      m_frameStart + std::chrono::duration_cast<Clock::duration>(
                         std::chrono::duration<double>(1.0 / m_maxFrameRate));
  const Clock::duration spin = std::chrono::milliseconds(1);

  while (end - Clock::now() > spin)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));

  while (Clock::now() < end)
    std::this_thread::yield();
}

} // namespace sfs
