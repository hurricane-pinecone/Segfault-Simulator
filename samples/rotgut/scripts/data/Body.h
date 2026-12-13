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

/** The model node each part is (makeArt.py's names). */
inline constexpr const char* PART_NODES[PART_COUNT] =
    {"Head", "Torso", "ArmL", "ArmR", "LegL", "LegR"};

/** Whether a part comes off when it's shot apart (all but the torso). */
inline constexpr bool severable(Part part) { return part != Part::Torso; }

} // namespace rotgut
