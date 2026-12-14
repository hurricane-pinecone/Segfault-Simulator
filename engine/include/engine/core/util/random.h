#pragma once

#include <cstdint>
#include <string_view>

namespace sfs::random
{

/**
 * The next number from the engine's random source: one per process (a
 * splitmix64 sequence), seeded from the system's entropy when first used, safe
 * to call from any thread. For ids that must not repeat across runs or
 * machines (a scene entry's $sceneId), not for gameplay randomness, which
 * draws from a Stream.
 *
 * @return 64 random bits
 */
uint64_t next();

/**
 * Restart the source from `seed`, so the numbers that follow are the same on
 * every run (for tests).
 *
 * @param seed any value
 */
void seed(uint64_t seed);

/**
 * The run's gameplay seed, that every named Stream starts from: the one
 * seed() was last given (--seed, or 0 under --deterministic), else drawn
 * from the system's entropy the first time it's asked for.
 *
 * @return the seed
 */
uint64_t runSeed();

/**
 * A generator for gameplay draws: PCG32 (O'Neill, 2014), 16 bytes of state
 * and one multiply-add a draw, no allocation. It meets the standard's
 * uniform random bit generator, so it feeds sfs::math's random draws and
 * <random>'s distributions alike. A system or service keeps one as a member
 * and draws from it on its own thread; it's not safe to share between
 * threads.
 */
class Stream
{
public:
  using result_type = uint32_t;

  /**
   * A stream from a seed.
   * @param seed where it starts
   * @param sequence which of PCG's 2^63 independent sequences it follows
   */
  explicit Stream(uint64_t seed = 0, uint64_t sequence = 0);

  /** The largest value a draw gives. */
  static constexpr result_type max() { return ~result_type{0}; }

  /** The smallest value a draw gives. */
  static constexpr result_type min() { return 0; }

  /**
   * The stream of a name for this run: the run's seed mixed with the name,
   * so the same name draws the same numbers every run under one seed, and
   * no other stream's draws (nor the ids the engine draws) shift it.
   * @param name what it's for, such as "spawns"
   * @return the stream
   */
  static Stream named(std::string_view name);

  /**
   * The next draw.
   * @return 32 random bits
   */
  result_type operator()();

private:
  uint64_t m_increment = 0;
  uint64_t m_state = 0;
};

} // namespace sfs::random
