#pragma once

#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/shape.h"

#include <glm/glm/ext/matrix_float4x4.hpp>

#include <cstdint>
#include <vector>

namespace sfs
{
class Entity;
} // namespace sfs

namespace sfs::nav
{

/**
 * THE shapes an entity's solid colliders are to navigation: each collider
 * (collision::forEachColliderShape(), triggers left out) on a layer in
 * `layers`, placed in the world by the entity's world matrix, scale included,
 * its height band over the ground at its centre. A shape's part is its
 * collider's place in the fixed order (box 0, sphere 1, capsule 2) and its
 * entity the entity's id, so a hit names the entity whatever else it has.
 * @param e the entity
 * @param world its world matrix, hierarchy::worldMatrix()'s
 * @param ground the ground its heights are measured from; null for level
 *   ground at 0
 * @param layers the collider layers that count, bit n for layer n
 * @param out the shapes, added to
 */
void shapesOf(const Entity& e,
              const glm::mat4& world,
              const Ground* ground,
              uint32_t layers,
              std::vector<Shape>& out);

} // namespace sfs::nav
