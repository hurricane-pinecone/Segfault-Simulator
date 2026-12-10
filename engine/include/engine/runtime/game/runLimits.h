#pragma once

#include "engine/core/logger/logger.h"

#include <atomic>
#include <cstdint>
#include <optional>
#include <regex>
#include <string>

namespace sfs
{

struct RunOptions;

/**
 * When a run ends by itself (docs/runtime/headless): after so many game
 * seconds or frames (exitCodes::TIMED_OUT), or at a log line that passes it
 * (`--until`, exitCodes::PASSED) or fails it (`--fail-on`,
 * exitCodes::FAILED). A Game checks it after each frame. The log is watched
 * through a sink, on whatever thread logs; a line held by a lockstep job is
 * seen as the job is delivered, so a deterministic run ends on the same frame
 * every time.
 */
class RunLimits
{
public:
  RunLimits() = default;

  RunLimits(const RunLimits&) = delete;

  /** Stops watching the log (stop()). */
  ~RunLimits();

  RunLimits& operator=(const RunLimits&) = delete;

  /**
   * Whether the run has anything that ends it by itself: a time, a frame
   * count or a line to watch for.
   * @return whether it has
   */
  bool limited() const;

  /**
   * How the run ends now, if it does: a failing line first, then a passing
   * one, then a limit reached.
   * @param frame the frames run so far
   * @param gameTime the game seconds played so far
   * @return the exit code it ends with (see exitCodes); nothing while it
   *         goes on
   */
  std::optional<int> reached(uint64_t frame, double gameTime) const;

  /**
   * Starts watching: the run's limits and the lines that end it.
   * @param options the run's `seconds`, `frames`, `until` and `failOn`
   * @return false (logged) if a pattern isn't a regular expression
   */
  bool start(const RunOptions& options);

  /** Stops watching the log. */
  void stop();

private:
  // A line logged: does it end the run?
  void read(const std::string& line);

  std::atomic<bool> m_failed{false};
  std::optional<std::regex> m_failOn;
  uint64_t m_frames = 0;
  std::atomic<bool> m_passed{false};
  double m_seconds = 0.0;
  Logger::SinkId m_sink = -1;
  std::optional<std::regex> m_until;
};

} // namespace sfs
