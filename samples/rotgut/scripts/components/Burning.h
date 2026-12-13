#pragma once

namespace rotgut
{

/** A zombie on fire: BurningSystem burns it, and lets it spread. */
struct [[sfs::component]] Burning
{
  /** Seconds it burns for yet. */
  [[sfs::hide]] float left = 0.0f;
  /** Damage a second for each of its stacks. */
  [[sfs::hide]] float damage = 0.0f;
  /** How many fires it's caught: each burning round adds one, up to
   *  BurningSystem's most. */
  [[sfs::hide]] int stacks = 1;
  /** Seconds until it next takes its damage. */
  [[sfs::hide]] float tick = 0.0f;
  /** Seconds until it next spreads, and flames burst from it. */
  [[sfs::hide]] float flare = 0.0f;
};

} // namespace rotgut
