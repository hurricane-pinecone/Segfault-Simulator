#pragma once

#include <cstdint>

namespace rotgut
{

/** A part of a body, where a shot lands and what can come off. */
enum class [[sfs::reflect]] Part : uint8_t
{
  Head,
  Torso,
  ArmL,
  ArmR,
  LegL,
  LegR,
};

/** How many parts a body has. */
inline constexpr int PART_COUNT = 6;

/** Whether a part comes off when it's shot apart (all but the torso). */
inline constexpr bool severable(Part part) { return part != Part::Torso; }

} // namespace rotgut
