#include "engine/core/logger/logger.h"

#include "engine/core/jobs/jobCapture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <ctime>
#include <iomanip>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace sfs
{

#ifdef NDEBUG
std::atomic<Logger::Level> Logger::s_level{Logger::Level::Info};
#else
std::atomic<Logger::Level> Logger::s_level{Logger::Level::Debug};
#endif

namespace
{
// The console's colours: errors red, warnings yellow, debug lines blue.
constexpr const char* BLUE = "\033[94m";
constexpr const char* RED = "\033[31m";
constexpr const char* RESET = "\033[0m";
constexpr const char* YELLOW = "\033[33m";

// A message logged again within this many seconds of the log's clock of
// being written is counted, not written: one logged every frame shows once a
// second (with the count of the ones in between), and the same message a
// while later shows as usual. update() flushes output as often.
constexpr double REPEAT_WINDOW = 1.0;

// Sinks are called outside the lock, from a copy of the list: a sink may
// log, or add and remove sinks, without deadlocking. Each counts the calls
// under way, so removing one waits for them (what it writes to may go next).
struct SinkEntry
{
  explicit SinkEntry(Logger::Sink sink) : sink(std::move(sink)) {}
  Logger::Sink sink;
  std::atomic<int> calls{0};
};

struct SinkRegistry
{
  std::mutex mutex;
  std::vector<std::pair<Logger::SinkId, std::shared_ptr<SinkEntry>>> sinks;
  Logger::SinkId nextId = 1;
};

// Set on a thread while it's in a sink: what that sink logs goes to the
// console only, not back into the sinks (which could go on forever).
thread_local bool t_inSink = false;

// Function-local so it exists before any static-initialisation-time log.
SinkRegistry& sinkRegistry()
{
  static SinkRegistry registry;
  return registry;
}

// The log's clock, the last message logged (to count repeats of it rather
// than write them), and when output was last flushed, under one lock.
struct LogState
{
  std::mutex mutex;
  Logger::Clock clock;
  Logger::Level level = Logger::Level::Disabled;
  std::string message;
  const char* file = "";
  int line = 0;
  const char* function = "";
  std::size_t repeats = 0; // not yet written
  double writtenAt = 0.0;  // on the clock
  double flushedAt = 0.0;  // on the clock
};

LogState& logState()
{
  static LogState state;
  return state;
}

// The wall clock's seconds, when no clock is set.
double wallSeconds()
{
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// The wall clock's local date and time, when no clock is set.
std::string wallStamp()
{
  const std::time_t now =
      std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm local{};
  // localtime_r is POSIX; MSVC provides localtime_s with the arguments swapped.
#if defined(_WIN32)
  localtime_s(&local, &now);
#else
  localtime_r(&now, &local);
#endif
  std::ostringstream stream;
  stream << std::put_time(&local, "%Y-%m-%d %H:%M:%S");
  return stream.str();
}

double secondsOf(const Logger::Clock& clock)
{
  return clock.seconds ? clock.seconds() : wallSeconds();
}

std::string stampOf(const Logger::Clock& clock)
{
  return clock.stamp ? clock.stamp() : wallStamp();
}

std::string repeatNote(std::size_t repeats)
{
  return " (repeated " + std::to_string(repeats) + " more time" +
         (repeats == 1 ? ")" : "s)");
}
} // namespace

Logger::SinkId Logger::addSink(Sink sink)
{
  SinkRegistry& registry = sinkRegistry();
  const std::lock_guard lock(registry.mutex);
  const SinkId id = registry.nextId++;
  registry.sinks.emplace_back(id, std::make_shared<SinkEntry>(std::move(sink)));
  return id;
}

void Logger::flush()
{
  std::string pending;
  Level level = Level::Info;
  {
    LogState& state = logState();
    const std::lock_guard lock(state.mutex);

    level = state.level;
    pending = takeRepeats(stampOf(state.clock));

    // Whatever comes next is new, even if it's the same message again.
    state.level = Level::Disabled;
    state.message.clear();
  }

  if (!pending.empty())
    write(level, pending);

  std::cout.flush();
  std::cerr.flush();
}

void Logger::log(Level level,
                 const std::string& message,
                 const char* file,
                 int line,
                 const char* function)
{
  if (!enabled(level))
    return;

  // A lockstep job's lines are written as it's delivered, in its order.
  if (detail::JobCapture* capture = detail::JobCapture::current())
  {
    capture->hold([level, message, file, line, function]
                  { log(level, message, file, line, function); });
    return;
  }

  // What to write is worked out under the lock, and written after it (a sink
  // may log in turn).
  std::string repeats; // a repeat count to write first, if any
  std::string formatted;
  Level repeatsLevel = level;
  {
    LogState& state = logState();
    const std::lock_guard lock(state.mutex);
    const double now = secondsOf(state.clock);

    if (level == state.level && message == state.message &&
        now - state.writtenAt < REPEAT_WINDOW)
    {
      ++state.repeats;
      return;
    }

    const std::string stamp = stampOf(state.clock);
    repeatsLevel = state.level;
    repeats = takeRepeats(stamp);
    state.level = level;
    state.message = message;
    state.file = file;
    state.line = line;
    state.function = function;
    state.writtenAt = now;
    formatted = format(level, message, file, line, function, stamp);
  }

  if (!repeats.empty())
    write(repeatsLevel, repeats);

  write(level, formatted);
}

void Logger::removeSink(SinkId id)
{
  SinkRegistry& registry = sinkRegistry();
  std::shared_ptr<SinkEntry> removed;
  {
    const std::lock_guard lock(registry.mutex);
    const auto it =
        std::find_if(registry.sinks.begin(),
                     registry.sinks.end(),
                     [id](const auto& entry) { return entry.first == id; });

    if (it == registry.sinks.end())
      return;

    removed = std::move(it->second);
    registry.sinks.erase(it);
  }

  // Calls under way on other threads finish first. From inside a sink, this
  // thread's own call would never finish: then it doesn't wait.
  if (t_inSink)
    return;

  while (removed->calls.load() > 0)
    std::this_thread::yield();
}

void Logger::setClock(Clock clock)
{
  LogState& state = logState();
  const std::lock_guard lock(state.mutex);
  state.clock = std::move(clock);
  // Times on the old clock mean nothing on the new one.
  state.writtenAt = secondsOf(state.clock);
  state.flushedAt = state.writtenAt;
}

void Logger::setLogLevel(Level level)
{
  s_level.store(level, std::memory_order_relaxed);
}

void Logger::update()
{
  std::string pending;
  Level level = Level::Info;
  bool flushOutput = false;
  {
    LogState& state = logState();
    const std::lock_guard lock(state.mutex);
    const double now = secondsOf(state.clock);

    if (state.repeats > 0 && now - state.writtenAt >= REPEAT_WINDOW)
    {
      level = state.level;
      pending = takeRepeats(stampOf(state.clock));
      state.level = Level::Disabled;
      state.message.clear();
    }

    if (now - state.flushedAt >= REPEAT_WINDOW)
    {
      state.flushedAt = now;
      flushOutput = true;
    }
  }

  if (!pending.empty())
    write(level, pending);

  if (!flushOutput)
    return;

  std::cout.flush();
  std::cerr.flush();
}

std::string Logger::format(Level level,
                           const std::string& message,
                           const char* file,
                           int line,
                           const char* function,
                           const std::string& stamp)
{
  // Warnings and errors say what they are and where they come from.
  if (level < Level::Warn)
    return stamp + " | " + message;

  return stamp + " | [" + toString(level) + "] | " + file + " | " + function +
         " | " + std::to_string(line) + ": " + message;
}

void Logger::notifySinks(Level level, const std::string& message)
{
  if (t_inSink)
    return;

  SinkRegistry& registry = sinkRegistry();
  std::vector<std::shared_ptr<SinkEntry>> sinks;
  {
    const std::lock_guard lock(registry.mutex);

    if (registry.sinks.empty())
      return;

    sinks.reserve(registry.sinks.size());

    for (const auto& [id, entry] : registry.sinks)
    {
      ++entry->calls;
      sinks.push_back(entry);
    }
  }
  t_inSink = true;

  for (const std::shared_ptr<SinkEntry>& entry : sinks)
  {
    // A sink that fails mustn't take the program (or the others) down.
    try
    {
      entry->sink(level, message);
    }
    catch (...)
    {
    }

    --entry->calls;
  }

  t_inSink = false;
}

std::string Logger::takeRepeats(const std::string& stamp)
{
  LogState& state = logState();

  if (state.repeats == 0)
    return {};

  std::string line = format(state.level,
                            state.message + repeatNote(state.repeats),
                            state.file,
                            state.line,
                            state.function,
                            stamp);
  state.repeats = 0;
  return line;
}

const char* Logger::toString(Level level)
{
  switch (level)
  {
  case Level::Debug:
    return "DEBUG";
  case Level::Info:
    return "INFO";
  case Level::Warn:
    return "WARN";
  case Level::Error:
    return "ERROR";
  case Level::Disabled:
    return "DISABLED";
  }

  return "UNKNOWN";
}

void Logger::write(Level level, const std::string& formatted)
{
  switch (level)
  {
  case Level::Error:
    std::cerr << RED << formatted << RESET << std::endl; // flushed
    break;
  case Level::Warn:
    std::cerr << YELLOW << formatted << RESET << std::endl;
    break;
  case Level::Debug:
    std::cout << BLUE << formatted << RESET << '\n';
    break;
  default:
    std::cout << formatted << '\n';
    break;
  }

  // Warnings and errors may come just before a crash: whatever led up to
  // them is written out too.
  if (level >= Level::Warn)
    std::cout.flush();

  notifySinks(level, formatted);
}

} // namespace sfs
