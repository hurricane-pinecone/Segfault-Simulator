#pragma once

#include <atomic>
#include <cstring>
#include <functional>
#include <string>

namespace sfs
{

/**
 * The engine's log: messages go to stdout/stderr and to any sinks (an editor's
 * console, a game's log file).
 *
 * Debug builds log everything from Debug up; release builds (NDEBUG) from Info
 * up. A message below the level is never built: the LOG_* macros check
 * enabled() first. Output is buffered, and flushed on a warning or an error
 * (and by flush() and update()), so a chatty game doesn't stall on its log. A
 * message repeated straight after itself within a second is counted rather
 * than written again: the count follows ("... (repeated 41 more times)") once
 * something else is logged, the second is up (update()), or on flush().
 *
 * Lines are stamped by the log's clock: the wall clock's date and time, or
 * whatever a host sets with setClock() (a fixed-frame game stamps its game
 * time and frame, so two runs' logs compare line by line).
 */
class Logger
{
public:
  /** How much a message matters; the log level lets those from it up through.
   */
  enum class Level
  {
    Debug,
    Info,
    Warn,
    Error,
    Disabled
  };

  /**
   * What times the log: what a line is stamped with, and the seconds the
   * repeat window and update()'s flushes are measured in.
   */
  struct Clock
  {
    /** Seconds on this clock (from any start). */
    std::function<double()> seconds;
    /** A line's stamp ("2026-01-31 12:00:00", "g 12.500 f 750"). */
    std::function<std::string()> stamp;
  };

  /** Receives every message that passes the log level, already formatted. */
  using Sink = std::function<void(Level level, const std::string& message)>;
  /** A sink's id, for removeSink(). */
  using SinkId = int;

  /**
   * Also send messages to `sink` (e.g. an editor's console panel), alongside
   * stdout/stderr. Thread-safe. A sink is called without any lock held, so it
   * may add or remove sinks; what it logs itself reaches only stdout/stderr.
   * removeSink() waits for the sink's calls on other threads to finish.
   * @param sink what to call with each message
   * @return an id for removeSink()
   */
  static SinkId addSink(Sink sink);

  /**
   * Whether a message of `level` would be logged: the LOG_* macros check it
   * before they build the message.
   * @param level the message's level
   * @return whether it passes the log level
   */
  inline static bool enabled(Level level)
  {
    return level >= s_level.load(std::memory_order_relaxed);
  }

  /**
   * The file name in a source path (`__FILE__`), for a message's origin.
   * @param path the path
   * @return what follows its last slash or backslash
   */
  inline static const char* fileName(const char* path)
  {
    const char* slash = std::strrchr(path, '/');
    const char* backslash = std::strrchr(path, '\\');
    const char* separator = slash > backslash ? slash : backslash;
    return separator ? separator + 1 : path;
  }

  /**
   * Write out anything held back: a pending repeat count, and buffered
   * stdout/stderr. Sinks are told of the repeat count like any message.
   */
  static void flush();

  /**
   * Logs a message, as the LOG_* macros do (they check enabled() first and
   * fill in where it comes from): counted if it repeats the last one within
   * the repeat window, else written (after the last one's repeat count, if
   * any). A message below the log level is dropped. One logged by a job in a
   * lockstep run (JobSystem) is held, and logged as the job is delivered.
   * @param level its level
   * @param message the message
   * @param file the source file it comes from (its name alone)
   * @param line the line in it
   * @param function the function it comes from
   */
  static void log(Level level,
                  const std::string& message,
                  const char* file,
                  int line,
                  const char* function);

  /** @return the lowest level logged */
  inline static Level logLevel()
  {
    return s_level.load(std::memory_order_relaxed);
  }

  /**
   * Stop sending messages to a sink; waits for its calls on other threads.
   * @param id what addSink() gave
   */
  static void removeSink(SinkId id);

  /**
   * Sets what times the log (see Clock); an empty clock, the default, is the
   * wall clock. Its functions are called from any thread that logs, under the
   * log's lock: they read only what any thread may read, and log nothing.
   * @param clock the clock
   */
  static void setClock(Clock clock);

  /** @param level the lowest level logged from now on */
  static void setLogLevel(Level level);

  /**
   * The log's own frame work, for the game loop to call once a frame: a repeat
   * count held back is written once its second on the log's clock is up, and
   * buffered output is flushed once a second of that clock.
   */
  static void update();

private:
  // A formatted line: the stamp, then for a warning or an error the level
  // and where it comes from, then the message.
  static std::string format(Level level,
                            const std::string& message,
                            const char* file,
                            int line,
                            const char* function,
                            const std::string& stamp);

  // Forward a formatted message to every registered sink.
  static void notifySinks(Level level, const std::string& message);

  // The held repeat count's line, under the log's lock (empty if none is
  // held), stamped with `stamp`; the count is then cleared.
  static std::string takeRepeats(const std::string& stamp);

  // The level's name, as a warning or an error shows it.
  static const char* toString(Level level);

  // Write a formatted message to stdout/stderr and the sinks.
  static void write(Level level, const std::string& formatted);

  static std::atomic<Level> s_level;
};

} // namespace sfs

// Compiler-decorated function name for log call sites. GCC/Clang spell it
// __PRETTY_FUNCTION__; MSVC spells it __FUNCSIG__.
#if defined(_MSC_VER)
  #define SFS_PRETTY_FUNCTION __FUNCSIG__
#else
  #define SFS_PRETTY_FUNCTION __PRETTY_FUNCTION__
#endif

// Logs `message` at `level` (a Logger::Level), building it only when the
// level is logged.
#define SFS_LOG(level, message)                                                \
  (sfs::Logger::enabled(level)                                                 \
       ? sfs::Logger::log(level,                                               \
                          message,                                             \
                          sfs::Logger::fileName(__FILE__),                     \
                          __LINE__,                                            \
                          SFS_PRETTY_FUNCTION)                                 \
       : void())

#define LOG_DEBUG(message) SFS_LOG(sfs::Logger::Level::Debug, message)
#define LOG_INFO(message) SFS_LOG(sfs::Logger::Level::Info, message)
#define LOG_WARN(message) SFS_LOG(sfs::Logger::Level::Warn, message)
#define LOG_ERROR(message) SFS_LOG(sfs::Logger::Level::Error, message)
