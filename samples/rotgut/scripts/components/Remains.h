#pragma once

#include <cstdint>

namespace rotgut
{

/** What's left lying about. */
enum class [[sfs::reflect]] RemainsKind : uint8_t
{
  /** A part shot off, or a lump of meat. */
  Gib,
  /** A body fallen dead. */
  Corpse,
  /** A part torn off a car. */
  Wreck,
};

/**
 * Something left lying about: RemainsSystem clears away the ones due to go
 * soonest when too many of its kind lie about. How long it lies is its
 * sfs::LifespanComponent's (none: until it's cleared or its tile goes).
 */
struct [[sfs::component]] Remains
{
  /** What it is: each kind has its own most that may lie about. */
  RemainsKind kind = RemainsKind::Gib;
};

} // namespace rotgut
