#include "engine/core/util/random.h"

#include "engine/core/util/hash.h"

#include <atomic>
#include <cstdint>
#include <random>
#include <string_view>

namespace sfs::random
{

namespace
{
// splitmix64's increment: every state is visited once before any repeats.
constexpr uint64_t GAMMA = 0x9E3779B97F4A7C15ull;

// PCG32's multiplier.
constexpr uint64_t MULTIPLIER = 6364136223846793005ull;

std::atomic<uint64_t>& runSeedState()
{
  static std::atomic<uint64_t> value{
      std::random_device{}() ^
      (static_cast<uint64_t>(std::random_device{}()) << 32)};
  return value;
}

std::atomic<uint64_t>& state()
{
  static std::atomic<uint64_t> value{
      std::random_device{}() ^
      (static_cast<uint64_t>(std::random_device{}()) << 32)};
  return value;
}
} // namespace

Stream::Stream(uint64_t seed, uint64_t sequence)
    : m_increment((sequence << 1u) | 1u)
{
  (*this)();
  m_state += seed;
  (*this)();
}

Stream Stream::named(std::string_view name)
{
  return Stream(mix64(runSeed() ^ fnv1a64(name)), fnv1a64(name));
}

Stream::result_type Stream::operator()()
{
  const uint64_t old = m_state;
  m_state = old * MULTIPLIER + m_increment;
  const auto shifted = static_cast<uint32_t>(((old >> 18u) ^ old) >> 27u);
  const auto rotation = static_cast<uint32_t>(old >> 59u);
  return (shifted >> rotation) | (shifted << ((32u - rotation) & 31u));
}

uint64_t next()
{
  return mix64(state().fetch_add(GAMMA, std::memory_order_relaxed) + GAMMA);
}

uint64_t runSeed() { return runSeedState().load(std::memory_order_relaxed); }

void seed(uint64_t seed)
{
  state().store(seed, std::memory_order_relaxed);
  runSeedState().store(seed, std::memory_order_relaxed);
}

} // namespace sfs::random
