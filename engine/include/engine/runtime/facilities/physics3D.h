#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/util/functionRef.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "engine/runtime/systems/overlapFilter3D.h"
#include "engine/runtime/systems/raycastHit3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace sfs
{

class PhysicsSystem3D;

namespace facility
{

/**
 * The scene's 3D physics, as game code uses it (`physics()` on a System,
 * Service, GameObject or Scene): raycasts, overlap queries and frozen
 * snapshots of the solids, a body's motion, and pushes. A value handle over the
 * scene's PhysicsSystem3D, valid for the step that got it: get it where it's
 * used, keep it in no member, and hand workers its snapshot() instead. In a
 * scene without physics its commands do nothing and its queries give empty
 * answers, with one warning a run (available() tells).
 */
class Physics3D
{
public:
  /**
   * A blast's push on a dynamic body (Unity's AddExplosionForce, as an
   * impulse): out from the blast's middle, through the body's centre of
   * mass, `strength` at the middle falling evenly to none at `radius`. Find
   * the bodies in reach with overlap().
   *
   *   // In a System (a Service changes only what its events hand it):
   *   const std::size_t near =
   *       physics().overlap(blast, at, glm::quat(1, 0, 0, 0), m_near);
   *
   *   for (std::size_t i = 0; i < near; ++i)
   *     physics().addExplosionImpulse(
   *         registry->getEntity(m_near[i]), 40.0f, at, 6.0f, 1.0f);
   *
   * @param entity the body's entity
   * @param strength the push at the blast's middle (mass * velocity change)
   * @param centre the blast's middle, in the world
   * @param radius how far it reaches; a body's centre of mass past it isn't
   *        pushed
   * @param upwards how far below the middle the push comes from, so it
   *        lifts what it throws (0: straight out)
   */
  void addExplosionImpulse(const Entity& entity,
                           float strength,
                           const glm::vec3& centre,
                           float radius,
                           float upwards = 0.0f) const;

  /**
   * A steady push on a dynamic body, for the next step (push every frame to
   * keep pushing).
   * @param entity the body's entity
   * @param force the push, in world units
   */
  void addForce(const Entity& entity, const glm::vec3& force) const;

  /**
   * A sudden push (mass * velocity change) on a dynamic body: a jump, a hit.
   * @param entity the body's entity
   * @param impulse the push, in world units
   */
  void addImpulse(const Entity& entity, const glm::vec3& impulse) const;

  /**
   * A sudden push on a dynamic body at a point (Unity's AddForceAtPosition
   * with an impulse): off its centre of mass, it spins the body as well (a
   * shot to a crate's corner).
   * @param entity the body's entity
   * @param impulse the push, in world units
   * @param point where it's pushed, in the world
   */
  void addImpulseAt(const Entity& entity,
                    const glm::vec3& impulse,
                    const glm::vec3& point) const;

  /**
   * A dynamic body's spin.
   * @param entity the body's entity
   * @return radians a second about each axis; zero for no dynamic body
   */
  glm::vec3 angularVelocity(const EntityView& entity) const;

  /** @return whether the scene has physics behind this facade */
  inline bool available() const { return m_physics != nullptr; }

  /** @return gravity, world units a second squared; zero without physics */
  glm::vec3 gravity() const;

  /**
   * Whether an entity has a physics body now.
   * @param entity the entity
   * @return true if it has one
   */
  bool hasBody(const EntityView& entity) const;

  /**
   * The physics of a registry's scene, as the accessors give it.
   * @param registry the registry (null: none)
   * @return its facade, absent when it has no PhysicsSystem3D
   */
  static Physics3D in(Registry* registry);

  /**
   * A one-off speed for a character (CharacterController3DComponent): a
   * jump, a throw (Unreal's LaunchCharacter). It's taken at its next move;
   * then gravity brings it down and what it hits stops it. A rigid body is
   * pushed with addImpulse() instead.
   * @param entity the character's entity
   * @param velocity the speed added, m/s (up, for a jump)
   */
  void launch(const Entity& entity, const glm::vec3& velocity) const;

  /**
   * The entities whose bodies overlap a shape at a pose, each once: what's
   * in the way of placing something there. Asks the live bodies (dynamic
   * ones too) as of the last physics update, on the main thread; touching
   * counts. Allocates nothing: the caller owns the buffer, and it stops
   * when it's full.
   * @param shape the shape: a box (full `size`), a sphere (`size.x` its
   *        radius) or an upright capsule (`size.x` radius, `size.y` total
   *        height), at its `offset` and `rotation` within the pose
   * @param position where the shape's origin is, in world space
   * @param rotation how the shape is turned (yawRotation() for a heading)
   * @param out where the entities go, read-only (as a raycast's hit)
   * @param filter which bodies count (default: every solid one)
   * @return how many it wrote to `out`; 0 without physics
   */
  std::size_t overlap(const CollisionShape3D& shape,
                      const glm::vec3& position,
                      const glm::quat& rotation,
                      std::span<EntityView> out,
                      const OverlapFilter3D& filter = {}) const;

  /**
   * Whether any body overlaps a shape at a pose: overlap() for a yes or no,
   * stopping at the first.
   * @param shape the shape, as overlap() takes it
   * @param position where the shape's origin is, in world space
   * @param rotation how the shape is turned
   * @param filter which bodies count (default: every solid one)
   * @return true if one does; false without physics
   */
  bool overlaps(const CollisionShape3D& shape,
                const glm::vec3& position,
                const glm::quat& rotation,
                const OverlapFilter3D& filter = {}) const;

  /**
   * The nearest body a ray hits, triggers ignored, as of the last physics
   * update.
   * @param ray the ray (cameras().screenRay() for the mouse)
   * @param maxDistance how far along the ray to look
   * @return the hit; none if it hits nothing
   */
  std::optional<RaycastHit3D> raycast(const Ray& ray,
                                      float maxDistance = 1000.0f) const;

  /**
   * Every body a ray hits, triggers ignored, each once where the ray first
   * meets it, nearest first, as of the last physics update (a shot that goes
   * through what it hits).
   * @param ray the ray
   * @param out where the hits go, read-only: the nearest out.size() of them
   * @param maxDistance how far along the ray to look
   * @return how many hits were written; 0 without physics
   */
  std::size_t raycastAll(const Ray& ray,
                         std::span<RaycastHit3D> out,
                         float maxDistance = 1000.0f) const;

  /**
   * Goes up whenever a body is added, removed or rebuilt, or a static one is
   * moved: a snapshot() is current while it hasn't changed.
   * @return the revision; 0 without physics
   */
  uint64_t revision() const;

  /**
   * Sets the scene's gravity (default (0, 0, -STANDARD_GRAVITY)).
   * @param gravity world units a second squared
   */
  void setGravity(const glm::vec3& gravity) const;

  /**
   * A frozen copy, as snapshot(), of the bodies of the entities `include`
   * accepts.
   * @param include which entities' bodies to copy, each read-only, asked once
   *   a body
   * @return the copy; null without physics
   */
  /**
   * Whether a dynamic body is asleep (Unity's IsSleeping): it's been still
   * for a moment, so physics stopped moving it until something touches or
   * pushes it. What's come to rest: a body that's fallen, a crate that's
   * landed.
   * @param entity the body's entity
   * @return true while it sleeps; false while it moves, and for no dynamic
   *         body
   */
  bool sleeping(const EntityView& entity) const;

  /**
   * A frozen copy of the solid bodies that aren't dynamic, as of the last
   * update, for queries on any thread (a planner trying shapes at many
   * poses). It outlives the physics: hand it to workers.
   * @return the copy; null without physics
   */
  std::shared_ptr<const CollisionWorld3D> snapshot() const;

  std::shared_ptr<const CollisionWorld3D>
  snapshot(FunctionRef<bool(const EntityView&)> include) const;

  /**
   * Goes up whenever a body a snapshot() holds, a solid one that isn't
   * dynamic, is added, removed or rebuilt, or a static one moves: never for a
   * dynamic body or a trigger. A snapshot is current while it hasn't changed,
   * as with revision(), but what's built from snapshots alone isn't built
   * again for the bodies they leave out.
   * @return the revision; 0 without physics
   */
  uint64_t staticRevision() const;

  /**
   * A dynamic body's motion.
   * @param entity the body's entity
   * @return world units a second; zero for no dynamic body
   */
  glm::vec3 velocity(const EntityView& entity) const;

  /**
   * Earth's standard gravity, m/s^2: what a scene's gravity pulls with, down
   * -Z, until it's set.
   */
  static constexpr float STANDARD_GRAVITY = 9.81f;

private:
  inline explicit Physics3D(PhysicsSystem3D* physics) : m_physics(physics) {}

  // The physics; null (and warned about once) when the scene has none.
  PhysicsSystem3D* backend() const;

  PhysicsSystem3D* m_physics = nullptr;
};

} // namespace facility

inline facility::Physics3D System::physics() const
{
  return facility::Physics3D::in(registry);
}

inline facility::Physics3D Service::physics() const
{
  return facility::Physics3D::in(m_registry);
}

inline facility::Physics3D GameObject::physics() const
{
  return m_scene ? m_scene->physics() : facility::Physics3D::in(nullptr);
}

inline facility::Physics3D Scene::physics()
{
  return facility::Physics3D::in(&m_registry);
}

} // namespace sfs
