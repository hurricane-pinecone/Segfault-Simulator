#pragma once

#include <engine/core/assets/scriptableObject.h>
#include <engine/core/particles/particleEffectAsset.h>

#include <vector>

namespace rotgut
{

/** The blood a hit sprays, for hits up to a given damage. */
struct [[sfs::reflect]] ImpactEffects
{
  /** The most damage a hit may do and spray these. */
  float upTo = 0.0f;
  /** Fine droplets streaking out. */
  sfs::AssetRef<sfs::ParticleEffectAsset> spray;
  /** A few heavy globs, thrown less far. */
  sfs::AssetRef<sfs::ParticleEffectAsset> globs;
};

/** The game's particle effects (Settings::effects). */
struct EffectsSpec : sfs::ScriptableObject
{
  /** A blast's ball of fire, swelling out to about its reach. */
  sfs::AssetRef<sfs::ParticleEffectAsset> blast;
  /** A body blown apart: a burst of blood. */
  sfs::AssetRef<sfs::ParticleEffectAsset> burst;
  /** A body blown apart: lumps of it. */
  sfs::AssetRef<sfs::ParticleEffectAsset> chunks;
  /** Specks of fire thrown up from something burning. */
  sfs::AssetRef<sfs::ParticleEffectAsset> embers;
  /** Flames licking up a body standing. */
  sfs::AssetRef<sfs::ParticleEffectAsset> fire;
  /** Flames over a body lying down. */
  sfs::AssetRef<sfs::ParticleEffectAsset> fireLying;
  /** What a hit sprays, by how hard it hit, the softest first. */
  std::vector<ImpactEffects> impacts;
  /** A thin haze of blood where a shot goes in. */
  sfs::AssetRef<sfs::ParticleEffectAsset> mist;
  /** Hot bits a blast throws wide. */
  sfs::AssetRef<sfs::ParticleEffectAsset> sparks;
  /** A stump pumping blood out, in spurts. */
  sfs::AssetRef<sfs::ParticleEffectAsset> stump;
  /** A shot's streak of light from the gun to where it hits: its lifetime is
   *  the shot's flight. */
  sfs::AssetRef<sfs::ParticleEffectAsset> tracer;
};

} // namespace rotgut
