#pragma once
// sfs-ignore-file(no-script-type): helpers, nothing to register

#include <engine/core/util/random.h>

#include <cstdint>
#include <random>

namespace rotgut
{

/**
 * A generator for gameplay draws, seeded from the engine's random source:
 * different every game, the same every run under --deterministic or --seed.
 * @return the generator
 */
inline std::minstd_rand runRandom()
{
  return std::minstd_rand(static_cast<std::uint_fast32_t>(sfs::random::next()));
}

} // namespace rotgut
