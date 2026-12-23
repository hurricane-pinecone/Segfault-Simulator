#pragma once

#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// The exact geometry navigation judges contact by: oriented boxes against the
// world's shapes (Shape) in 3D, by the separating-axis test (Gottschalk, Lin
// and Manocha, OBBTree, 1996) and exact closest distances, and a box's
// footprint against a circle on the ground. These are the leaf tests every
// check of whether something touches shares; none of them reads a physics
// engine. Contact alone is not an overlap: shapes that only meet, with
// nothing between them, are apart.
//
// Over them, THE check of a body's boxes against a costmap and its overlay:
// a broad phase that reads the costmap's distance field (one read at the
// middle of the circle round the body, Nav2 Smac's circumscribed early-out,
// then one at each disc of its cover, Ziegler and Stiller's disc cover), and
// for the boxes whose discs come near something, the exact 3D test of each
// box, stood at the ground's tilt, against the shapes there.
namespace sfs::nav
{

/** An oriented box in the world: its middle, unit axes and half sizes. */
struct Obb
{
  /** Its unit axes, as the matrix's columns. */
  glm::mat3 axes{1.0f};
  /** Its middle. */
  glm::vec3 centre{0.0f};
  /** Its half sizes along its axes, none below 0. */
  glm::vec3 half{0.5f};
};

/**
 * How far a point is from a box.
 * @param box the box
 * @param point the point
 * @return metres; 0 on or in it
 */
float distanceTo(const Obb& box, glm::vec3 point);

/**
 * How far a segment comes to a box, exactly: the least of the piecewise
 * quadratic its squared distance is along it.
 * @param box the box
 * @param a the segment's start
 * @param b its end
 * @return metres; 0 when it meets the box
 */
float distanceTo(const Obb& box, glm::vec3 a, glm::vec3 b);

/**
 * How far a shape reaches up and down from its centre: half its height, as
 * it's turned.
 * @param shape the shape
 * @return metres
 */
float heightReach(const Shape& shape);

/**
 * A vehicle's box standing on level ground at a pose, grown along the ground
 * by `grow` at its ends and sides; its heights stay
 * as they are.
 * @param box the box, in the vehicle's frame
 * @param pose where the vehicle's reference point stands
 * @param grow metres added at each end and side
 * @return the box in the world
 */
Obb obbOf(const Box3& box, Pose2 pose, float grow);

/**
 * The box of a shape: a box shape's own, and for a sphere or a capsule the
 * box round it in its own axes.
 * @param shape the shape
 * @return the box
 */
Obb obbOf(const Shape& shape);

/**
 * How far two boxes overlap, by the separating-axis test on their 15 axes:
 * each box's three face normals and the nine cross products of their edges.
 * Axes from edges within about a hundredth of a degree of parallel are left
 * to the face normals, which can only make the answer err towards an overlap.
 * @param a one box
 * @param b the other
 * @return the least overlap along any of the axes, the least distance that
 *   would part them; none when they're apart or only meet
 */
std::optional<float> overlapDepth(const Obb& a, const Obb& b);

/**
 * How far a box and a sphere overlap.
 * @param box the box
 * @param centre the sphere's centre
 * @param radius its radius
 * @return the radius less the centre's distance from the box, at most the
 *   radius; none when they're apart or only meet
 */
std::optional<float>
overlapDepth(const Obb& box, glm::vec3 centre, float radius);

/**
 * How far a box and a capsule overlap.
 * @param box the box
 * @param a one end of the capsule's middle line
 * @param b its other end
 * @param radius its radius
 * @return the radius less the middle line's distance from the box, at most
 *   the radius; none when they're apart or only meet
 */
std::optional<float>
overlapDepth(const Obb& box, glm::vec3 a, glm::vec3 b, float radius);

/**
 * How far a box and a shape of any kind overlap: the box, sphere or capsule
 * test its kind takes.
 * @param box the box
 * @param shape the shape
 * @return that test's depth; none when they're apart or only meet
 */
std::optional<float> overlapDepth(const Obb& box, const Shape& shape);

/**
 * How far a footprint on the ground and a circle overlap.
 * @param box the footprint
 * @param centre the circle's centre
 * @param radius its radius
 * @return the radius less the centre's distance from the footprint, at most
 *   the radius; none when they're apart or only meet
 */
std::optional<float>
overlapDepth(const Footprint& box, glm::vec2 centre, float radius);

/** One disc of a body's cover, in the body's own frame. */
struct CoverDisc
{
  /** Its middle, along and to the left of the reference point. */
  glm::vec2 centre{0.0f};
  /** Which of the body's boxes it covers. */
  uint32_t box = 0;
  /** Its radius, metres. */
  float radius = 0.0f;
};

/**
 * Boxes prepared once for THE check: grown a little along the ground, each
 * covered by discs along its middle line whose sides sag at most
 * COVER_SAG inside the box's sides, and the circle round them all.
 */
struct CheckBody
{
  /** The boxes, in the body's frame, grown at ends and sides. */
  std::vector<Box3> boxes;
  /** The middle of the circle round every disc, in the body's frame. */
  glm::vec2 coverCentre{0.0f};
  /** That circle's radius: every disc is inside it. */
  float coverRadius = 0.0f;
  /** The discs, box by box. */
  std::vector<CoverDisc> discs;
  /** The most metres any of its boxes' points is above or below the ground. */
  float height = 0.0f;
  /**
   * The most metres any point of its grown boxes is from the reference
   * point along the ground: how fast its fastest point moves when it turns.
   */
  float reach = 0.0f;
  /**
   * What it stands on, which the ground tilts it by (stanceOf()): the ungrown
   * boxes' bounds, or for a vehicle where its wheels stand.
   */
  BoxBounds span;
  /** Metres above the ground to its highest box's top. */
  float top = 0.0f;
};

/** Metres a cover disc's side may sag inside its box's side, at most. */
inline constexpr float COVER_SAG = 0.02f;

/** What a check is against, and the solids it lets off. */
struct Obstacles
{
  /** The entities whose shapes are left out (Shape::entity). */
  std::span<const uint64_t> ignore;
  /** The costmap; null for none. */
  const CostmapSnapshot* map = nullptr;
  /** The standing agents on top of it; null for none. */
  const Overlay* overlay = nullptr;
};

/**
 * Boxes prepared for THE check.
 * @param boxes the boxes, in the body's frame
 * @param grow metres added at their ends and sides: CONTACT_TOLERANCE for a
 * vehicle's own
 * @return the body
 */
CheckBody checkBodyOf(std::span<const Box3> boxes, float grow);

/**
 * A lower bound on how far the body standing at a pose is from anything solid,
 * by the broad phase alone: the least over its discs of the costmap's
 * clearance (and, for a body taller than an overhead shape's underside, the
 * overhead layer's) and the overlay's exact distance, less the disc's radius,
 * `lean` and `swell`. Shapes `ignore` names are counted all the same.
 * @param body the body
 * @param pose where it stands
 * @param lean metres its points may stand off their place on level ground,
 *   leanOf() its stance
 * @param swell metres each box is grown by besides, as a motion's sweep grows
 * it
 * @param obstacles what it's checked against
 * @return metres; 0 or less where only the exact test can say
 */
float broadClearance(const CheckBody& body,
                     Pose2 pose,
                     float lean,
                     float swell,
                     const Obstacles& obstacles);

/**
 * The broad phase of THE check: the circumscribed early-out, then the disc
 * cover.
 * @param body the body
 * @param pose where it stands
 * @param lean metres its points may stand off their place on level ground
 * @param swell metres each box is grown by besides
 * @param obstacles what it's checked against
 * @return bit i for each box i whose discs come near something, every bit
 *   past the 64th set when any of those does; 0 when the body is clear
 */
uint64_t nearBoxes(const CheckBody& body,
                   Pose2 pose,
                   float lean,
                   float swell,
                   const Obstacles& obstacles);

/**
 * The narrow phase of THE check: each box `boxes` names, stood at a stance and
 * grown by `swell` along and to the sides, against every shape of the costmap
 * and the overlay its footprint meets, but those `ignore` names, by the exact
 * test of their kinds. Shapes are tried in index order, the costmap's then
 * the overlay's.
 * @param body the body
 * @param boxes which boxes, from nearBoxes()
 * @param stance where the body stands, stanceOf() its pose
 * @param swell metres added along (x) and to the sides (y) of each box
 * @param obstacles what it's checked against
 * @return the first shape touched; nothing when none is
 */
std::optional<Hit> exactHit(const CheckBody& body,
                            uint64_t boxes,
                            const Stance& stance,
                            glm::vec2 swell,
                            const Obstacles& obstacles);

/**
 * Every shape the boxes `boxes` names overlap, as exactHit() tests them, each
 * once at its deepest over the boxes.
 * @param body the body
 * @param boxes which boxes, from nearBoxes()
 * @param stance where the body stands
 * @param swell metres added along (x) and to the sides (y) of each box
 * @param obstacles what it's checked against
 * @param out the overlaps, added to; a shape already in it is kept once, at
 *   the deeper of the two
 */
void exactOverlaps(const CheckBody& body,
                   uint64_t boxes,
                   const Stance& stance,
                   glm::vec2 swell,
                   const Obstacles& obstacles,
                   std::vector<Overlap>& out);

/**
 * THE check of a body standing at a pose: the broad phase, then the exact
 * test of the boxes near something, stood at the ground's tilt. Counted into
 * this thread's checkStats().
 * @param body the body
 * @param pose where it stands
 * @param ground the ground it stands on; null for level ground at 0
 * @param swell metres added along (x) and to the sides (y) of each box, as a
 *   motion's sweep grows it; 0 for the body standing still
 * @param obstacles what it's checked against
 * @return the first shape touched; nothing when it stands clear
 */
std::optional<Hit> hitAt(const CheckBody& body,
                         Pose2 pose,
                         const Ground* ground,
                         glm::vec2 swell,
                         const Obstacles& obstacles);

/**
 * How far the ground's tilt can move a body's points along the ground from
 * where they'd stand on level ground: for a tilt t, its height times sin t
 * and its reach times 1 - cos t.
 * @param body the body
 * @param stance how it stands
 * @return metres
 */
float leanOf(const CheckBody& body, const Stance& stance);

/**
 * A box, as a check grows it, stood at a stance: its middle placed by the
 * stance's rotation from the reference point on the ground, grown along by
 * `swell.x` at each end and to the sides by `swell.y`.
 * @param box the box, in the body's frame
 * @param stance where the body stands
 * @param swell metres added along (x) and to the sides (y)
 * @return the box in the world
 */
Obb obbOf(const Box3& box, const Stance& stance, glm::vec2 swell);

/**
 * The brute-force oracle a check is held to: every box at a pose, grown by
 * `grow` along the ground and stood at the ground's tilt, against every shape,
 * by the exact test alone, with no broad phase and no index.
 * @param boxes the boxes, in the body's frame
 * @param grow metres added at their ends and sides
 * @param pose where the body stands
 * @param ground the ground; null for level ground at 0
 * @param shapes every shape there is
 * @param ignore the entities whose shapes are left out
 * @return the first shape in `shapes` touched; nothing when none is
 */
std::optional<Hit> oracleHit(std::span<const Box3> boxes,
                             float grow,
                             Pose2 pose,
                             const Ground* ground,
                             std::span<const Shape> shapes,
                             std::span<const uint64_t> ignore = {});

/**
 * The point of a shape nearest a point, on the ground: where a check says a
 * body touched it.
 * @param shape the shape
 * @param point the point, such as a box's middle
 * @return the nearest point's place on the ground
 */
glm::vec2 nearestOn(const Shape& shape, glm::vec3 point);

} // namespace sfs::nav
