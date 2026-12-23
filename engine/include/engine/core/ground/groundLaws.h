#pragma once

#include "engine/core/ground/groundMaterial.h"

namespace sfs
{

/** What a cell of ground is like now. */
struct GroundState
{
  /** 0 loose to 1 fully packed. */
  float density = 0.35f;
  /** How deep it's pressed in (metres, 0 flat). */
  float rut = 0.0f;
  /** 0 dry to 1 waterlogged. */
  float wetness = 0.0f;
};

/**
 * How ground gives under a load: the one place it's worked out, for wheels,
 * feet and everything else that presses it. Pure functions of a material and
 * a cell's state.
 */
namespace ground
{

/**
 * How soft ground is: wetter and looser is softer.
 * @param material the kind of ground
 * @param state its state
 * @return 0 (nothing marks it) to 1 (its softest)
 */
float softness(const GroundMaterial& material, const GroundState& state);

/**
 * How muddy ground is.
 * @param material the kind of ground
 * @param state its state
 * @return 0 (none: drier than muddyAbove) to 1
 */
float mud(const GroundMaterial& material, const GroundState& state);

/**
 * How far a pressure sinks into the material at its softest, before mud: the
 * part of a sink that doesn't depend on a cell's state.
 * @param material the kind of ground
 * @param pressure the pressure (kPa)
 * @return metres, at most the material's maxSink
 */
float softestSink(const GroundMaterial& material, float pressure);

/**
 * How far a pressure sinks into untouched ground.
 * @param material the kind of ground
 * @param state its state (its rut isn't used)
 * @param softest softestSink() for the pressure
 * @return metres, at most the material's maxSink
 */
float sink(const GroundMaterial& material,
           const GroundState& state,
           float softest);

/**
 * How far below the unpressed surface something rests: its sink on fresh
 * ground; in a rut deeper than that, the rut's floor and, on wet ground, a
 * little more with each pass, less the deeper the rut already is.
 * @param material the kind of ground
 * @param state its state
 * @param softest softestSink() for the pressure
 * @return metres, at most the material's maxSink or the rut's own depth
 */
float restDepth(const GroundMaterial& material,
                const GroundState& state,
                float softest);

/**
 * The density one pass leaves: it closes a share of what's left to fully
 * packed, more under more pressure and in wetter ground.
 * @param material the kind of ground
 * @param state its state before the pass
 * @param softest softestSink() for the pressure
 * @return its density after
 */
float packed(const GroundMaterial& material,
             const GroundState& state,
             float softest);

/**
 * How readily water stands on ground.
 * @param material the kind of ground
 * @param state its state
 * @return 0 (it drains away) to 1 (it ponds at once)
 */
float ponding(const GroundMaterial& material, const GroundState& state);

} // namespace ground

} // namespace sfs
