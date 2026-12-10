#pragma once

#include <chrono>
#include <cstdint>
#include <ratio>

namespace sfs
{

/**
 * Wall-clock time since it was started, for diagnostics only: how long a
 * search or a load took, in a log line or a profile. Never for a decision a
 * game makes (a cadence, a deadline, a budget): those read the `time()`
 * facility, whose clocks a fixed-frame run makes exact.
 *
 *   const sfs::Stopwatch watch;
 *   buildIndex();
 *   LOG_INFO("Index built in " + std::to_string(watch.milliseconds()) + " ms");
 */
class Stopwatch
{
public:
  /** Starts it now. */
  inline Stopwatch() : m_start(std::chrono::steady_clock::now()) {}

  /** @return the wall milliseconds since it was started (or restarted) */
  inline double milliseconds() const { return seconds() * 1000.0; }

  /** @return the wall milliseconds so far; it starts again from now */
  inline double restart()
  {
    const auto now = std::chrono::steady_clock::now();
    const double elapsed =
        std::chrono::duration<double, std::milli>(now - m_start).count();
    m_start = now;
    return elapsed;
  }

  /** @return the wall seconds since it was started (or restarted) */
  inline double seconds() const
  {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                         m_start)
        .count();
  }

private:
  std::chrono::steady_clock::time_point m_start;
};

/**
 * Adds the wall milliseconds of the block it's made in to a total, for a
 * diagnostic's stats (how long a search spent in a step), never for a
 * decision. With `Every` above 1 only every Every-th call is timed, and
 * counted for Every: for a call so cheap that reading the clock twice costs
 * as much as it.
 *
 *   const sfs::StopwatchScope timed(stats.searchMs);
 *   const sfs::StopwatchScope<8> sampled(stats.lookupMs, stats.lookups++);
 *
 * @tparam Every how many calls one timed call stands for: a power of two
 */
template <uint32_t Every = 1>
class StopwatchScope
{
public:
  /**
   * Starts timing, if this call is one that's timed.
   * @param totalMs the total the time is added to
   * @param call the call's number, counted by the caller (any, when Every is
   *        1): calls whose number is a multiple of Every are timed
   */
  inline explicit StopwatchScope(double& totalMs, uint64_t call = 0)
      : m_timed((call & (Every - 1)) == 0), m_totalMs(totalMs)
  {
    if (m_timed)
      m_start = std::chrono::steady_clock::now();
  }

  StopwatchScope(const StopwatchScope&) = delete;

  /** Adds the time since it was made, times Every, to the total. */
  inline ~StopwatchScope()
  {
    if (!m_timed)
      return;

    m_totalMs += static_cast<double>(Every) *
                 std::chrono::duration<double, std::milli>(
                     std::chrono::steady_clock::now() - m_start)
                     .count();
  }

  StopwatchScope& operator=(const StopwatchScope&) = delete;

private:
  static_assert(Every > 0 && (Every & (Every - 1)) == 0,
                "Every is a power of two");

  std::chrono::steady_clock::time_point m_start;
  bool m_timed;
  double& m_totalMs;
};

} // namespace sfs
