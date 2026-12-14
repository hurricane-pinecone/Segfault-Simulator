#pragma once

#include <cstdint>
#include <string_view>

namespace sfs
{

/**
 * A name in animation (a controller's parameter or state, a clip's marker),
 * as a 32-bit hash: what game code compares and passes, as Unity's
 * Animator.StringToHash() gives, so a frame's calls compare numbers rather
 * than strings. Made with animationName(), at compile time for a constant:
 *
 *   constexpr sfs::AnimationName SPEED = sfs::animationName("speed");
 *
 * The empty name is 0, which names nothing.
 */
struct AnimationName
{
  /** @return whether it names something */
  constexpr explicit operator bool() const { return value != 0; }

  constexpr bool operator==(const AnimationName&) const = default;

  /** The hash (0: no name). */
  uint32_t value = 0;
};

/**
 * A name's hash (FNV-1a, 32-bit): the same for the same text on every
 * platform and in every run.
 * @param name the name
 * @return its hash; 0 for the empty name
 */
constexpr AnimationName animationName(std::string_view name)
{
  if (name.empty())
    return {};

  uint32_t hash = 2166136261u;

  for (const char c : name)
    hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;

  // 0 is kept for no name.
  return {hash != 0 ? hash : 1u};
}

} // namespace sfs
