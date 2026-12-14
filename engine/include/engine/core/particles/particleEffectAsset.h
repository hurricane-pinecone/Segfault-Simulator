#pragma once

#include "engine/core/assets/scriptableObject.h"
#include "engine/core/particles/particleEffect.h"

namespace sfs
{

/**
 * A particle effect authored as an asset (`.asset`), as Unity's particle
 * system prefabs and Unreal's Niagara systems are: its look and motion, made
 * and tuned in the editor and saved with the project, instead of built in
 * code. It plays the first time anything names it, registered then under its
 * reference ("asset:<id>"):
 *
 *   sfs::AssetRef<sfs::ParticleEffectAsset> sparks;   // a field, set in the
 * editor
 *   ...
 *   particles().burst(sparks, hit.point);
 *
 * or a ParticleEmitterComponent's `effect` set to its reference, for an
 * effect that follows an entity. Its effect is copied as it's registered: an
 * edit to the asset shows from the next play.
 */
struct ParticleEffectAsset : ScriptableObject
{
  /** The effect it holds. */
  ParticleEffectDesc effect;
};

} // namespace sfs
