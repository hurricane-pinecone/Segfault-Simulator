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

/**
 * The built-in look of a particle or decal mark, so a game picks a shape
 * instead of naming an engine texture. Radial = the soft round "white_dot";
 * Pixel = the crisp 1x1 "white_pixel". Set an explicit `texture` to override
 * with custom art.
 */
enum class [[sfs::reflect]] ParticleShape : uint8_t
{
  Radial,
  Pixel,
};

/**
 * The engine texture a ParticleShape draws with.
 * @param shape the shape
 * @return "white_pixel" for Pixel, else "white_dot"
 */
inline const std::string& builtinShapeTexture(ParticleShape shape)
{
  static const std::string dot = "white_dot";
  static const std::string pixel = "white_pixel";
  return shape == ParticleShape::Pixel ? pixel : dot;
}

/** Where a particle's spawn position is drawn from, round its emitter. */
enum class [[sfs::reflect]] EmissionShape : uint8_t
{
  Point,  // all at the origin
  Circle, // random point inside a disk of shapeRadius
  Ring,   // on the circle of shapeRadius
  Box,    // random point inside boxExtents
  Cone,   // origin; coneAngleDegrees narrows the launch direction spread
};

/** What a particle does when it reaches the ground (its height <= 0). */
enum class [[sfs::reflect]] GroundBehavior : uint8_t
{
  None, // ignore the ground plane (height just keeps going)
  Die,  // kill the particle on contact
  Stick // pin it to the ground and let it linger for stickDuration
};

/** An inclusive [min, max] range: each particle draws a value in it. */
struct [[sfs::reflect]] FloatRange
{
  static FloatRange of(float v) { return {v, v}; }
  static FloatRange of(float a, float b) { return {a, b}; }

  /** The least it draws. */
  float min = 0.0f;
  /** The most it draws. */
  float max = 0.0f;
};

/** The soft pool a splatter lays where it hits: the main blob a stain reads
 *  as. */
struct [[sfs::reflect]] DecalPool
{
  /** How big across, in the effect's world units. */
  FloatRange size{0.1f, 0.22f};
  /** How opaque. */
  [[sfs::range(0, 1)]] float alpha = 0.85f;
  /** A soft radial blob; off, a crisp filled mark. */
  bool soft = true;
};

/** The crisp streaks a splatter flings along the way it hit. */
struct [[sfs::reflect]] DecalStreaks
{
  /** The most it flings, fewer the softer the hit. */
  int maxCount = 2;
  /** How thick, in the effect's world units. */
  float width = 0.03f;
  /** Multiplies the length the hit's speed gives them. */
  float lengthScale = 1.0f;
  /** Crisp edged; off, soft. */
  bool crisp = true;
};

/**
 * The lasting mark a particle leaves where it lands (see
 * ParticleEffectDesc::leavesDecal), stamped through an IDecalSink.
 */
struct [[sfs::reflect]] DecalSpec
{
  /**
   * The mark's look: a built-in shape, or an explicit `texture` for custom art
   * (a non-empty texture wins). The flat path also picks crisp streaks or
   * soft drops from its own sprite pair; this drives the iso path's single
   * texture.
   */
  ParticleShape look = ParticleShape::Radial;
  /** Custom art ("asset:<id>" of a texture); empty: the look's built-in. */
  std::string texture;
  /** Tinted the particle's colour as it lands; off, `color`. */
  bool useParticleColor = true;
  /** Its colour when it isn't the particle's. */
  [[sfs::color]] glm::vec3 color{0.35f, 0.0f, 0.0f};
  /**
   * Its surface as light falls on it: a normal map ("asset:<id>" of a
   * texture, read as data; empty: flat), turned with the mark.
   */
  std::string normalTexture;
  /** How rough: 1 matte, like dust or paint; low, wet and glossy, like blood
   *  or oil, catching highlights. */
  [[sfs::range(0, 1)]] float roughness = 1.0f;
  /**
   * The impact speed (in the effect's velocity units) at which the splatter
   * stretches and fans fully: a few tiles a second on the iso path, a few
   * hundred pixels a second on the flat path (see decalSplatter.h).
   */
  float impactRef = 4.0f;
  /** The soft pool it lays at the hit. */
  DecalPool pool;
  /** The streaks it flings along the impact. */
  DecalStreaks streaks;
  /**
   * How a hit becomes a set of marks: null for the engine's (a soft pool and
   * crisp fanned streaks, as `pool` and `streaks` tune them), or a game's own
   * ISplatterShaper for a pattern of its own (see decalSplatter.h). Set from
   * code; an asset can't name one.
   */
  [[sfs::hide]] const ISplatterShaper* shaper = nullptr;
};

/**
 * A particle effect, as it's authored: plain data of fixed capacity (its
 * curves and gradient hold their keys inline), so it's read where it lies.
 * Registered by name (ParticleEngine::registerEffect), or authored as a
 * ParticleEffectAsset that registers itself the first time it plays.
 */
struct [[sfs::reflect]] ParticleEffectDesc
{
  /** Where its particles start round the emitter. */
  EmissionShape shape = EmissionShape::Point;
  /** A Circle's or Ring's radius, in world units. */
  float shapeRadius = 0.0f;
  /** A Cone's launch half-angle, in degrees. */
  [[sfs::range(0, 180)]] float coneAngleDegrees = 30.0f;
  /** A Box's half-extents, in world units. */
  glm::vec2 boxExtents{0.0f, 0.0f};
  /** Particles a second a component emitter keeps making (0: none). */
  float emitRate = 0.0f;
  /** Particles a burst makes (a one-off burst, or a repeating emitter's). */
  int burstCount = 0;
  /** An emitter bursts again every this many seconds (0: never). */
  float burstInterval = 0.0f;
  /** How long each particle lives, in seconds. */
  FloatRange lifetime{1.0f, 1.0f};
  /** How fast each is launched across the plane, world units a second. */
  FloatRange speed{0.0f, 0.0f};
  /** How fast each is launched upward, world units a second. */
  FloatRange launchHeightSpeed{0.0f, 0.0f};
  /** How high above the ground each starts. */
  FloatRange startHeight{0.0f, 0.0f};
  /** How big each is across, in world units (times `sizeOverLife`). */
  FloatRange size{1.0f, 1.0f};
  /** How each is turned at its start, in radians. */
  FloatRange rotation{0.0f, 0.0f};
  /** How fast each spins, radians a second. */
  FloatRange angularVelocity{0.0f, 0.0f};
  /**
   * The spread, in radians, of the ways it's launched across the plane,
   * centred on +X (the burst's aim): a full turn sprays every way. A Cone
   * uses `coneAngleDegrees` instead.
   */
  [[sfs::range(0, 6.2832)]] float directionSpread = 6.28318530718f;
  /** Its pull across the plane, world units a second squared. */
  glm::vec2 gravity{0.0f, 0.0f};
  /** Its pull up (negative: it falls), world units a second squared. */
  float gravityZ = 0.0f;
  /** How much of its speed it loses a second (0: none). */
  float drag = 0.0f;
  /**
   * The share of the wind (the scene's Wind, and the WindZoneComponents its
   * emitter is in) its drag carries it toward: it settles at this times the
   * wind (0: none).
   */
  [[sfs::range(0, 1)]] float windInfluence = 0.0f;
  /** Its size over its life, times its drawn `size`. */
  Curve sizeOverLife = Curve::constant(1.0f);
  /** Its colour over its life, linear RGB. */
  Gradient colorOverLife = Gradient::constant(glm::vec3{1.0f});
  /** Its opacity over its life. */
  Curve alphaOverLife = Curve::constant(1.0f);
  /** Its look: a built-in shape, unless `texture` is set. */
  ParticleShape look = ParticleShape::Radial;
  /** Custom art ("asset:<id>" of a texture); empty: the look's built-in. */
  std::string texture;
  /** Columns of a sprite sheet `texture` is. */
  int frameCols = 1;
  /** Rows of a sprite sheet `texture` is. */
  int frameRows = 1;
  /** Frames a second its sheet plays at (0: the first frame only). */
  float frameFps = 0.0f;
  /** Its sheet's frames played once over its life, instead of at `frameFps`. */
  bool frameOverLife = false;
  /** How it's drawn over what's behind it: blended, or glowing. */
  BlendMode blend = BlendMode::Alpha;
  /**
   * Lit by the scene's light as matter is (the sun, the sky, lamps; shaded
   * like a surface facing up and toward the camera), rather than shown as its
   * own colour: for dust, sand and spray in a lit 3D world, which unlit would
   * glow at night. Off for light (sparks, embers).
   */
  bool lit = false;
  /**
   * Drawn stretched along its velocity, as Unity's stretched billboards: the
   * seconds of its motion its length grows by (a quad `size` across and
   * size + speed * stretch long, its speed as the camera sees it). For
   * tracers, rain, sparks thrown fast. 0: a plain billboard.
   */
  float stretch = 0.0f;
  /** What it does when it reaches the ground. */
  GroundBehavior ground = GroundBehavior::None;
  /** Seconds one that sticks lies on the ground. */
  float stickDuration = 0.0f;
  /**
   * The ground is its emitter's own plane (the emitter's height), not the
   * collision source's surface: for ground the source doesn't know (a 3D
   * world's fields, a trailer's load) and to skip its sweeps. Set the
   * emitter on that ground and its offset's z to the height it emits from.
   */
  bool landsOnPlane = false;
  /**
   * Each particle leaves a lasting mark where it lands (with a decal sink and
   * a collision source wired), as `decal` says.
   */
  bool leavesDecal = false;
  /** The mark it leaves, with `leavesDecal`. */
  DecalSpec decal;
  /** The most particles one burst or emitter of it has alive at once. */
  int maxParticles = 512;
};

/**
 * The texture an effect's particles are drawn with: its own, or its look's
 * built-in one when it names none.
 * @param effect the effect
 * @return the texture's id, as long-lived as the effect
 */
inline const std::string& particleTexture(const ParticleEffectDesc& effect)
{
  return effect.texture.empty() ? builtinShapeTexture(effect.look)
                                : effect.texture;
}

/**
 * The texture an effect's marks are drawn with: its own, or its look's
 * built-in one when it names none.
 * @param decal the effect's marks
 * @return the texture's id, as long-lived as the effect
 */
inline const std::string& decalTexture(const DecalSpec& decal)
{
  return decal.texture.empty() ? builtinShapeTexture(decal.look)
                               : decal.texture;
}

} // namespace sfs
