#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <typeinfo>

/**
 * The engine's profiler: named scopes and counters, timed by the engine and,
 * in a build with Tracy compiled in (RelWithDebInfo), sent to the Tracy
 * profiler while it's connected (docs/runtime/profiling). A game marks what it
 * wants measured with the macros below and never includes Tracy itself; the
 * engine already times every system, service, game object, render module,
 * job and scene phase.
 *
 *   void EnemySystem::update(double deltaTime)
 *   {
 *     SFS_PROFILE_FUNCTION();
 *     {
 *       SFS_PROFILE_SCOPE("enemies/think");
 *       think();
 *     }
 *     SFS_PROFILE_COUNT("enemies/awake", awake.size());
 *   }
 *
 * Scopes nest, so a scope's time includes those inside it, and same-named
 * scopes add up. Off (no Tracy connected, nothing asking for times) a scope
 * costs a call and a branch; with SFS_DEBUG_FEATURES=0 the macros compile to
 * nothing.
 *
 * What asks for times: SFS_PROFILE=1 (the periodic "CPU ms/frame" log line),
 * SFS_SLOW_FRAME_MS=<ms> (a "Slow frame" line for each frame longer than
 * that) and the player's `--profile FILE` (a report at the run's end). The
 * environment settings are debug features (debugFeatures.h): a release export
 * ignores them.
 */
namespace sfs::profiling
{

/**
 * One name's times and counts, kept until the program ends. Made by
 * marker() or a macro's first run; its contents are the profiler's own.
 */
class Marker;

/** How the host wants the profiler run (configure()). */
struct Settings
{
  /**
   * Frames between the periodic log lines, so a deterministic run's lines
   * come at the same frames every run; 0: every 5 wall seconds.
   */
  uint32_t framesPerLog = 0;
  /**
   * Where the report goes at the run's end (finish()): JSON, each scope's
   * totals sorted by time; empty: no report.
   */
  std::filesystem::path report;
};

/**
 * Where a profiling macro stands: made once per use of a macro (a static in
 * the function), with the marker its name was found as, kept for its next
 * run. Made by the macros, not by hand.
 */
struct Site
{
  /** The source file. */
  const char* file = nullptr;
  /** The enclosing function's signature, as the compiler spells it. */
  const char* function = nullptr;
  /** The line in the file. */
  uint32_t line = 0;
  /** The marker last used here; null until it first runs while profiling. */
  std::atomic<const Marker*> marker{nullptr};
};

/**
 * Times the rest of the block it's made in under a name, and is a Tracy zone
 * while Tracy is connected. Made by SFS_PROFILE_SCOPE and
 * SFS_PROFILE_FUNCTION, or by the engine for a name it knows (a system's
 * type).
 */
class Scope
{
public:
  /**
   * Times under a marker.
   * @param marker the name's marker (marker()); null: nothing is timed
   */
  explicit Scope(const Marker* marker);

  /**
   * Times under a name made of a prefix and a type's readable name
   * ("update/" and a system's type: "update/EnemySystem").
   * @param prefix what the name starts with
   * @param type the type whose readable name follows it
   */
  Scope(const char* prefix, const std::type_info& type);

  /**
   * Times under the name of the function the site stands in
   * (SFS_PROFILE_FUNCTION): its class and its own name ("Spawner::spawn").
   * @param site the macro's site
   */
  explicit Scope(Site& site);

  /**
   * Times under a name (SFS_PROFILE_SCOPE).
   * @param site the macro's site
   * @param name a literal, or a lasting name label() made
   */
  Scope(Site& site, const char* name);

  Scope(const Scope&) = delete;

  /** Adds the time since it was made under its name, and ends its zone. */
  inline ~Scope()
  {
    if (m_marker)
      end();
  }

  Scope& operator=(const Scope&) = delete;

private:
  // Starts timing under a marker, if the profiler's on.
  void begin(const Marker* marker);
  // Adds the time and ends the zone.
  void end();

  const Marker* m_marker = nullptr;
  // When it started, in steady-clock nanoseconds; 0: not timed (only Tracy
  // listens).
  int64_t m_start = 0;
  // Its Tracy zone (TracyCZoneCtx's active flag and id).
  int32_t m_zoneActive = 0;
  uint32_t m_zoneId = 0;
};

/**
 * Whether scopes do anything now: times are asked for, or Tracy is connected.
 * @return whether the profiler's on
 */
bool active();

/**
 * Adds a span timed elsewhere to a name's times this frame, as a scope of
 * that long would: the GPU's passes, read back a few frames after they ran
 * (the renderer's "gpu time/..." names). Plotted in Tracy, in milliseconds,
 * while it's connected.
 * @param marker the name's (marker())
 * @param nanos how long, in nanoseconds
 */
void addTime(const Marker* marker, int64_t nanos);

/**
 * Tells Tracy of an allocation (its memory view) while it's connected.
 * Called by the engine's allocation tracking.
 * @param memory what was allocated
 * @param size its bytes
 */
void allocated(const void* memory, std::size_t size);

/**
 * Sets the profiler up for a run: reads the environment's settings (debug
 * features, so a release export ignores them) and takes the host's. Called
 * by the host once, as the game starts.
 * @param settings the host's settings (the player's `--profile`, a
 *        deterministic run's log cadence)
 */
void configure(const Settings& settings);

/**
 * Adds to a counter: how many of something a frame did (draw calls
 * recorded, items visited), logged beside the times and plotted in Tracy.
 * Same-named counts add up. Made by SFS_PROFILE_COUNT.
 * @param site the macro's site
 * @param name a literal, or a lasting name label() made
 * @param amount how many to add
 */
void count(Site& site, const char* name, uint64_t amount);

/**
 * Ends a frame: Tracy's frame mark, the frame's times into the run's, the
 * periodic and slow-frame log lines. Called by the host once a frame.
 */
void endFrame();

/**
 * Ends the run: writes the report the settings asked for and logs its top
 * rows. Called by the host as the game ends.
 */
void finish();

/**
 * Tells Tracy of a freed allocation while it's connected.
 * @param memory what was freed
 */
void freed(const void* memory);

/**
 * A lasting copy of a prefix and a name joined, for a scope, counter or
 * other label made at run time.
 * @param prefix what the name starts with
 * @param name what follows it
 * @return the joined name, kept until the program ends
 */
const char* label(const char* prefix, const std::string& name);

/**
 * The marker of a name, made the first time it's asked for.
 * @param name the name
 * @return its marker, kept until the program ends
 */
const Marker* marker(const char* name);

/**
 * The marker of a name made of a prefix and a type's readable name.
 * @param prefix what the name starts with
 * @param type the type whose readable name follows it
 * @return its marker, kept until the program ends
 */
const Marker* marker(const char* prefix, const std::type_info& type);

} // namespace sfs::profiling

#define SFS_PROFILE_JOIN2(a, b) a##b
#define SFS_PROFILE_JOIN(a, b) SFS_PROFILE_JOIN2(a, b)

#if defined(_MSC_VER)
  #define SFS_PROFILE_SIGNATURE __FUNCSIG__
#else
  #define SFS_PROFILE_SIGNATURE __PRETTY_FUNCTION__
#endif

#if SFS_DEBUG_FEATURES
  #define SFS_PROFILE_SITE()                                                   \
    static constinit ::sfs::profiling::Site SFS_PROFILE_JOIN(                  \
        sfsProfileSite, __LINE__)                                              \
    {                                                                          \
      __FILE__, SFS_PROFILE_SIGNATURE, __LINE__                                \
    }

  /**
   * Times the rest of the enclosing block under a name: a literal, or a
   * lasting name profiling::label() made.
   */
  #define SFS_PROFILE_SCOPE(name)                                              \
    SFS_PROFILE_SITE();                                                        \
    const ::sfs::profiling::Scope SFS_PROFILE_JOIN(sfsProfileScope, __LINE__)( \
        SFS_PROFILE_JOIN(sfsProfileSite, __LINE__), name)

  /**
   * Times the rest of the enclosing block under the function's name: its
   * class and its own name ("Spawner::spawn").
   */
  #define SFS_PROFILE_FUNCTION()                                               \
    SFS_PROFILE_SITE();                                                        \
    const ::sfs::profiling::Scope SFS_PROFILE_JOIN(                            \
        sfsProfileScope, __LINE__)(SFS_PROFILE_JOIN(sfsProfileSite, __LINE__))

  /** Adds `amount` to the counter `name` (profiling::count()). */
  #define SFS_PROFILE_COUNT(name, amount)                                      \
    do                                                                         \
    {                                                                          \
      SFS_PROFILE_SITE();                                                      \
      ::sfs::profiling::count(SFS_PROFILE_JOIN(sfsProfileSite, __LINE__),      \
                              name,                                            \
                              static_cast<uint64_t>(amount));                  \
    } while (false)
#else
  #define SFS_PROFILE_SCOPE(name) static_cast<void>(0)
  #define SFS_PROFILE_FUNCTION() static_cast<void>(0)
  #define SFS_PROFILE_COUNT(name, amount) static_cast<void>(sizeof(amount))
#endif
