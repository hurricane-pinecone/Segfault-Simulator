#pragma once

#include "engine/core/math/angles.h"
#include "engine/core/math/vectors.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>
#include <vector>

/**
 * sfs::nav: navigation for AI agents, run by NavigationSystem for each
 * NavAgentComponent. This folder holds what every agent kind shares: the
 * world it plans in, its Space and CostLayer, the search interface and its
 * registry, plan states, Traffic and the coarse graph. Each kind's own
 * planning lives in its folder, vehicle/ now and walker/ later, and depends
 * on this, never the other way round.
 *
 * Frames: the ground is the XY plane, Z up; a heading is radians about +Z,
 * 0 facing +X.
 */
namespace sfs::nav
{

/**
 * Metres every collision check adds round exact boxes, for rounding only: so
 * one standing flush against something is always told the same. It's no
 * margin to drive by: anything fits through a gap wider than itself by a
 * little over twice this.
 */
inline constexpr float CONTACT_TOLERANCE = 0.001f;

/** A time or distance never reached: no stop, no end. */
constexpr float FOREVER = std::numeric_limits<float>::infinity();
/** How many points groundSamples() judges a box by. */
constexpr std::size_t GROUND_SAMPLES = 9;

using math::PI;
using math::TWO_PI;

/**
 * One of an agent's boxes, in its reference point's frame: from `back` to
 * `front` along it, `back` being the lesser, `half` either side of a middle
 * line `shift` to its left, from `bottom` to `top` above the ground.
 */
struct Box3
{
  bool operator==(const Box3&) const = default;

  /** Metres along the agent to the box's back end. */
  float back = -1.0f;
  /** Metres above the ground to the box's underside. */
  float bottom = 0.0f;
  /** Metres along the agent to the box's front end. */
  float front = 1.0f;
  /** Metres from its middle line to either side. */
  float half = 1.0f;
  /** Metres its middle line is to the agent's left. */
  float shift = 0.0f;
  /** Metres above the ground to the box's top. */
  float top = 2.0f;
};

/**
 * The extent of a set of boxes together, in their frame: from the least `back`
 * to the most `front` along it, `half` out to either side of its middle line
 * (the widest box's shift and half), and from the lowest `bottom` to the
 * highest `top`.
 */
struct BoxBounds
{
  /** Metres along to the hindmost box's back end. */
  float back = 0.0f;
  /** Metres above the ground to the lowest box's underside. */
  float bottom = 0.0f;
  /** Metres along to the foremost box's front end. */
  float front = 0.0f;
  /** Metres out to either side of the middle line, the boxes' shifts taken in.
   */
  float half = 0.0f;
  /** Metres above the ground to the highest box's top. */
  float top = 0.0f;
};

/** An upright box on the ground in 2D: its middle, half sizes and heading. */
struct Footprint
{
  /** Its middle. */
  glm::vec2 centre{0.0f};
  /** Half its length along its heading in x, and half its width in y. */
  glm::vec2 half{0.5f};
  /** Radians its length points along. */
  float heading = 0.0f;
};

/** A heading's directions on the ground: ahead, and to its left. */
struct Frame2
{
  /** The unit direction it faces. */
  glm::vec2 forward{1.0f, 0.0f};
  /** The unit direction a quarter turn to its left. */
  glm::vec2 left{0.0f, 1.0f};
};

/**
 * Where an agent's reference point is and which way it faces. Its fields keep
 * the order of a position then its heading, as every positional use of it
 * reads.
 */
struct Pose2
{
  bool operator==(const Pose2&) const = default;

  /** The reference point on the ground. */
  glm::vec2 position{0.0f};
  /** Radians about +Z, 0 facing +X. */
  float heading = 0.0f;
};

/**
 * An axis-aligned rectangle of ground. Its corners keep the order low then
 * high, as every positional use of it reads.
 */
struct Rect
{
  /**
   * Whether a point is inside it or on its edge.
   * @param p the point
   * @return true inside or on the edge
   */
  bool contains(glm::vec2 p) const
  {
    return p.x >= lo.x && p.y >= lo.y && p.x <= hi.x && p.y <= hi.y;
  }

  bool operator==(const Rect&) const = default;

  /** Its lowest corner, least x and least y. */
  glm::vec2 lo{0.0f};
  /** Its highest corner, most x and most y. */
  glm::vec2 hi{0.0f};
};

/**
 * The extent of boxes together, as one body held rigid takes up room.
 * @param boxes the boxes, in one frame
 * @return their bounds; all 0 with none
 */
BoxBounds boundsOf(std::span<const Box3> boxes);

/**
 * The bounds of footprints together: their corners' least and most x and y.
 * @param boxes the footprints
 * @return their bounds; an empty rect, its lo above its hi, with none
 */
Rect boundsOf(std::span<const Footprint> boxes);

/**
 * A footprint's corners, in turn round it: front left, back left, back right
 * and front right.
 * @param f the footprint
 * @return its corners
 */
std::array<glm::vec2, 4> cornersOf(const Footprint& f);

/**
 * Metres along a polyline at each of its points, from its first.
 * @param points the polyline
 * @return one distance a point, the first 0; empty for no points
 */
std::vector<float> cumulativeLength(std::span<const glm::vec2> points);

/**
 * Whether bodies with these bounds, from boundsOf(), could come within
 * `margin` of each other by footprintsMeet(): its broad phase. Never false
 * when footprintsMeet() would be true.
 * @param a one body's bounds
 * @param b the other's
 * @param margin metres they keep apart
 * @return false when they can't come that close
 */
bool footprintBoundsNear(const Rect& a, const Rect& b, float margin = 0.0f);

/**
 * THE placement of a box on the ground: where one of an agent's boxes stands
 * when its frame is at a pose, for traffic, spaces and debug views alike.
 * @param box the box, in the frame's own axes
 * @param pose where the frame is
 * @return its footprint
 */
Footprint footprintOf(const Box3& box, Pose2 pose);

/**
 * Whether two footprints come within `margin` of each other, the same either
 * way round: overlapDepth() of the two, each grown by half the margin.
 * @param a one footprint
 * @param b the other
 * @param margin metres they keep apart
 * @return true when they come that close
 */
bool footprintsMeet(const Footprint& a,
                    const Footprint& b,
                    float margin = 0.0f);

/**
 * Whether any of `a` comes within `margin` of any of `b`.
 * @param a one body's footprints
 * @param b the other's
 * @param margin metres they keep apart
 * @return true when they come that close
 */
bool footprintsMeet(std::span<const Footprint> a,
                    std::span<const Footprint> b,
                    float margin = 0.0f);

/**
 * footprintsMeet() with each body's bounds, from boundsOf(), as its broad
 * phase: bodies whose bounds are too far apart aren't tested box by box. The
 * answer is the same as without them.
 * @param aBounds the bounds of `a`
 * @param a one body's footprints
 * @param bBounds the bounds of `b`
 * @param b the other's
 * @param margin metres they keep apart
 * @return true when they come that close
 */
bool footprintsMeet(const Rect& aBounds,
                    std::span<const Footprint> a,
                    const Rect& bBounds,
                    std::span<const Footprint> b,
                    float margin = 0.0f);

/**
 * A heading's directions on the ground.
 * @param heading radians about +Z, 0 facing +X
 * @return its forward and left unit directions
 */
Frame2 frameOf(float heading);

/**
 * THE points a box is judged by over the ground's cells (a cost layer's
 * CostCells): three along it, at its front, middle and back, by three across
 * it, at its right side, middle line and left side.
 * @param box the box, round its agent's reference point
 * @return the points in the agent's frame, front first, each row right to
 * left
 */
std::array<glm::vec2, GROUND_SAMPLES> groundSamples(const Box3& box);

/**
 * groundSamples() of a box standing at a pose.
 * @param box the box, round its agent's reference point
 * @param pose where the reference point stands
 * @return the points in the world
 */
std::array<glm::vec2, GROUND_SAMPLES> groundSamples(const Box3& box,
                                                    Pose2 pose);

/**
 * THE measure of a mounted part's box as planned, one function for an
 * agent's boxes, Traffic's and a game's own planners alike: the box lo..hi of
 * a collider whose frame is `inAgent` in the agent's own frame, bounded there
 * exactly where it's held. The agent's frame is level, its origin the
 * reference point, x along it and heights up from that origin. It is the
 * box's true size: no tilt is ever baked in, as stanceOf() puts the ground's
 * tilt on per checked pose.
 * @param inAgent the collider's frame in the agent's
 * @param lo the collider's low corner, in its own frame
 * @param hi its high corner
 * @param sink how far the ground may let the agent down (metres): its bottom's
 *   that much lower
 * @return the box, its bottom never below 0
 */
Box3 mountedBox(const glm::mat4& inAgent,
                const glm::vec3& lo,
                const glm::vec3& hi,
                float sink = 0.0f);

/**
 * How far two footprints overlap, by the separating axis test on their four
 * edge directions: THE one oriented-box test, for traffic and spaces alike.
 * @param a one footprint
 * @param b the other
 * @return the least overlap along any of the axes, the least distance that
 *   would part them; none when they're apart
 */
std::optional<float> overlapDepth(const Footprint& a, const Footprint& b);

/**
 * overlapDepth() of two footprints whose frames are known: the same answer,
 * for a check that places one footprint once against many.
 * @param a one footprint
 * @param fa its frame, frameOf() its heading
 * @param b the other
 * @param fb its frame, frameOf() its heading
 * @return the least overlap along any of the axes; none when they're apart
 */
std::optional<float> overlapDepth(const Footprint& a,
                                  const Frame2& fa,
                                  const Footprint& b,
                                  const Frame2& fb);

/**
 * The point a distance along a polyline, clamped to its ends.
 * @param points the polyline, two points or more
 * @param along its points' distances along it, cumulativeLength()'s
 * @param at metres along it
 * @return the point there
 */
glm::vec2 pointAlong(std::span<const glm::vec2> points,
                     std::span<const float> along,
                     float at);

/**
 * Where a point projects onto a segment, as a share of the way along it.
 * @param p the point
 * @param a the segment's start
 * @param b its end
 * @return 0 at a to 1 at b, clamped; 0 for a segment of no length
 */
float projectOnSegment(glm::vec2 p, glm::vec2 a, glm::vec2 b);

/**
 * Whether two rects come within `gap` of each other on both axes: a broad
 * phase before an exact test. An empty rect is near nothing.
 * @param a one rect
 * @param b the other
 * @param gap metres apart they may be
 * @return true when they're that close
 */
bool rectsNear(const Rect& a, const Rect& b, float gap);

/**
 * A world point in a pose's frame, on the ground.
 * @param pose the frame: its origin and heading
 * @param world the point in the world
 * @return the point, x ahead and y to the left
 */
glm::vec2 toLocal(Pose2 pose, glm::vec2 world);

/**
 * A point in a pose's frame, on the ground, in the world.
 * @param pose the frame: its origin and heading
 * @param local the point, x ahead and y to the left
 * @return the point in the world
 */
glm::vec2 toWorld(Pose2 pose, glm::vec2 local);

/**
 * A point in a frame, on the ground, in the world: toWorld(Pose2, glm::vec2)
 * with the frame worked out once, for a loop placing many points.
 * @param origin the frame's origin in the world
 * @param frame its directions
 * @param local the point, x ahead and y to the left
 * @return the point in the world
 */
inline glm::vec2 toWorld(glm::vec2 origin, const Frame2& frame, glm::vec2 local)
{
  return origin + frame.forward * local.x + frame.left * local.y;
}

} // namespace sfs::nav
