#pragma once

#include <sfs/sfs.h>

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
 * Something left lying about: RemainsSystem clears it away once it has lain
 * long enough, or when too many of its kind lie about.
 */
struct [[sfs::component]] Remains
{
  /** What it is: each kind has its own most that may lie about. */
  RemainsKind kind = RemainsKind::Gib;
  /** Seconds it lies about. */
  [[sfs::range(0, 300)]] float life = 20.0f;

  /** Seconds it's been lying about. */
  [[sfs::hide]] float age = 0.0f;
};

} // namespace rotgut
