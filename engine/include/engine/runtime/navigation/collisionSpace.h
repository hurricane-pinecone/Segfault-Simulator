#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav
{

class ClearanceField;

/**
 * What a vehicle's boxes stand on: their span round the reference point,
 * from `back` to `front` along it and `half` out to either side.
 */
struct Span
{
  /** Metres along the vehicle to the span's back end. */
  float back = 0.0f;
  /** Metres along the vehicle to the span's front end. */
  float front = 0.0f;
  /** Metres out to either side. */
  float half = 0.0f;
};

/**
 * The span of a vehicle's boxes, all of them together, as a rig held rigid
 * tilts as one.
 * @param boxes the boxes, in the vehicle's frame
 * @return their span; all 0 with none
 */
Span spanOf(std::span<const Box3> boxes);

/** Where a vehicle's boxes really are, standing at a pose on the ground. */
struct Stance
{
  /** The reference point, on the ground under it. */
  glm::vec3 position{0.0f};
  /** Its yaw, pitch and roll together. */
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

/**
 * THE stance of a vehicle on uneven ground: at the ground under its
 * reference point, yawed to its heading and tilted as the ground under it
 * lies, pitched by the ground at its back and front ends and rolled by the
 * ground at its two sides. The planner's checks in CollisionSpace and a game's
 * live look-ahead stand the boxes by this one function, so a tall tool's top
 * on a slope is where the physics has it.
 * @param pose where it stands
 * @param span its boxes' span, from spanOf()
 * @param ground the ground's height at a point; empty for level ground at 0
 * @return its position and rotation
 */
Stance stanceOf(Pose2 pose,
                const Span& span,
                const std::function<float(glm::vec2)>& ground);

/**
 * Each collider's footprint on the ground as it stands, from one frozen
 * world: a box's outline yawed as it's turned, or the upright box round it
 * when tipped, and a sphere's or a capsule's circle, with its height band over
 * the ground under its middle and its body's id. THE one place a collider's
 * 2D outline is worked out: CollisionSpace::raster() and anything that traces
 * what's solid in 2D, such as a coverage planner's obstacle outlines or a
 * game's cells, take it from here, never from a copy of their own.
 * @param world the frozen world
 * @param layers the layers whose bodies count
 * @param ignore the ids of the bodies left out
 * @param ground the ground's height at a point; empty for 0 everywhere
 * @return one outline per shape of every body that counts
 */
std::vector<SolidOutline>
footprints(const CollisionWorld3D& world,
           uint32_t layers = ~0u,
           std::span<const uint64_t> ignore = {},
           const std::function<float(glm::vec2)>& ground = {});

/**
 * The navigation Space of engine colliders: one or more frozen
 * CollisionWorld3Ds, such as the scene's static snapshot from
 * PhysicsSystem3D::snapshot() and parked machines in another, queried with
 * the vehicle's boxes as exact Jolt shapes, so a plan touches exactly what
 * the physics would. Heights count: a box only meets what its bottom..top
 * reaches, so a raised blade clears a low rail. Safe from any thread.
 *
 * A broad phase goes first, the textbook distance-field test. Each world's
 * clearance says how far each point is at least from its nearest collider at
 * any height: a ClearanceField of Kind::Bound, made once per world and kept
 * while the world lives, or the colliders themselves for a world of a few. It
 * is looked up at each probe shape's middle, and a probe whose every shape's
 * circle, round the shape as it stands tilted, is clear of that by more than
 * a hair is clear of the world with no Jolt query. Only a pose near something
 * gets the exact check, so the answers are the exact check's by construction:
 * the bound is conservative, never a guess. clearance() reads each world's
 * Voronoi field, a ClearanceField of Kind::Room, of the colliders in the
 * asking boxes' height band only, as prepareClearance() makes it, and the room
 * a way keeps is priced from it.
 */
class CollisionSpace : public Space
{
public:
  /** How a CollisionSpace reads its worlds. */
  struct Options
  {
    /** Off: every fit and hit is asked of Jolt exactly, for tests. */
    bool broadPhase = true;
    /** The ground's height at a point; empty for 0 everywhere. */
    std::function<float(glm::vec2)> ground;
    /**
     * Names the ground: spaces over the same world with the same key share
     * the room's fields, whose heights are over the ground. Whoever hands a
     * space a new ground gives it a new key; 0 is level ground, or the one
     * ground a game ever gives.
     */
    uint64_t groundKey = 0;
    /** The ids of bodies left out, such as the agent's own parts. */
    std::vector<uint64_t> ignore;
    /** The collider layers that count. */
    uint32_t layers = ~0u;
    /**
     * Metres up: a collider whose bottom is above it is left out of raster().
     */
    float rasterHigh = 4.5f;
    /** Metres up: a collider whose top is below it is left out of raster(). */
    float rasterLow = 0.05f;
  };

  /**
   * A space over frozen worlds.
   * @param worlds the worlds, each kept alive while the space lives
   * @param options how they're read
   */
  CollisionSpace(std::vector<std::shared_ptr<const CollisionWorld3D>> worlds,
                 Options options);
  Rect bounds() const override { return m_bounds; }
  /**
   * Each world's Voronoi field's room in the band, together by nearerOf().
   * @param prepared the fields, from prepareClearance()
   * @param point where from
   * @return the distances
   */
  Clearance clearance(const void* prepared, glm::vec2 point) const override;
  bool fits(const void* prepared, Pose2 pose) const override;
  /**
   * Its colliders' footprints: sfs::nav::footprints() of every world, by its
   * layers, ignored ids and ground, worked out the first time they're asked
   * for, since its worlds never change.
   * @return the footprints, kept while the space lives
   */
  const std::vector<SolidOutline>& footprints() const;
  std::optional<Hit> hit(const void* prepared, Pose2 pose) const override;
  std::optional<Hit> hitExcept(const void* prepared,
                               Pose2 pose,
                               std::span<const uint64_t> ignore) const override;
  /**
   * Its footprints().
   * @return a copy of them
   */
  std::vector<SolidOutline> outlines() const override { return footprints(); }
  /**
   * Each world's body shapes the prepared shapes overlap, by Jolt's all-hits
   * overlap query after the broad phase; a part is the shape's index in its
   * body's CollisionWorld3D::Body::shapes. How deep is the boxes' ground-plane
   * depth in the shape's footprint, depthIn(), as a BoxSpace measures it, not
   * Jolt's own.
   * @param prepared the shapes, from prepare()
   * @param pose where they stand
   * @param ignore the ids of the bodies left out, besides its own
   * @param out the overlaps, added to
   */
  void overlaps(const void* prepared,
                Pose2 pose,
                std::span<const uint64_t> ignore,
                std::vector<Overlap>& out) const override;
  std::shared_ptr<const void> prepare(std::span<const Box3> boxes,
                                      float grow,
                                      float extend,
                                      float widen) const override;
  /**
   * Each world's Voronoi field of the colliders in the boxes' band, their
   * heights over the ground, made if it isn't yet and kept as the broad
   * phase's is.
   * @param boxes the boxes
   * @return the fields, for clearance()
   */
  std::shared_ptr<const void>
  prepareClearance(std::span<const Box3> boxes) const override;
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              float inflate,
              std::vector<uint8_t>& out) const override;

private:
  /** Where a shape's footprint is in footprints(), for outlineOf(). */
  struct FootAt
  {
    /** Its body's id. */
    uint64_t id = 0;
    /** Its index in footprints(). */
    uint32_t index = 0;
    /** Its index in its body's shapes. */
    uint32_t part = 0;
  };

  /**
   * Each world's clearance for the broad phase, made the first time it's
   * asked for. A static world's is kept and shared while it lives.
   * @return one field per world, in their order
   */
  const std::vector<std::shared_ptr<const ClearanceField>>& clearances() const;

  /**
   * The bodies a query leaves out: its own exclusions and the query's
   * together. The broad phase's field counts every solid but its own
   * exclusions, so clear by it is clear.
   * @param ignore the query's
   * @return both, in this thread's scratch while there are any of the
   *   query's, valid until its next query
   */
  std::span<const uint64_t> leftOut(std::span<const uint64_t> ignore) const;

  /**
   * A body shape's footprint, by a binary search of the footprints, made if
   * they aren't yet.
   * @param id its body's id
   * @param part its index in its body's shapes
   * @return its footprint, or null for one left out of footprints()
   */
  const SolidOutline* outlineOf(uint64_t id, uint32_t part) const;

  Rect m_bounds;
  mutable std::vector<std::shared_ptr<const ClearanceField>> m_clear;
  mutable std::atomic<bool> m_clearMade{false};
  mutable std::once_flag m_clearOnce;
  mutable std::vector<SolidOutline> m_foot;
  /** footprints()'s shapes sorted by id and part, for outlineOf(). */
  mutable std::vector<FootAt> m_footAt;
  mutable std::once_flag m_footOnce;
  Options m_options;
  std::vector<std::shared_ptr<const CollisionWorld3D>> m_worlds;
};

} // namespace sfs::nav
