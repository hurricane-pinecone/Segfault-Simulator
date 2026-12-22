#pragma once

#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <algorithm>
#include <cstdint>

namespace sfs
{
class Entity;
} // namespace sfs

// THE one reading of an entity's collider components (box, sphere, capsule)
// as shapes in its own frame, its world scale applied: what physics builds
// its bodies from and navigation its obstacles and agent boxes from. It reads
// components only and knows no physics engine.
namespace sfs::collision
{

/** The kinds of collider shape. */
enum class ColliderKind : uint8_t
{
  /** A box: ColliderShape::size holds its full sizes. */
  Box,
  /** A sphere: ColliderShape::size's x is its radius. */
  Sphere,
  /**
   * A capsule upright along the entity's Z axis: ColliderShape::size's x is
   * its radius and y its whole height, its rounded ends included.
   */
  Capsule,
};

/** One collider of an entity, in the entity's own frame, scaled. */
struct ColliderShape
{
  bool operator==(const ColliderShape&) const = default;

  /** What kind of shape it is. */
  ColliderKind kind = ColliderKind::Box;
  /** Its layer, as its component has it (0 to 31 when authored). */
  int layer = 0;
  /** Its middle, from the entity's origin in the entity's axes, scaled. */
  glm::vec3 offset{0.0f};
  /** Its sizes, read as its kind says (ColliderKind), scaled. */
  glm::vec3 size{0.0f};
  /** Whether it detects rather than blocks. */
  bool trigger = false;
};

/**
 * The collider components an entity has: null for one it hasn't. Read once
 * and kept while the components stay where they are.
 */
struct Colliders
{
  /**
   * Whether it has any collider at all.
   * @return true with one or more
   */
  inline bool any() const { return box || sphere || capsule; }

  /**
   * An entity's colliders.
   * @param entity the entity
   * @return its components
   */
  static Colliders of(const Entity& entity);

  bool operator==(const Colliders&) const = default;

  /** Its box collider. */
  const BoxCollider3DComponent* box = nullptr;
  /** Its capsule collider. */
  const CapsuleCollider3DComponent* capsule = nullptr;
  /** Its sphere collider. */
  const SphereCollider3DComponent* sphere = nullptr;
};

/**
 * Calls `fn` with each collider, scaled by `scale`, in THE fixed order (box,
 * sphere, capsule): an entity's shape i is the i-th it's called with. A
 * sphere takes the largest of the scale's axes, a capsule's radius the larger
 * of x and y and its height z.
 * @param colliders the entity's components
 * @param scale its world scale (worldScale())
 * @param fn a void(const ColliderShape&)
 */
template <typename Fn>
void forEachColliderShape(const Colliders& colliders,
                          const glm::vec3& scale,
                          Fn&& fn)
{
  if (const BoxCollider3DComponent* box = colliders.box)
    fn(ColliderShape{.kind = ColliderKind::Box,
                     .layer = box->layer,
                     .offset = box->offset * scale,
                     .size = box->size * scale,
                     .trigger = box->trigger});

  if (const SphereCollider3DComponent* sphere = colliders.sphere)
    fn(ColliderShape{
        .kind = ColliderKind::Sphere,
        .layer = sphere->layer,
        .offset = sphere->offset * scale,
        .size = glm::vec3(
            sphere->radius * std::max({scale.x, scale.y, scale.z}), 0.0f, 0.0f),
        .trigger = sphere->trigger});

  if (const CapsuleCollider3DComponent* capsule = colliders.capsule)
    fn(ColliderShape{
        .kind = ColliderKind::Capsule,
        .layer = capsule->layer,
        .offset = capsule->offset * scale,
        .size = glm::vec3(capsule->radius * std::max(scale.x, scale.y),
                          capsule->height * scale.z,
                          0.0f),
        .trigger = capsule->trigger});
}

/**
 * The scale a world matrix carries along each of its axes.
 * @param world the matrix
 * @return each axis's length
 */
glm::vec3 worldScale(const glm::mat4& world);

} // namespace sfs::collision
