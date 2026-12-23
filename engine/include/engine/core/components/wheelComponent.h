#pragma once

#include "engine/core/ground/groundGrid.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <optional>

namespace sfs
{

/**
 * A wheel, on the node that turns: below a vehicle (VehicleComponent) or
 * anything else that rolls. Its axle is the node's own, wherever the model
 * points it, and its vehicle faces its own +X.
 *
 * WheelSystem finds the ground under it, ruts and packs the ground with the
 * load on it, and measures its vehicle's wheelbase from it. A game gives the
 * load of a vehicle it moves itself; a dynamic body's suspension finds its
 * own. A game with more to say of a wheel derives its own from this one.
 */
struct [[sfs::component]] WheelComponent
{
  /** How a wheel is sprung, when physics moves its vehicle. */
  struct [[sfs::reflect]] Suspension
  {
    /** How it's damped: 1 settles without bouncing. */
    [[sfs::range(0, 2)]] float damping = 0.6f;
    /** How far it sits compressed under its own share of the vehicle, m. */
    [[sfs::range(0.005, 0.5)]] float sag = 0.08f;
    /** How far it moves up from where it hangs, metres. */
    [[sfs::range(0.01, 1)]] float travel = 0.2f;
  };

  /** Where a sprung wheel's node was placed, to move and turn it from. */
  struct Placing
  {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  };

  /**
   * How long its contact with the ground is along the way it rolls, metres;
   * 0: 0.7 of its radius.
   */
  [[sfs::range(0, 3)]] float contactLength = 0.0f;
  /** Whether the engine turns it. */
  bool driven = false;
  /** Its tyre's grip on the ground, when physics moves its vehicle. */
  [[sfs::range(0, 2)]] float grip = 0.9f;
  /** What it found under it as of the last step. */
  [[sfs::hide]] GroundContact ground;
  /** The weight on it, kilograms: the game's, or its suspension's. */
  [[sfs::hide]] float load = 0.0f;
  /** Where its node was placed; none until its suspension first runs. */
  [[sfs::hide]] std::optional<Placing> placed;
  /** Its radius, metres; 0: measured from its mesh. */
  [[sfs::range(0, 5)]] float radius = 0.0f;
  /** Whether it steers its vehicle. */
  bool steered = false;
  /** How it's sprung, when physics moves its vehicle. */
  Suspension suspension;
  /** Where it has pressed the ground up to. */
  [[sfs::hide]] GroundTrack track;
  /** How far its suspension has turned it, radians, forward positive. */
  [[sfs::hide]] float turned = 0.0f;
  /** Its width, metres; 0: measured from its mesh. */
  [[sfs::range(0, 5)]] float width = 0.0f;
};

} // namespace sfs
