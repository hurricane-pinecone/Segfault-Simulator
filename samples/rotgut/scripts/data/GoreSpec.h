#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/assets/scriptableObject.h>

#include <glm/glm/ext/vector_float3.hpp>

#include <string>
#include <vector>

namespace rotgut
{

/** A blood stain's shape: merged with the stains it overlaps into one
 *  wet surface on the ground. */
struct [[sfs::reflect]] BloodStain
{
  /** Its shape, its alpha where it's blood ("asset:<id>" of a texture). */
  std::string texture;
};

/** What bodies coming apart look and sound like. */
struct GoreSpec : sfs::ScriptableObject
{
  /** A head shot off. */
  sfs::PrefabRef headGib;
  /** An arm shot off. */
  sfs::PrefabRef armGib;
  /** A leg shot off. */
  sfs::PrefabRef legGib;
  /** A lump of what a body blown apart leaves. */
  sfs::PrefabRef chunkGib;
  /** Splashes a hit throws on the ground (drawn thrown along +x), one
   *  picked for each. */
  std::vector<BloodStain> splatters;
  /** Pools that well up under the dead, one picked for each. */
  std::vector<BloodStain> pools;
  /** Blood dragged along the ground (drawn dragged along +x). */
  std::vector<BloodStain> smears;
  /** A splash's length, in metres. */
  [[sfs::range(0.1, 10)]] float splatterSize = 1.6f;
  /** A wound's mark on the body hit, in metres across. */
  [[sfs::range(0.05, 2)]] float woundSize = 0.35f;
  /** A splash's mark on a wall or car behind a hit, in metres across. */
  [[sfs::range(0.1, 5)]] float spatterSize = 0.9f;
  /** How far behind a hit blood reaches a wall or car, in metres. */
  [[sfs::range(0, 10)]] float spatterReach = 2.5f;
  /** How deep a mark on a body, wall or car reaches round its surface, in
   *  metres. */
  [[sfs::range(0.05, 2)]] float markDepth = 0.5f;
  /** A pool's width under a body, in metres. */
  [[sfs::range(0.1, 10)]] float poolSize = 1.8f;
  /** Seconds a pool takes to well up under a body. */
  [[sfs::range(0, 30)]] float poolSpread = 5.0f;
  /** The stains' colour (linear). */
  [[sfs::color]] glm::vec3 stainColor{0.2f, 0.008f, 0.006f};
  /** How much stains differ from one another in size, shape and shade. */
  [[sfs::range(0, 0.6)]] float stainVariance = 0.3f;
  /** How far a body bleeding as it crawls goes between smears, in metres. */
  [[sfs::range(0.05, 5)]] float trailSpacing = 0.35f;
  /** How wide its smears are, in metres. */
  [[sfs::range(0.05, 5)]] float trailWidth = 0.9f;
  /** Seconds a leg's stump bleeds on as it's dragged along. */
  [[sfs::range(0, 300)]] float trailTime = 30.0f;
  /** How wide the raised edge round a stain is, in metres. */
  [[sfs::range(0.005, 0.5)]] float stainRim = 0.05f;
  /** How much darker a stain's deep middle is than its edge. */
  [[sfs::range(0, 1)]] float stainDepthShade = 0.35f;
  /** How rough the stains are: low is wet, catching the light. */
  [[sfs::range(0, 1)]] float stainRoughness = 0.08f;
  /** Lumps a body blown apart leaves. */
  [[sfs::range(0, 30)]] int chunks = 8;
  /** Seconds a stump bleeds. */
  [[sfs::range(0, 30)]] float bleedTime = 6.0f;
  /** A hit's wet sound. */
  std::string splat;
  /** A body blown apart. */
  std::string splatBig;
  /** A part torn off. */
  std::string crunch;
  /** Gibs lying about at once, at most: the oldest go. */
  [[sfs::range(1, 500)]] int maxGibs = 90;
  /** Seconds a corpse lies before it goes. */
  [[sfs::range(0, 300)]] float corpseTime = 25.0f;
  /** Corpses lying about at once, at most: the oldest go. */
  [[sfs::range(1, 200)]] int maxCorpses = 30;
  /** Car parts lying about at most; the oldest go first. */
  [[sfs::range(1, 400)]] int maxWrecks = 60;
};

} // namespace rotgut
