#pragma once

#include "engine/core/ecs/entity.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstdint>
#include <string>

namespace sfs
{

// Which terrain surface a decal sits on (set from particle-vs-terrain
// collision).
enum class DecalSurface : uint8_t
{
  Ground, // flat on a tile top
  Wall,   // on a vertical block face
  Water,  // floating on a water surface (fades; see fadeRate)
};

// How a decal is bounded to the surface it sits on. Default keeps it on that
// surface (a mark never spills past a platform edge); None lets it extend
// freely (e.g. a streak meant to trail off an edge).
enum class Clipping : uint8_t
{
  Surface,
  None,
};

// A request to lay down one persistent mark on the terrain, produced when a
// particle collides with the world and consumed by an IDecalSink.
struct DecalSpawn
{
  glm::vec2 worldPos{0.0f, 0.0f};
  float elevation = 0.0f; // surface elevation level it landed on

  DecalSurface surface = DecalSurface::Ground;

  // Projected (a 3D scene's): how deep the mark's box reaches, in the world's
  // units, laid on whatever surfaces it covers there (a wall, a car, a body),
  // its middle at (worldPos, elevation); 0, the default: it lies flat on the
  // game's plane, as below. A projected mark's image is `size` across, turned
  // by `rotation` about `facing`.
  float depth = 0.0f;
  // A projected mark's surface's outward normal (unit): it projects against
  // it.
  glm::vec3 facing{0.0f, 0.0f, 1.0f};
  // A projected mark's entity, which it moves and turns with (a body, a car)
  // and goes with; none: it stays where it's laid.
  EntityView follow;

  // Its size, in the plane's units: size.x its length (along `rotation`'s
  // local +X axis), size.y its width (across). Equal: a round splat; x > y: a
  // directional streak.
  glm::vec2 size{0.15f, 0.15f};
  float rotation = 0.0f;
  glm::vec4 color{0.35f, 0.0f, 0.0f, 0.85f};

  // Points at the effect's decal texture id; valid only for the addDecal() call
  // (the sink interns it). null falls back to the sink's default.
  const std::string* textureId = nullptr;
  // Points at the effect's normal map ("asset:<id>"), as textureId; null or
  // empty: flat.
  const std::string* normalTextureId = nullptr;
  // How rough its surface is: 1 matte, low wet and glossy.
  float roughness = 1.0f;

  // Per-second alpha decay. 0 = permanent (ground); > 0 = fades (water, wall
  // drips).
  float fadeRate = 0.0f;

  // A drip (a wall's): how fast, in the plane's units a second, it runs down
  // from where it landed, hanging from its top, until it's five times as long
  // as it was laid; 0: no drip.
  float dripSpeed = 0.0f;

  // Seconds the mark takes to spread out from its middle, from a fifth of
  // `size` to all of it (a pool welling up under a body); 0: laid at its size.
  float spreadTime = 0.0f;

  // On the ground, merged into the stain layer (DecalModule::setStainLayer())
  // with the marks it overlaps, rather than drawn on its own: its image gives
  // its shape, the layer its surface (its normal map, roughness, fading and
  // clipping are the layer's). Lasts until the layer reuses its tile.
  bool merge = false;

  // Keep the mark on the surface it hit (clip to clipMin..clipMax,
  // world-space). Default clips; set None to let it extend past the rect. The
  // rect is usually the collider or tile the mark stuck to.
  Clipping clipping = Clipping::Surface;
  glm::vec2 clipMin{0.0f, 0.0f};
  glm::vec2 clipMax{0.0f, 0.0f};

  // Hint for sinks that keep a hard + soft sprite: true = a crisp streak (hard
  // edge), false = a soft area blob.
  bool crisp = false;
};

// Receives decals from collisions. A render path's decal sink implements this;
// the Particles module holds a pointer to it (bridged by the scene, so neither
// depends on the other).
class IDecalSink
{
public:
  virtual ~IDecalSink() = default;
  virtual void addDecal(const DecalSpawn& spawn) = 0;
};

} // namespace sfs
