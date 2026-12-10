#include "engine/runtime/game/runLimits.h"

#include "engine/core/logger/logger.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/runOptions.h"

#include <cstdint>
#include <optional>
#include <regex>
#include <string>

namespace sfs
{

RunLimits::~RunLimits() { stop(); }

bool RunLimits::limited() const
{
  return m_frames > 0 || m_seconds > 0.0 || m_failOn || m_until;
}

std::optional<int> RunLimits::reached(uint64_t frame, double gameTime) const
{
  if (m_failed.load())
    return exitCodes::FAILED;

  if (m_passed.load())
    return exitCodes::PASSED;

  if ((m_frames > 0 && frame >= m_frames) ||
      (m_seconds > 0.0 && RunOptions::reached(gameTime, m_seconds)))
    return exitCodes::TIMED_OUT;

  return std::nullopt;
}

bool RunLimits::start(const RunOptions& options)
{
  stop();
  m_frames = options.frames;
  m_seconds = options.seconds;
  m_failed = false;
  m_passed = false;

  try
  {
    m_failOn.reset();
    m_until.reset();

    if (!options.failOn.empty())
      m_failOn.emplace(options.failOn);

    if (!options.until.empty())
      m_until.emplace(options.until);
  }
  catch (const std::regex_error& error)
  {
    LOG_ERROR(std::string("A run's --until or --fail-on isn't a regular "
                          "expression: ") +
              error.what());
    return false;
  }

  if (m_failOn || m_until)
    m_sink = Logger::addSink([this](Logger::Level, const std::string& line)
                             { read(line); });

  return true;
}

void RunLimits::stop()
{
  if (m_sink < 0)
    return;

  Logger::removeSink(m_sink);
  m_sink = -1;
}

void RunLimits::read(const std::string& line)
{
  if (m_failOn && std::regex_search(line, *m_failOn))
    m_failed = true;

  if (m_until && std::regex_search(line, *m_until))
    m_passed = true;
}

} // namespace sfs
