#pragma once

#include "engine/core/jobs/jobSystem.h"
#include "engine/runtime/serialization/sceneOverride.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

/**
 * How a game is run, as its command line says (docs/runtime/headless): Godot-
 * style flags for automated runs (a test, a benchmark, a server) and the
 * arguments after `--`, which are the game's own. The host reads the ones
 * about what to load and how to show it (`game`, `module`, `scene`,
 * `headless`, `log`); Game::setRunOptions() takes the rest.
 *
 * Flags that reach into a game's state or measure it (`--set`,
 * `--overrides`, `--hash-every`, `--trace`, `--dump-at`, `--dump-dir`,
 * `--profile`) are debug features: only where debug features are allowed
 * (debugFeatures.h).
 */
struct RunOptions
{
  /**
   * Whether any flag that's a debug feature is set (see above).
   * @return the first such flag's name, alphabetically (`--set` for an
   *         override from either flag); empty for none
   */
  std::string_view debugFlag() const;

  /**
   * Reads a command line. An argument before `--` it doesn't know, a flag
   * with no value after it and a value a flag can't take are errors.
   * @param arguments the command line's arguments, the program's name left
   *        out
   * @return the options, or what's wrong with the command line (for the
   *         person running it)
   */
  static std::expected<RunOptions, std::string>
  parse(const std::vector<std::string>& arguments);

  /**
   * Whether a game time has come to a time a flag names (`--seconds`,
   * `--hash-every`, `--dump-at`): at it or past it, allowing for the
   * rounding a sum of frame times gathers (60 frames of 1/60 s add up to a
   * hair under 1 s).
   * @param gameTime the game seconds played
   * @param at the time named
   * @return whether it has come
   */
  static bool reached(double gameTime, double at);

  /** The game's own arguments: everything after `--`. */
  std::vector<std::string> arguments;
  /**
   * `--deterministic`: the same run every time, whatever the machine's load
   * and threads: fixed frames (60 a second unless `fixedFrameRate`), the
   * scenes' jobs and planning in lockstep (`lockstep`), the log stamped with
   * game time, and the engine's random source seeded (`seed`, 0 unless
   * given).
   */
  bool deterministic = false;
  /**
   * `--dump-at S[,S...]`: game seconds at which the scene's state is written
   * out whole (StateTrace::state()), at the first frame at or past each.
   */
  std::vector<double> dumpAt;
  /** `--dump-dir`: where `dumpAt`'s files go (the working folder if empty). */
  std::filesystem::path dumpDir;
  /** `--fail-on REGEX`: ends the run as failed at a log line it matches. */
  std::string failOn;
  /** `--fixed-fps N`: each frame is 1/N seconds long; 0: measured. */
  double fixedFrameRate = 0.0;
  /** `--frames N`: ends the run as timed out after N frames; 0: no limit. */
  uint64_t frames = 0;
  /**
   * `--game FOLDER`: the game's folder, a project's or an export's, played
   * read-only; empty: the executable's. A project's starts in the scene its
   * project file names unless `scene` names another.
   */
  std::filesystem::path game;
  /**
   * `--hash-every S`: every S game seconds, a line of the scene's state
   * hashes (StateTrace); 0: none.
   */
  double hashEvery = 0.0;
  /** `--headless`: no window, graphics, audio, input or dialogs. */
  bool headless = false;
  /**
   * How lockstep runs time the scenes' planning (`--latency
   * zero|estimate[:scale]`, `--jitter SEED[:AMOUNT]`, `--plan-workers N`);
   * used under `deterministic`.
   */
  JobSystem::LockstepTiming lockstep;
  /** `--log FILE`: the log file; empty: the host's usual one. */
  std::filesystem::path log;
  /** `--module FILE`: the game's code, built anywhere; empty: its own. */
  std::filesystem::path module;
  /**
   * `--set TARGET=JSON` (each, in order) and `--overrides FILE`'s (a JSON
   * object of targets and values, in its order): set in the first scene
   * played, after its file loads and before its scripts start.
   */
  std::vector<SceneOverride> overrides;
  /**
   * `--profile FILE`: at the run's end, each profiled scope's totals as JSON
   * (docs/runtime/profiling); empty: none.
   */
  std::filesystem::path profile;
  /**
   * `--save-dir FOLDER`: where the game's saves (facility::Saves) go, so a
   * test run starts from none and leaves the player's alone; empty: the
   * host's usual folder.
   */
  std::filesystem::path saveDir;
  /**
   * `--scene FILE`: the scene to start in, in the game's folder; empty: the
   * game's start scene (its game.json's, or a project's project file's).
   */
  std::filesystem::path scene;
  /** `--seconds S`: ends the run as timed out after S game seconds; 0: none. */
  double seconds = 0.0;
  /** `--seed N`: seeds the engine's random source (sfs::random). */
  std::optional<uint64_t> seed;
  /**
   * `--threads N`: the real threads background jobs run on; 0: one fewer
   * than the machine has. Only the speed changes with it.
   */
  unsigned threads = 0;
  /** `--trace FILE`: where `hashEvery`'s lines go; empty: the log. */
  std::filesystem::path trace;
  /** `--until REGEX`: ends the run as passed at a log line it matches. */
  std::string until;

private:
  /** One flag the command line takes. */
  struct Flag
  {
    /**
     * Whether it's set in some options; null unless it's a debug feature
     * (debugFlag()).
     */
    bool (*given)(const RunOptions& options) = nullptr;
    /** Its name, as typed (`--seconds`). */
    std::string_view name;
    /**
     * Takes its value (empty for a flag that takes none) into some options.
     * Returns what's wrong with it, for the person running the game (empty:
     * nothing).
     */
    std::string (*read)(RunOptions& options,
                        std::string_view flag,
                        std::string_view value) = nullptr;
    /** Whether a value follows it. */
    bool valued = true;
  };

  // A count: a whole number, at least `least`.
  static std::optional<uint64_t> count(std::string_view text, uint64_t least);
  // A finite number, above 0 unless `zero`.
  static std::optional<double> number(std::string_view text, bool zero);
  // A count flag's value, at least `least`; what's wrong with it.
  static std::string readCount(std::string_view flag,
                               std::string_view value,
                               uint64_t least,
                               uint64_t& into);
  // `--dump-at S[,S...]`; what's wrong with it.
  std::string readDumpAt(std::string_view value);
  // `--jitter SEED[:AMOUNT]`; what's wrong with it.
  std::string readJitter(std::string_view value);
  // `--latency zero|estimate[:scale]`; what's wrong with it.
  std::string readLatency(std::string_view value);
  // A flag's number above 0; what's wrong with it.
  static std::string
  readNumber(std::string_view flag, std::string_view value, double& into);
  // `--overrides FILE`; what's wrong with it.
  std::string readOverrides(const std::filesystem::path& file);
  // A flag's regular expression (ECMAScript); what's wrong with it.
  static std::string
  readRegex(std::string_view flag, std::string_view value, std::string& into);
  // `--set TARGET=JSON`; what's wrong with it.
  std::string readSet(std::string_view value);

  // Every flag, alphabetically.
  static const Flag FLAGS[];
};

} // namespace sfs
