#pragma once

#include "engine/core/assets/scriptableObject.h"

namespace sfs
{

/**
 * What a kind of ground is (an .asset): snow, mud, sand, turf, a road's base.
 * How far things sink in it, how wet and loose ground gives more, how it packs
 * under a load and how it holds water. A GroundComponent's cells each have
 * one, beside their own wetness, density and rut.
 */
struct GroundMaterial : ScriptableObject
{
  /**
   * How far dense ground stops being just churned: packed less than this,
   * mud isn't held up by it.
   */
  [[sfs::range(0, 1)]] float churnedDensity = 0.6f;
  /** How much of a pass's packing dry ground takes. */
  [[sfs::range(0, 2)]] float dryPacking = 0.1f;
  /** How soft it is at its driest: 0 hard to 1 softest. */
  [[sfs::range(0, 1)]] float drySoftness = 0.1f;
  /** At this wetness and drier it's no softer than drySoftness. */
  [[sfs::range(0, 1)]] float firmBelow = 0.2f;
  /**
   * Drier than this it's hardened: a rut stays as it is, and another pass
   * doesn't deepen it.
   */
  [[sfs::range(0, 1)]] float hardBelow = 0.5f;
  /** Its softness and mud are scaled by this: under 1 when roots bind it. */
  [[sfs::range(0, 1)]] float hold = 1.0f;
  /** It's at least this soft, however dry. */
  [[sfs::range(0, 1)]] float leastSoftness = 0.0f;
  /** How much further the loosest ground sinks than settled ground. */
  [[sfs::range(1, 3)]] float looseSink = 1.5f;
  /** The deepest anything sinks into it (metres). */
  [[sfs::range(0, 2)]] float maxSink = 0.3f;
  /** How much further things sink in the wettest mud, of their sink. */
  [[sfs::range(0, 5)]] float mudSink = 1.0f;
  /** Wetter than this it turns to mud. */
  [[sfs::range(0, 1)]] float muddyAbove = 0.85f;
  /** How far the hardest-packed ground sinks, of settled ground. */
  [[sfs::range(0, 1)]] float packedSink = 0.35f;
  /**
   * How much of what's left to fully packed one pass at referencePressure
   * packs it, on settled ground wet enough to take all of it.
   */
  [[sfs::range(0, 1)]] float packing = 0.4f;
  /** How much deeper each pass along a wet rut presses it, of its sink. */
  [[sfs::range(0, 1)]] float passDeepening = 0.15f;
  /** How fast water stands on it, loose (0 to 1). */
  [[sfs::range(0, 1)]] float pondingLoose = 0.1f;
  /** How fast water stands on it, packed (0 to 1). */
  [[sfs::range(0, 1)]] float pondingPacked = 1.0f;
  /** How fast water stands on it soaked through, however loose (0 to 1). */
  [[sfs::range(0, 1)]] float pondingSoaked = 0.6f;
  /** The pressure (kPa) that sinks referenceSink into it. */
  [[sfs::range(1, 1000)]] float referencePressure = 80.0f;
  /** How far that pressure sinks into it at its softest (metres). */
  [[sfs::range(0, 2)]] float referenceSink = 0.11f;
  /** Its density when nothing's touched it. */
  [[sfs::range(0.01, 0.99)]] float settledDensity = 0.35f;
  /** The power its sink grows by with pressure. */
  [[sfs::range(0.2, 1.5)]] float sinkExponent = 0.75f;
  /** At this wetness and wetter it's as soft as it gets. */
  [[sfs::range(0, 1)]] float softAbove = 0.85f;
  /** How much more of a pass's packing the wettest ground takes. */
  [[sfs::range(0, 3)]] float wetPacking = 1.6f;
};

} // namespace sfs
