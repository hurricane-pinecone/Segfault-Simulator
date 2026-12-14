#pragma once

#include <engine/core/assets/scriptableObject.h>

namespace rotgut
{

struct ArenaSpec;
struct ArsenalSpec;
struct EffectsSpec;
struct GoreSpec;
struct RosterSpec;
struct TownSpec;

/**
 * The game's settings for this scene: which of each settings asset it plays
 * with, set in Scene Settings > Scene Data.
 */
struct [[sfs::scene_data]] Settings
{
  /** How a run goes: the horde, its pace, the props, levelling up. */
  sfs::AssetRef<ArenaSpec> arena;
  /** The guns a survivor may be offered. */
  sfs::AssetRef<ArsenalSpec> arsenal;
  /** How fire, blasts and tracers look. */
  sfs::AssetRef<EffectsSpec> effects;
  /** How blood, gibs and corpses look and last. */
  sfs::AssetRef<GoreSpec> gore;
  /** The survivors who may join. */
  sfs::AssetRef<RosterSpec> roster;
  /** The town's blocks, and how big a tile is. */
  sfs::AssetRef<TownSpec> town;
};

} // namespace rotgut
