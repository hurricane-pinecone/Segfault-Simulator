#include "engine/runtime/facilities/physics3D.h"

#include "absentBackend.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/util/functionRef.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "engine/runtime/systems/overlapFilter3D.h"
#include "engine/runtime/systems/physicsSystem3D.h"
#include "engine/runtime/systems/raycastHit3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};
} // namespace

void Physics3D::addExplosionImpulse(const Entity& entity,
                                    float strength,
                                    const glm::vec3& centre,
                                    float radius,
                                    float upwards) const
{
  if (PhysicsSystem3D* physics = backend())
    physics->addExplosionImpulse(entity, strength, centre, radius, upwards);
}

void Physics3D::addForce(const Entity& entity, const glm::vec3& force) const
{
  if (PhysicsSystem3D* physics = backend())
    physics->addForce(entity, force);
}

void Physics3D::addImpulse(const Entity& entity, const glm::vec3& impulse) const
{
  if (PhysicsSystem3D* physics = backend())
    physics->addImpulse(entity, impulse);
}

void Physics3D::addImpulseAt(const Entity& entity,
                             const glm::vec3& impulse,
                             const glm::vec3& point) const
{
  if (PhysicsSystem3D* physics = backend())
    physics->addImpulseAt(entity, impulse, point);
}

glm::vec3 Physics3D::angularVelocity(const EntityView& entity) const
{
  const PhysicsSystem3D* physics = backend();
  return physics
             ? physics->angularVelocity(detail::EntityAccess::entity(entity))
             : glm::vec3(0.0f);
}

glm::vec3 Physics3D::gravity() const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->gravity() : glm::vec3(0.0f);
}

bool Physics3D::hasBody(const EntityView& entity) const
{
  const PhysicsSystem3D* physics = backend();
  return physics && physics->hasBody(detail::EntityAccess::entity(entity));
}

Physics3D Physics3D::in(Registry* registry)
{
  return Physics3D(registry ? registry->tryGetSystem<PhysicsSystem3D>()
                            : nullptr);
}

void Physics3D::launch(const Entity& entity, const glm::vec3& velocity) const
{
  if (PhysicsSystem3D* physics = backend())
    physics->launch(entity, velocity);
}

std::size_t Physics3D::overlap(const CollisionShape3D& shape,
                               const glm::vec3& position,
                               const glm::quat& rotation,
                               std::span<EntityView> out,
                               const OverlapFilter3D& filter) const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->overlap(shape, position, rotation, filter, out) : 0;
}

bool Physics3D::overlaps(const CollisionShape3D& shape,
                         const glm::vec3& position,
                         const glm::quat& rotation,
                         const OverlapFilter3D& filter) const
{
  EntityView first;
  return overlap(shape, position, rotation, std::span(&first, 1), filter) > 0;
}

std::optional<RaycastHit3D> Physics3D::raycast(const Ray& ray,
                                               float maxDistance) const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->raycast(ray, maxDistance) : std::nullopt;
}

std::size_t Physics3D::raycastAll(const Ray& ray,
                                  std::span<RaycastHit3D> out,
                                  float maxDistance) const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->raycastAll(ray, out, maxDistance) : 0;
}

uint64_t Physics3D::revision() const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->revision() : 0;
}

void Physics3D::setGravity(const glm::vec3& gravity) const
{
  if (PhysicsSystem3D* physics = backend())
    physics->setGravity(gravity);
}

bool Physics3D::sleeping(const EntityView& entity) const
{
  const PhysicsSystem3D* physics = backend();
  return physics && physics->sleeping(detail::EntityAccess::entity(entity));
}

std::shared_ptr<const CollisionWorld3D> Physics3D::snapshot() const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->snapshot() : nullptr;
}

std::shared_ptr<const CollisionWorld3D>
Physics3D::snapshot(FunctionRef<bool(const EntityView&)> include) const
{
  const PhysicsSystem3D* physics = backend();

  if (!physics)
    return nullptr;

  return physics->snapshot([&include](const Entity& entity)
                           { return include(entity); });
}

uint64_t Physics3D::staticRevision() const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->staticRevision() : 0;
}

glm::vec3 Physics3D::velocity(const EntityView& entity) const
{
  const PhysicsSystem3D* physics = backend();
  return physics ? physics->velocity(detail::EntityAccess::entity(entity))
                 : glm::vec3(0.0f);
}

PhysicsSystem3D* Physics3D::backend() const
{
  if (!m_physics)
    warnAbsent(s_warned, "physics", "PhysicsSystem3D");

  return m_physics;
}

} // namespace sfs::facility
