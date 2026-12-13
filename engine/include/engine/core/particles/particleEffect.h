#pragma once

#include "engine/core/particles/particleCurves.h"
#include "engine/core/types/blendMode.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <string>

namespace sfs
{

class ISplatterShaper; // decalSplatter.h -- pluggable splatter topology

// The built-in look of a particle or decal mark, so a game picks a shape
// instead of naming an engine texture. Radial = the soft round "white_dot";
// Pixel = the crisp 1x1 "white_pixel". Set an explicit `texture` to override
// with custom art.
enum class ParticleShape : uint8_t
{
  Radial,
  Pixel,
};

// The engine texture a ParticleShape resolves to (filled into an empty
// `texture` at registerEffect time).
inline const char* builtinShapeTexture(ParticleShape shape)
{
  return shape == ParticleShape::Pixel ? "white_pixel" : "white_dot";
}

// Where a particle's spawn position is sampled from, relative to the emitter.
enum class EmissionShape : uint8_t
{
  Point,  // all at the origin
  Circle, // random point inside a disk of shapeRadius
  Ring,   // on the circle of shapeRadius
  Box,    // random point inside boxExtents
  Cone,   // origin; coneAngleDegrees narrows the launch direction spread
};

// What happens when a world particle's height reaches the ground (height <= 0).
enum class GroundBehavior : uint8_t
{
  None, // ignore the ground plane (height just keeps going)
  Die,  // kill the particle on contact
  Stick // pin it to the ground and let it linger for stickDuration
};

// Inclusive [min,max] range; a value is drawn uniformly between them per
// particle.
struct FloatRange
{
  static FloatRange of(float v) { return {v, v}; }
  static FloatRange of(float a, float b) { return {a, b}; }

  float min = 0.0f;
  float max = 0.0f;
};

// The persistent mark a particle leaves where it lands (see
// ParticleEffectDesc:: leavesDecal). Consumed by an IDecalSink.
struct DecalSpec
{
  // The mark's look: a built-in shape, or an explicit `texture` for custom art
  // (a non-empty texture wins). The flat path also picks crisp streaks vs soft
  // drops from its own sprite pair; this drives the iso path's single texture.
  ParticleShape look = ParticleShape::Radial;
  std::string texture;          // custom override; empty -> look's built-in
  bool useParticleColor = true; // tint from the particle's current colour
  glm::vec3 color{0.35f, 0.0f, 0.0f}; // used when !useParticleColor

  // The mark's surface, as light falls on it: a normal map ("asset:<id>" of
  // a texture, read as data; empty: flat), turned with the mark, and how
  // rough it is (1: matte, like dust or paint; low: wet and glossy, like
  // blood or oil, catching highlights).
  std::string normalTexture;
  float roughness = 1.0f;

  // Impact speed (in the effect's velocity units) at which the splatter shaping
  // elongates / fans fully -- a few tiles/sec on the iso path, a few hundred
  // px/sec on the flat path. See decalSplatter.h.
  float impactRef = 4.0f;

  // The soft area "pool" laid at the hit -- the main blob a stain reads as.
  struct Pool
  {
    FloatRange size{0.1f, 0.22f}; // footprint (effect's world units)
    float alpha = 0.85f;
    bool soft = true; // soft radial blob vs a crisp filled mark
  } pool;

  // The crisp directional streaks flung along the impact direction.
  struct Streaks
  {
    int maxCount = 2;         // up to this many, scaled by impact energy
    float width = 0.03f;      // thickness (effect's world units)
    float lengthScale = 1.0f; // multiplies the speed-driven length
    bool crisp = true;
  } streaks;

  // The splatter TOPOLOGY: how a hit becomes a set of marks. Null = the engine
  // default (soft pool + crisp fan streaks, tuned by pool/streaks above). Point
  // it at a game-owned ISplatterShaper for a fully custom pattern. See
  // decalSplatter.h.
  const ISplatterShaper* shaper = nullptr;
};

// The authoring description of a particle effect. Plain data with
// fixed-capacity members (Curve/Gradient) and no std::function, so a Lua/JSON
// loader can build one later and hand it to Particles::registerEffect
// unchanged.
struct ParticleEffectDesc
{
  // --- emission shape (spawn position offset from the emitter origin) ---
  EmissionShape shape = EmissionShape::Point;
  float shapeRadius = 0.0f;         // Circle/Ring base radius (world tiles)
  float coneAngleDegrees = 30.0f;   // Cone launch half-angle
  glm::vec2 boxExtents{0.0f, 0.0f}; // Box half-extents (world tiles)

  // --- emission rate / bursts ---
  float emitRate = 0.0f;      // continuous particles/sec (component emitters)
  int burstCount = 0;         // particles per burst (spawnBurst / repeating)
  float burstInterval = 0.0f; // >0 = an emitter re-bursts every N seconds

  // --- per-particle initial state (sampled per particle) ---
  FloatRange lifetime{1.0f, 1.0f};
  FloatRange speed{0.0f, 0.0f}; // planar launch speed (tiles/sec)
  FloatRange launchHeightSpeed{0.0f,
                               0.0f};     // vertical launch speed (height/sec)
  FloatRange startHeight{0.0f, 0.0f};     // initial height above ground
  FloatRange size{1.0f, 1.0f};            // base size in tiles (x sizeOverLife)
  FloatRange rotation{0.0f, 0.0f};        // initial rotation (radians)
  FloatRange angularVelocity{0.0f, 0.0f}; // spin (radians/sec)

  // Planar launch direction is a random angle within this full spread
  // (radians), centred on +X. Default = full circle (omnidirectional spray).
  // Cone overrides this with coneAngleDegrees.
  float directionSpread = 6.28318530718f;

  // --- forces (world units) ---
  glm::vec2 gravity{0.0f, 0.0f}; // planar acceleration (tiles/sec^2)
  float gravityZ = 0.0f;         // vertical acceleration; negative = falls
  float drag = 0.0f; // linear velocity damping per second (0 = none)
  // The share of the wind (the scene's Wind, and the WindZoneComponents its
  // emitter is in) its particles are carried toward by their drag: drag *
  // windInfluence * wind is added to the planar acceleration, so they settle
  // at windInfluence times the wind. 0: none.
  float windInfluence = 0.0f;

  // --- appearance over normalized life (age / lifetime) ---
  Curve sizeOverLife = Curve::constant(1.0f);
  Gradient colorOverLife = Gradient::constant(glm::vec3{1.0f});
  Curve alphaOverLife = Curve::constant(1.0f);

  // --- texture / sprite-sheet animation ---
  // The billboard's look: a built-in shape, or an explicit `texture` to
  // override with custom art (a non-empty texture wins).
  ParticleShape look = ParticleShape::Radial;
  std::string texture;        // custom override; empty -> look's built-in
  int frameCols = 1;          // sprite-sheet columns
  int frameRows = 1;          // sprite-sheet rows
  float frameFps = 0.0f;      // >0 animates frames over time
  bool frameOverLife = false; // true maps normalized age across all frames

  // --- rendering / simulation ---
  BlendMode blend = BlendMode::Alpha;
  // Lit by the scene's light as matter is (the sun, the sky, lamps; shaded
  // like a surface facing up and toward the camera), rather than shown as its
  // own colour. For dust, sand, spray in a lit 3D world, which unlit would
  // glow at night and look dim by day. Off for light (sparks, embers).
  bool lit = false;
  // Drawn stretched along its velocity, as Unity's stretched billboards:
  // seconds of its motion its length grows by (a quad `size` across and
  // size + speed * stretch long, its speed as the camera sees it). For
  // tracers, rain, sparks thrown fast. 0: a plain billboard.
  float stretch = 0.0f;
  GroundBehavior ground = GroundBehavior::None;
  float stickDuration =
      0.0f; // Stick: extra seconds a grounded particle lingers
  // The ground is its emitter's own plane (the emitter's height), not the
  // collision source's surface: for ground the source doesn't know (a 3D
  // world's fields, a trailer's load) and to skip its sweeps. Set the
  // emitter on that ground and its offset's z to the height it emits from.
  bool landsOnPlane = false;

  // --- persistent decals ---
  // When true (and a decal sink + terrain source are wired), a particle leaves
  // a permanent mark on the surface it collides with.
  bool leavesDecal = false;
  DecalSpec decal;

  // --- budget ---
  int maxParticles = 512; // capacity per live occurrence of this effect
};

} // namespace sfs
