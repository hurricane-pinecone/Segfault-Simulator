#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <vector>

/**
 * The built-in search's motion primitives (hybridAStar.cpp): the short CC
 * turns and straights it grows each pose by, laid out once per search in
 * their own frame. Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

class Motions;
class Steering;

/**
 * The shape of the search's turn primitive at a steering level: the clothoids
 * in and out, and an arc making the whole about two metres long. The
 * heading map's moves turn at its rate, so they come from here too.
 */
struct TurnPrimitive
{
  /** Metres of the arc between the clothoids; 0 when they're long enough. */
  float arc = 0.0f;
  /** Radians the whole turns through. */
  float deflection = 0.0f;
  /** Metres of the whole: both clothoids and the arc. */
  float length = 0.0f;
};

/**
 * One motion primitive: a few metres of a CC turn or a straight, in a gear,
 * with its samples worked out once in its own frame, from the origin facing
 * +X. Growing a node then turns and moves them, with one sine and cosine per
 * node and none per sample, instead of integrating the turn again. A
 * trailer's angle depends on the node's, so it's followed as the node grows,
 * by THE motion model (TrailerAlong).
 */
struct Primitive
{
  /** A sample of the primitive, in its own frame. */
  struct Sample
  {
    /** Signed metres of the step to it, less than 0 backing. */
    float ds = 0.0f;
    /** Where it is. */
    glm::vec2 p{0.0f};
    /** The heading there. */
    float turn = 0.0f;
  };

  /** The bend each segment is looked over with. */
  std::vector<float> bend;
  /** The seconds each sample's step takes on ground of factor 1. */
  std::vector<float> dts;
  /** Each segment's last sample + 1. */
  std::vector<std::size_t> ends;
  /** The gear it drives in, its first segment's. */
  int gear = 1;
  /** Its first segment of any length; segs.size() for none. */
  std::size_t lead = 0;
  /** The metres of each sample's step. */
  std::vector<float> lengths;
  /** Its samples, in its own frame, along every segment in turn. */
  std::vector<Sample> samples;
  /** Its segments, from the origin facing +X. */
  std::vector<Segment> segs;
};

/**
 * The search's motions from a pose: a straight and turns at the two tightest
 * curvature levels either way, in each gear it may drive, tabulated at
 * Tunables::checkStep. The list's primitives keep their buffers' room, so a
 * search laying them again allocates nothing.
 * @param rig the vehicle
 * @param out given the primitives, in place of what it held
 */
void primitivesInto(const Motions& rig, std::vector<Primitive>& out);

/**
 * The turn primitive's shape at a steering level.
 * @param steering the level
 * @return its arc, deflection and length
 */
TurnPrimitive turnPrimitive(const Steering& steering);

} // namespace sfs::nav::vehicle
