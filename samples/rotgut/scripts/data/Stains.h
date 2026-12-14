#pragma once
// sfs-ignore-file(no-script-type): helpers, nothing to register

#include <engine/core/ecs/entity.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/particles/decal.h>
#include <engine/core/rendering/stains.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/decals.h>
#include "data/GoreSpec.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <vector>

namespace rotgut
{

/**
 * Lays a blood stain on the ground, as the scene's GoreSpec has them: one of
 * `looks` picked at random, its colour and, by the spec's variance, a shade,
 * size and shape of its own, merged into the stain layer with the stains it
 * overlaps (one wet surface, the spec's).
 * @param decals the scene's marks (nothing's laid in a scene that draws
 *        none)
 * @param gore the spec
 * @param looks the stains to pick from (none: nothing's laid)
 * @param at where its middle lies, on the ground
 * @param rotation which way its image's +x runs, in radians
 * @param size its size, in metres (length along its +x, then width)
 * @param spreadTime seconds it takes to well up (0: at once)
 * @param random the draws
 * @param opacity how much of it shows, 0 to 1
 */
inline void layStain(const sfs::facility::Decals& decals,
                     const GoreSpec& gore,
                     const std::vector<BloodStain>& looks,
                     const glm::vec2& at,
                     float rotation,
                     const glm::vec2& size,
                     float spreadTime,
                     sfs::random::Stream& random,
                     float opacity = 1.0f)
{
  if (looks.empty() || !decals.available())
    return;

  // The layer's look: set again each time, a no-op unless the spec changed.
  sfs::StainLayerSettings layer;
  layer.roughness = gore.stainRoughness;
  layer.rimWidth = gore.stainRim;
  layer.depthShade = gore.stainDepthShade;
  layer.maxTiles = sfs::STAIN_MOST_TILES;
  decals.setStainLayer(layer);

  // A draw of the stain's variance either way.
  const auto vary = [&random, v = gore.stainVariance]
  { return sfs::math::randomRange(random, -v, v); };
  const BloodStain& look = looks[sfs::math::randomIndex(random, looks.size())];
  sfs::DecalSpawn spawn;
  spawn.worldPos = at;
  spawn.size = size * (1.0f + vary()) * glm::vec2(1.0f + vary() * 0.7f, 1.0f);
  spawn.rotation = rotation;
  spawn.color = glm::vec4(gore.stainColor * (1.0f + vary() * 0.6f), opacity);
  spawn.textureId = &look.texture;
  spawn.merge = true;
  spawn.spreadTime = spreadTime * (1.0f + vary());
  spawn.clipping = sfs::Clipping::None;
  decals.add(spawn);
}

/**
 * Lays a blood mark over whatever's at a point (a body, a wall, a car), as
 * the scene's GoreSpec has them: one of `looks` picked at random, turned at
 * random, its colour and size varied as a stain's, wet as the stains are,
 * and moving with what it's on.
 * @param decals the scene's marks (nothing's laid in a scene that draws
 *        none)
 * @param gore the spec
 * @param looks the marks to pick from (none: nothing's laid)
 * @param at its middle, on the surface
 * @param facing the surface's outward normal there
 * @param size how wide it is, in metres
 * @param on what it's on, which it moves with (none: it stays put)
 * @param random the draws
 */
inline void layMark(const sfs::facility::Decals& decals,
                    const GoreSpec& gore,
                    const std::vector<BloodStain>& looks,
                    const glm::vec3& at,
                    const glm::vec3& facing,
                    float size,
                    const sfs::EntityView& on,
                    sfs::random::Stream& random)
{
  if (looks.empty() || !decals.available())
    return;

  const auto vary = [&random, v = gore.stainVariance]
  { return sfs::math::randomRange(random, -v, v); };
  const BloodStain& look = looks[sfs::math::randomIndex(random, looks.size())];
  sfs::DecalSpawn spawn;
  spawn.worldPos = glm::vec2(at);
  spawn.elevation = at.z;
  spawn.facing = facing;
  spawn.depth = gore.markDepth;
  spawn.size = glm::vec2(size * (1.0f + vary()));
  spawn.rotation = sfs::math::randomAngle(random);
  spawn.color = glm::vec4(gore.stainColor * (1.0f + vary() * 0.6f), 1.0f);
  spawn.roughness = gore.stainRoughness;
  spawn.textureId = &look.texture;
  spawn.follow = on;
  decals.add(spawn);
}

} // namespace rotgut
