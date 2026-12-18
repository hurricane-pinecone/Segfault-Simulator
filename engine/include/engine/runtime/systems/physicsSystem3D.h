#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/util/functionRef.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "engine/runtime/systems/contactEvents3D.h"
#include "engine/runtime/systems/overlapFilter3D.h"
#include "engine/runtime/systems/raycastHit3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sfs
{

class Scene;

/**
 * 3D physics for a Z-up world (built on Jolt Physics). Every entity with a
 * TransformComponent and a collider (box, sphere or capsule) is a body:
 * static on its own, dynamic or kinematic with a RigidBody3DComponent.
 *
 * Each update it picks up bodies that were added, removed or changed, steps
 * the simulation at a fixed 60 steps a second, and writes dynamic bodies'
 * positions and rotations back into their transforms (parents included, so a
 * dynamic body may be a child). Moving a body's transform from code teleports
 * it; for a kinematic body it's a move that pushes what's in the way.
 *
 * A scene with no dynamic bodies has nothing to simulate, only contacts to
 * find: it steps only when a body moved, appeared or went, in steps short
 * enough that no moving body passes anything unnoticed, so its cost doesn't
 * grow with the game's speed. Bodies are checked against their components
 * every update (a compare each); the scene is searched for new ones only when
 * an entity gains or loses a collider or rigid body.
 *
 * Bodies collide unless the scene's PhysicsLayers3D has their colliders'
 * layers pass through each other (each body on its colliders' lowest layer).
 *
 * A CharacterJoint3DComponent holds its entity's body to its target's with a
 * limited swing-twist joint while both have bodies. A RagdollComponent's
 * bones (the dynamic bodies below it) have no bodies until it simulates: then
 * they're made where the animation left them, held by their joints, never
 * colliding with each other, and written back parents first.
 *
 * Contacts that begin or end (touching, or passing through a trigger) are
 * told to the game objects on both entities (GameObject::onCollisionEnter and
 * the rest) when it knows its scene, and kept as contactsBegun() and
 * contactsEnded(); contacts that go deeper as contactsDeepened(). Each is also
 * sent as entity news (ContactBegunEvent, ContactDeepenedEvent,
 * ContactEndedEvent) about each of its bodies that sends contacts
 * (RigidBody3DComponent::sendsContacts) or is a trigger: that is how a game
 * system reads contacts. The getters are for tools and tests.
 *
 * Game code uses it through its physics() facility (facility::Physics3D:
 * raycasts, overlaps, forces, velocities, snapshots), never by looking it
 * up.
 *
 * A scene lists it by name ("PhysicsSystem3D") to have physics. It exists
 * only while the scene plays, so nothing falls while a scene is edited.
 */
class PhysicsSystem3D : public System
{
public:
  /** What the last update did, for tests and measuring. */
  struct UpdateStats
  {
    /** Whether it searched the scene for new bodies. */
    bool lookedForBodies = false;
    /** The simulation steps it took. */
    int steps = 0;
  };

  /**
   * The scene's physics.
   * @param scene whose game objects hear about contacts; null for nobody's
   */
  explicit PhysicsSystem3D(Scene* scene = nullptr);
  PhysicsSystem3D(const PhysicsSystem3D&) = delete;
  ~PhysicsSystem3D() override;
  PhysicsSystem3D& operator=(const PhysicsSystem3D&) = delete;

  /**
   * A blast's push on a dynamic body: out from `centre` (lowered by
   * `upwards`, so it lifts), `strength` at the middle falling to none at
   * `radius`, through its centre of mass (Unity's AddExplosionForce).
   */
  void addExplosionImpulse(const Entity& entity,
                           float strength,
                           const glm::vec3& centre,
                           float radius,
                           float upwards = 0.0f);

  /**
   * A steady push on a dynamic body, for the next step: call it every frame
   * to keep pushing.
   * @param entity the body's entity
   * @param force the push, in world units
   */
  void addForce(const Entity& entity, const glm::vec3& force);

  /**
   * A sudden push (mass * velocity change) on a dynamic body: a jump, a hit.
   * @param entity the body's entity
   * @param impulse the push, in world units
   */
  void addImpulse(const Entity& entity, const glm::vec3& impulse);

  /** A sudden push at a point in the world: it spins the body too. */
  void addImpulseAt(const Entity& entity,
                    const glm::vec3& impulse,
                    const glm::vec3& point);

  /**
   * A dynamic body's spin.
   * @param entity the body's entity
   * @return radians a second about each axis; zero for no dynamic body
   */
  glm::vec3 angularVelocity(const Entity& entity) const;

  /**
   * Contacts that began during the last update, scene-wide. Games read
   * theirs as contact events instead.
   * @return the contacts
   */
  const std::vector<Contact3D>& contactsBegun() const;

  /**
   * Contacts that went deeper during the last update (beyond the depth they
   * began with, or last went deeper to), once each, with their deepest
   * depth: e.g. to tell a graze from a real hit. Not triggers.
   * @return the contacts
   */
  const std::vector<Contact3D>& contactsDeepened() const;

  /**
   * Contacts that ended during the last update, scene-wide.
   * @return the contacts
   */
  const std::vector<Contact3D>& contactsEnded() const;

  /**
   * The scene's gravity.
   * @return world units a second squared
   */
  glm::vec3 gravity() const;

  /**
   * Whether an entity has a physics body now.
   * @param entity the entity
   * @return true if it has one
   */
  bool hasBody(const Entity& entity) const;

  /**
   * What the last update did.
   * @return its stats
   */
  const UpdateStats& lastUpdateStats() const;

  /**
   * Adds a one-off speed to a character (CharacterController3DComponent): a
   * jump, a throw. It takes it at its next move, then gravity and what it
   * hits have it; nothing for an entity that isn't a character.
   */
  void launch(const Entity& entity, const glm::vec3& velocity);

  /**
   * The entities whose bodies overlap a shape at a pose, as of the last
   * update, each once (Physics3D::overlap()). Touching counts. Allocates
   * nothing.
   * @param shape the shape (its offset and rotation within the pose)
   * @param position where the shape's origin is
   * @param rotation how the shape is turned
   * @param filter which bodies count
   * @param out where the entities go; it stops when it's full
   * @return how many it wrote
   */
  std::size_t overlap(const CollisionShape3D& shape,
                      const glm::vec3& position,
                      const glm::quat& rotation,
                      const OverlapFilter3D& filter,
                      std::span<EntityView> out) const;

  /**
   * The nearest body a ray hits within `maxDistance`, triggers ignored, as of
   * the last update. Pair it with a screen ray (cameras().screenRay()) to
   * find what the mouse is over.
   * @param ray the ray
   * @param maxDistance how far along the ray to look
   * @return the hit; none if it hits nothing
   */
  std::optional<RaycastHit3D> raycast(const Ray& ray,
                                      float maxDistance = 1000.0f) const;

  /**
   * Every body the ray hits within `maxDistance` (triggers are ignored), each
   * once where the ray first meets it, nearest first, as of the last update.
   * Nothing's allocated once a thread's first few casts have run.
   * @param ray the ray
   * @param out where the hits go: the nearest out.size() of them
   * @param maxDistance how far along the ray to look
   * @return how many hits were written
   */
  std::size_t raycastAll(const Ray& ray,
                         std::span<RaycastHit3D> out,
                         float maxDistance = 1000.0f) const;

  /**
   * Goes up whenever a body is added, removed or rebuilt, or a static one is
   * moved: a snapshot() is current while it hasn't changed.
   * @return the revision
   */
  uint64_t revision() const;

  /**
   * Sets the scene's gravity; (0, 0, -facility::Physics3D::STANDARD_GRAVITY)
   * until it's set.
   * @param gravity world units a second squared
   */
  void setGravity(const glm::vec3& gravity);

  /** Whether a dynamic body is asleep: it's been still a while, so physics
   *  stopped moving it until something wakes it. False for anything else. */
  bool sleeping(const Entity& entity) const;

  /**
   * A frozen copy of the solid bodies that aren't dynamic (static ones, and
   * kinematic ones where they are now), as of the last update, for queries on
   * any thread (CollisionWorld3D): a planner trying shapes at many poses. A
   * body's id is its entity's (Entity::getId()), its layer the lowest of its
   * colliders'.
   * @return the copy
   */
  std::shared_ptr<const CollisionWorld3D> snapshot() const;

  /**
   * A frozen copy, as snapshot(), of the bodies of the entities `include`
   * accepts.
   * @param include which entities' bodies to copy, asked once a body
   * @return the copy
   */
  std::shared_ptr<const CollisionWorld3D>
  snapshot(FunctionRef<bool(const Entity&)> include) const;

  /**
   * Goes up whenever a body a snapshot() holds, a solid one that isn't
   * dynamic, is added, removed or rebuilt, or a static one moves: never for a
   * dynamic body or a trigger. A snapshot is current while it hasn't changed,
   * as with revision(), but what's built from snapshots alone, as a
   * navigation graph is, isn't built again for the bodies they leave out.
   * @return the revision
   */
  uint64_t staticRevision() const;

  /**
   * A dynamic body's motion.
   * @param entity the body's entity
   * @return world units a second; zero for no dynamic body
   */
  glm::vec3 velocity(const Entity& entity) const;

protected:
  void update(double deltaTime) override;

private:
  struct Impl;

  // Sends the update's contacts as news about the bodies that send them.
  void sendContacts();

  std::unique_ptr<Impl> m;
  Scene* m_scene = nullptr;
};

} // namespace sfs
