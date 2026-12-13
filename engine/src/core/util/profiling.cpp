#include "engine/core/util/profiling.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/typeKey.h"

#ifdef TRACY_ENABLE
  #include <tracy/TracyC.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs::profiling
{

// A periodic log line's span when the settings count none in frames.
constexpr double LOG_EVERY_SECONDS = 5.0;
// A slow frame's line lists its scopes that took at least this long.
constexpr double SLOW_SCOPE_LEAST_MS = 0.25;
// And at most this many of them.
constexpr std::size_t SLOW_SCOPES_LISTED = 16;
// The run's end logs this many of the report's rows.
constexpr std::size_t REPORT_ROWS_LOGGED = 20;

/**
 * One name's times and counts. The frame's are added to from any thread; the
 * period's and the run's are the game thread's, taken from the frame's as it
 * ends (endFrame()).
 */
class Marker
{
public:
  /** Counted this frame. */
  mutable std::atomic<uint64_t> frameAmount{0};
  /** Scopes ended this frame. */
  mutable std::atomic<uint64_t> frameCalls{0};
  /** Nanoseconds timed this frame. */
  mutable std::atomic<int64_t> frameNanos{0};
  /** Where it was first used (for Tracy), kept with it. */
  std::string file;
  /** The function it was first used in (for Tracy), kept with it. */
  std::string function;
  /** The last frame's nanoseconds, for a slow frame's line. */
  int64_t lastFrameNanos = 0;
#ifdef TRACY_ENABLE
  /** Its Tracy source location, pointing into its own strings. */
  ___tracy_source_location_data location{};
#endif
  /** The most counted in one frame. */
  uint64_t maxFrameAmount = 0;
  /** The most nanoseconds in one frame. */
  int64_t maxFrameNanos = 0;
  /** Its name. */
  std::string name;
  /** Counted since the last periodic line. */
  uint64_t periodAmount = 0;
  /** Scopes since the last periodic line. */
  uint64_t periodCalls = 0;
  /** Nanoseconds since the last periodic line. */
  int64_t periodNanos = 0;
  /** Counted in the run. */
  uint64_t runAmount = 0;
  /** Scopes in the run. */
  uint64_t runCalls = 0;
  /** Nanoseconds in the run. */
  int64_t runNanos = 0;
  /**
   * The text pointer it was first found by: a site whose name is the same
   * pointer needs no compare.
   */
  const char* seenAs = nullptr;
};

namespace
{

// The profiler's state, made at first use and never destroyed: scopes may
// run on threads that outlive main.
struct State
{
  // Labels by their text.
  std::unordered_map<std::string_view, const char*> labelByText;
  // The labels' text, kept until the program ends.
  std::deque<std::string> labels;
  // Markers by their name.
  std::unordered_map<std::string_view, Marker*> markerByName;
  // Markers by prefix and type: the prefix, a newline and the type's
  // mangled name.
  std::unordered_map<std::string, Marker*> markerByType;
  // Every marker, in the order first made.
  std::deque<Marker> markers;
  // Guards the markers, labels and their lookups.
  std::shared_mutex mutex;

  // The game thread's, from here on.
  int64_t frameEnded = 0;
  uint64_t frames = 0;
  int64_t maxFrameNanos = 0;
  bool periodic = false;
  uint64_t periodFrames = 0;
  int64_t periodStarted = 0;
  Settings settings;
  double slowFrameMs = 0.0;
  int64_t started = 0;
  int64_t totalFrameNanos = 0;
};

// Whether scopes time: something asked for times (configure()).
std::atomic<bool> s_timing{false};

State& state()
{
  static State* s = new State();
  return *s;
}

int64_t nowNanos()
{
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

double toMs(int64_t nanos) { return static_cast<double>(nanos) / 1.0e6; }

bool tracyConnected()
{
#ifdef TRACY_ENABLE
  return ___tracy_connected() != 0;
#else
  return false;
#endif
}

std::string readable(const std::type_info& type)
{
  std::string name = detail::readableTypeName(type);

  if (name.rfind("sfs::", 0) == 0)
    name.erase(0, 5);

  return name;
}

// A function's class and name from its signature: "void sfs::Foo<int>::
// update(double) const" gives "Foo::update". The name ends where its
// parameters start, at the first '(' outside template arguments.
std::string functionName(std::string_view signature)
{
  int depth = 0;
  std::size_t end = signature.size();

  for (std::size_t i = 0; i < signature.size(); ++i)
  {
    const char c = signature[i];

    if (c == '<')
      depth += 1;

    if (c == '>')
      depth -= 1;

    if (c == '(' && depth == 0)
    {
      end = i;
      break;
    }
  }

  std::string parts[2];
  std::string part;
  depth = 0;

  for (std::size_t i = 0; i < end; ++i)
  {
    const char c = signature[i];

    if (c == '<' || c == '>')
    {
      depth += c == '<' ? 1 : -1;
      continue;
    }

    if (depth > 0)
      continue;

    if (c == ' ')
    {
      part.clear();
      parts[0].clear();
      parts[1].clear();
      continue;
    }

    if (c == ':')
    {
      if (!part.empty())
      {
        parts[0] = std::move(parts[1]);
        parts[1] = std::move(part);
        part.clear();
      }

      continue;
    }

    part += c;
  }

  return parts[1].empty() ? part : parts[1] + "::" + part;
}

// A marker made under the unique lock, its strings and Tracy location set.
Marker& make(State& s, std::string name, const Site* site, const char* seenAs)
{
  Marker& marker = s.markers.emplace_back();
  marker.name = std::move(name);
  marker.seenAs = seenAs;

  if (site)
  {
    marker.file = site->file ? site->file : "";
    marker.function = site->function ? functionName(site->function) : "";
  }

#ifdef TRACY_ENABLE
  marker.location = {.name = marker.name.c_str(),
                     .function = marker.function.c_str(),
                     .file = marker.file.c_str(),
                     .line = site ? site->line : 0,
                     .color = 0};
#endif

  s.markerByName.emplace(marker.name, &marker);
  return marker;
}

// The marker of a name, made if it's new: first used at a site (or none), by
// a text pointer (or none).
Marker*
find(std::string_view name, const Site* site, const char* seenAs = nullptr)
{
  State& s = state();
  {
    const std::shared_lock lock(s.mutex);
    const auto found = s.markerByName.find(name);

    if (found != s.markerByName.end())
      return found->second;
  }

  const std::unique_lock lock(s.mutex);
  const auto found = s.markerByName.find(name);

  if (found != s.markerByName.end())
    return found->second;

  return &make(s, std::string(name), site, seenAs);
}

// The marker a site's name is, from the site's last if it's the same.
const Marker* atSite(Site& site, const char* name)
{
  const Marker* cached = site.marker.load(std::memory_order_acquire);

  if (cached && (cached->seenAs == name || cached->name == name))
    return cached;

  Marker* found = find(name, &site, name);
  site.marker.store(found, std::memory_order_release);
  return found;
}

// JSON text with its quotes and backslashes escaped.
std::string jsonString(std::string_view text)
{
  std::string out = "\"";

  for (const char c : text)
  {
    if (c == '"' || c == '\\')
      out += '\\';

    if (static_cast<unsigned char>(c) < 0x20)
    {
      char escaped[8];
      std::snprintf(escaped,
                    sizeof(escaped),
                    "\\u%04x",
                    static_cast<unsigned>(static_cast<unsigned char>(c)));
      out += escaped;
      continue;
    }

    out += c;
  }

  return out + "\"";
}

// The frame's times into the period's and the run's, each marker's frame
// totals taken.
void takeFrame(State& s, int64_t frameNanos)
{
  const std::shared_lock lock(s.mutex);

  for (Marker& marker : s.markers)
  {
    const int64_t nanos = marker.frameNanos.exchange(0);
    const uint64_t calls = marker.frameCalls.exchange(0);
    const uint64_t amount = marker.frameAmount.exchange(0);
    marker.lastFrameNanos = nanos;
    marker.periodNanos += nanos;
    marker.periodCalls += calls;
    marker.periodAmount += amount;
    marker.runNanos += nanos;
    marker.runCalls += calls;
    marker.runAmount += amount;
    marker.maxFrameNanos = std::max(marker.maxFrameNanos, nanos);
    marker.maxFrameAmount = std::max(marker.maxFrameAmount, amount);

#ifdef TRACY_ENABLE
    if (marker.runAmount > 0)
      ___tracy_emit_plot(marker.name.c_str(), static_cast<double>(amount));
#endif
  }

  s.frames += 1;
  s.periodFrames += 1;
  s.totalFrameNanos += frameNanos;
  s.maxFrameNanos = std::max(s.maxFrameNanos, frameNanos);
}

// Without times asked for, Tracy's counters still plot each frame.
void plotCounters(State& s)
{
#ifdef TRACY_ENABLE
  const std::shared_lock lock(s.mutex);

  for (Marker& marker : s.markers)
  {
    const uint64_t amount = marker.frameAmount.exchange(0);
    marker.frameNanos.store(0);
    marker.frameCalls.store(0);

    if (amount > 0)
      ___tracy_emit_plot(marker.name.c_str(), static_cast<double>(amount));
  }
#else
  static_cast<void>(s);
#endif
}

// A frame longer than SFS_SLOW_FRAME_MS: its biggest scopes, on one line.
void logSlowFrame(State& s, double frameMs, int64_t now)
{
  std::vector<const Marker*> biggest;
  {
    const std::shared_lock lock(s.mutex);

    for (const Marker& marker : s.markers)
      if (toMs(marker.lastFrameNanos) >= SLOW_SCOPE_LEAST_MS)
        biggest.push_back(&marker);
  }

  std::sort(biggest.begin(),
            biggest.end(),
            [](const Marker* a, const Marker* b)
            { return a->lastFrameNanos > b->lastFrameNanos; });
  char part[192];
  std::snprintf(part,
                sizeof(part),
                "Slow frame %llu at %.2f s: %.1f ms:",
                static_cast<unsigned long long>(s.frames),
                toMs(now - s.started) / 1000.0,
                frameMs);
  std::string line = part;

  for (std::size_t i = 0; i < biggest.size() && i < SLOW_SCOPES_LISTED; ++i)
  {
    std::snprintf(part,
                  sizeof(part),
                  " %s %.2f;",
                  biggest[i]->name.c_str(),
                  toMs(biggest[i]->lastFrameNanos));
    line += part;
  }

  LOG_INFO(line);
}

// The periodic lines: each scope's milliseconds a frame (and calls a frame,
// where not once) since the last, then each counter's amount a frame.
void logPeriod(State& s, int64_t now)
{
  const double frames = static_cast<double>(s.periodFrames);
  const double seconds = toMs(now - s.periodStarted) / 1000.0;
  char part[192];
  std::snprintf(part,
                sizeof(part),
                "CPU ms/frame over %llu frames (%.1f fps, %.3f ms):",
                static_cast<unsigned long long>(s.periodFrames),
                frames / seconds,
                seconds * 1000.0 / frames);
  std::string times = part;
  std::snprintf(part,
                sizeof(part),
                "CPU counts/frame over %llu frames:",
                static_cast<unsigned long long>(s.periodFrames));
  std::string counts = part;
  bool counted = false;
  {
    const std::shared_lock lock(s.mutex);

    for (Marker& marker : s.markers)
    {
      const double calls = static_cast<double>(marker.periodCalls) / frames;
      const double ms = toMs(marker.periodNanos) / frames;

      if (marker.periodCalls > 0 && calls > 0.99 && calls < 1.01)
        std::snprintf(part, sizeof(part), " %s %.3f;", marker.name.c_str(), ms);
      else if (marker.periodCalls > 0)
        std::snprintf(part,
                      sizeof(part),
                      " %s %.3f (x%.2f);",
                      marker.name.c_str(),
                      ms,
                      calls);

      if (marker.periodCalls > 0)
        times += part;

      if (marker.periodAmount > 0)
      {
        std::snprintf(part,
                      sizeof(part),
                      " %s %.1f;",
                      marker.name.c_str(),
                      static_cast<double>(marker.periodAmount) / frames);
        counts += part;
        counted = true;
      }

      marker.periodNanos = 0;
      marker.periodCalls = 0;
      marker.periodAmount = 0;
    }
  }

  LOG_INFO(times);

  if (counted)
    LOG_INFO(counts);

  s.periodFrames = 0;
  s.periodStarted = now;
}

// Whether the periodic lines are due: after the settings' frames, or after
// LOG_EVERY_SECONDS of wall time.
bool periodDue(const State& s, int64_t now)
{
  if (s.settings.framesPerLog > 0)
    return s.periodFrames >= s.settings.framesPerLog;

  return toMs(now - s.periodStarted) >= LOG_EVERY_SECONDS * 1000.0;
}

// The report's rows: the markers timed or counted in the run, by time.
std::vector<const Marker*> reportRows(State& s)
{
  std::vector<const Marker*> rows;
  const std::shared_lock lock(s.mutex);

  for (const Marker& marker : s.markers)
    if (marker.runCalls > 0 || marker.runAmount > 0)
      rows.push_back(&marker);

  std::stable_sort(rows.begin(),
                   rows.end(),
                   [](const Marker* a, const Marker* b)
                   { return a->runNanos > b->runNanos; });
  return rows;
}

// The report as JSON: the frames, then each scope and each counter.
void writeReport(const State& s, const std::vector<const Marker*>& rows)
{
  std::ofstream out(s.settings.report);

  if (!out)
  {
    LOG_ERROR("The profile report can't be written to " +
              s.settings.report.string());
    return;
  }

  const double frames = static_cast<double>(std::max<uint64_t>(s.frames, 1));
  const double totalMs = toMs(s.totalFrameNanos);
  char number[256];
  std::snprintf(number,
                sizeof(number),
                "{\n  \"frames\": %llu,\n  \"frameMs\": {\"total\": %.3f, "
                "\"mean\": %.4f, \"max\": %.3f},\n  \"scopes\": [",
                static_cast<unsigned long long>(s.frames),
                totalMs,
                totalMs / frames,
                toMs(s.maxFrameNanos));
  out << number;
  const char* separator = "\n";

  for (const Marker* row : rows)
  {
    if (row->runCalls == 0)
      continue;

    std::snprintf(number,
                  sizeof(number),
                  ", \"totalMs\": %.3f, \"calls\": %llu, \"meanMsPerFrame\": "
                  "%.4f, \"maxMsPerFrame\": %.3f, \"share\": %.4f}",
                  toMs(row->runNanos),
                  static_cast<unsigned long long>(row->runCalls),
                  toMs(row->runNanos) / frames,
                  toMs(row->maxFrameNanos),
                  totalMs > 0.0 ? toMs(row->runNanos) / totalMs : 0.0);
    out << separator << "    {\"name\": " << jsonString(row->name) << number;
    separator = ",\n";
  }

  out << "\n  ],\n  \"counters\": [";
  separator = "\n";

  for (const Marker* row : rows)
  {
    if (row->runAmount == 0)
      continue;

    std::snprintf(number,
                  sizeof(number),
                  ", \"total\": %llu, \"meanPerFrame\": %.2f, "
                  "\"maxPerFrame\": %llu}",
                  static_cast<unsigned long long>(row->runAmount),
                  static_cast<double>(row->runAmount) / frames,
                  static_cast<unsigned long long>(row->maxFrameAmount));
    out << separator << "    {\"name\": " << jsonString(row->name) << number;
    separator = ",\n";
  }

  out << "\n  ]\n}\n";
}

// The report's first rows, as a table in the log.
void logReport(const State& s, const std::vector<const Marker*>& rows)
{
  const double frames = static_cast<double>(std::max<uint64_t>(s.frames, 1));
  const double totalMs = toMs(s.totalFrameNanos);
  char line[256];
  std::snprintf(line,
                sizeof(line),
                "Profile over %llu frames, %.3f ms a frame (most %.3f): "
                "total ms, calls, ms/frame mean and most, share",
                static_cast<unsigned long long>(s.frames),
                totalMs / frames,
                toMs(s.maxFrameNanos));
  LOG_INFO(line);
  std::size_t logged = 0;

  for (const Marker* row : rows)
  {
    if (row->runCalls == 0 || logged == REPORT_ROWS_LOGGED)
      continue;

    std::snprintf(line,
                  sizeof(line),
                  "  %-40s %10.1f %9llu %8.4f %8.3f %5.1f%%",
                  row->name.c_str(),
                  toMs(row->runNanos),
                  static_cast<unsigned long long>(row->runCalls),
                  toMs(row->runNanos) / frames,
                  toMs(row->maxFrameNanos),
                  totalMs > 0.0 ? 100.0 * toMs(row->runNanos) / totalMs : 0.0);
    LOG_INFO(line);
    logged += 1;
  }
}

} // namespace

Scope::Scope(const Marker* marker)
{
  if (marker && active())
    begin(marker);
}

Scope::Scope(const char* prefix, const std::type_info& type)
{
  if (active())
    begin(profiling::marker(prefix, type));
}

Scope::Scope(Site& site)
{
  if (!active())
    return;

  const Marker* cached = site.marker.load(std::memory_order_acquire);

  if (!cached)
  {
    cached = find(functionName(site.function ? site.function : ""), &site);
    site.marker.store(cached, std::memory_order_release);
  }

  begin(cached);
}

Scope::Scope(Site& site, const char* name)
{
  if (name && active())
    begin(atSite(site, name));
}

void Scope::begin(const Marker* marker)
{
  m_marker = marker;

  if (s_timing.load(std::memory_order_relaxed))
    m_start = nowNanos();

#ifdef TRACY_ENABLE
  if (tracyConnected())
  {
    const TracyCZoneCtx zone = ___tracy_emit_zone_begin(&marker->location, 1);
    m_zoneId = zone.id;
    m_zoneActive = zone.active;
  }
#endif
}

void Scope::end()
{
  if (m_start != 0)
  {
    const int64_t nanos = nowNanos() - m_start;
    m_marker->frameNanos.fetch_add(nanos, std::memory_order_relaxed);
    m_marker->frameCalls.fetch_add(1, std::memory_order_relaxed);
  }

#ifdef TRACY_ENABLE
  if (m_zoneActive)
    ___tracy_emit_zone_end(
        TracyCZoneCtx{.id = m_zoneId, .active = m_zoneActive});
#endif
}

bool active()
{
  return s_timing.load(std::memory_order_relaxed) || tracyConnected();
}

void addTime(const Marker* marker, int64_t nanos)
{
  if (!marker || nanos < 0 || !active())
    return;

  marker->frameNanos.fetch_add(nanos, std::memory_order_relaxed);
  marker->frameCalls.fetch_add(1, std::memory_order_relaxed);
#ifdef TRACY_ENABLE
  if (tracyConnected())
    ___tracy_emit_plot(marker->name.c_str(), static_cast<double>(nanos) * 1e-6);
#endif
}

void allocated(const void* memory, std::size_t size)
{
#ifdef TRACY_ENABLE
  ___tracy_emit_memory_alloc(memory, size, 0);
#else
  static_cast<void>(memory);
  static_cast<void>(size);
#endif
}

void configure(const Settings& settings)
{
  State& s = state();
  s.settings = settings;
  s.periodic = debugFeatures::flag("SFS_PROFILE");
  const char* slow = debugFeatures::environment("SFS_SLOW_FRAME_MS");
  s.slowFrameMs = slow ? std::max(0.0, std::atof(slow)) : 0.0;
  const bool timing =
      s.periodic || s.slowFrameMs > 0.0 || !settings.report.empty();
  const int64_t now = nowNanos();
  s.started = now;
  s.periodStarted = now;
  s.frameEnded = now;
  s_timing.store(timing, std::memory_order_relaxed);

  if (s.periodic && settings.framesPerLog > 0)
    LOG_INFO("Profiling: times logged every " +
             std::to_string(settings.framesPerLog) + " frames");

  if (!settings.report.empty())
    LOG_INFO("Profiling: the report goes to " + settings.report.string() +
             " as the run ends");
}

void count(Site& site, const char* name, uint64_t amount)
{
  if (!name || !active())
    return;

  atSite(site, name)->frameAmount.fetch_add(amount, std::memory_order_relaxed);
}

void endFrame()
{
#ifdef TRACY_ENABLE
  ___tracy_emit_frame_mark(nullptr);
#endif

  State& s = state();

  if (!s_timing.load(std::memory_order_relaxed))
  {
    if (tracyConnected())
      plotCounters(s);

    return;
  }

  const int64_t now = nowNanos();
  const int64_t frameNanos = now - s.frameEnded;
  s.frameEnded = now;
  takeFrame(s, frameNanos);

  if (s.slowFrameMs > 0.0 && toMs(frameNanos) > s.slowFrameMs)
    logSlowFrame(s, toMs(frameNanos), now);

  if (s.periodic && periodDue(s, now))
    logPeriod(s, now);
}

void finish()
{
  State& s = state();

  if (s.settings.report.empty() || !s_timing.load(std::memory_order_relaxed))
    return;

  const std::vector<const Marker*> rows = reportRows(s);
  writeReport(s, rows);
  logReport(s, rows);
}

void freed(const void* memory)
{
#ifdef TRACY_ENABLE
  ___tracy_emit_memory_free(memory, 0);
#else
  static_cast<void>(memory);
#endif
}

const char* label(const char* prefix, const std::string& name)
{
  State& s = state();
  const std::string full = std::string(prefix) + name;
  {
    const std::shared_lock lock(s.mutex);
    const auto found = s.labelByText.find(full);

    if (found != s.labelByText.end())
      return found->second;
  }

  const std::unique_lock lock(s.mutex);
  const auto found = s.labelByText.find(full);

  if (found != s.labelByText.end())
    return found->second;

  const std::string& kept = s.labels.emplace_back(full);
  s.labelByText.emplace(kept, kept.c_str());
  return kept.c_str();
}

const Marker* marker(const char* name) { return find(name, nullptr); }

const Marker* marker(const char* prefix, const std::type_info& type)
{
  State& s = state();
  thread_local std::string key;
  key.assign(prefix);
  key += '\n';
  key += type.name();
  {
    const std::shared_lock lock(s.mutex);
    const auto found = s.markerByType.find(key);

    if (found != s.markerByType.end())
      return found->second;
  }

  Marker* made = find(std::string(prefix) + readable(type), nullptr);
  const std::unique_lock lock(s.mutex);
  s.markerByType.emplace(key, made);
  return made;
}

} // namespace sfs::profiling
