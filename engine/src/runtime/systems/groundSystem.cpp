#include "engine/runtime/systems/groundSystem.h"

#include "engine/core/components/groundComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundMaterial.h"
#include "engine/core/ground/groundPressedEvent.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/aabb.h"
#include "engine/runtime/facilities/meshes.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <optional>
#include <span>

namespace sfs
{

void GroundSystem::create()
{
  registerComponent<GroundComponent>();
  registerComponent<TransformComponent>();
}

void GroundSystem::update(double) { read(); }

std::optional<GroundSystem::Under> GroundSystem::at(glm::vec2 point)
{
  // Asked before the first update, or since a ground came or went.
  if (m_grounds.size() != getEntities().size())
    read();

  for (const Read& ground : m_grounds)
    if (ground.grid->cellAt(point))
      return Under{
          .entity = ground.entity,
          .grid = ground.grid,
          .materials =
              std::span(m_materials).subspan(ground.first, ground.count)};

  return std::nullopt;
}

float GroundSystem::mostSink()
{
  if (m_grounds.size() != getEntities().size())
    read();

  float most = 0.0f;

  for (const GroundMaterial* material : m_materials)
    if (material)
      most = glm::max(most, material->maxSink);

  return most;
}

void GroundSystem::press(const GroundPatch& patch,
                         float pressure,
                         const Entity& by)
{
  const std::optional<Under> here = at(patch.centre);

  if (!here)
    return;

  here->grid->press(here->materials, patch, pressure);
  send(GroundPressedEvent{.by = by, .patch = patch, .pressure = pressure});
}

void GroundSystem::makeCells(const Entity& entity,
                             GroundComponent& ground) const
{
  const MeshRendererComponent* renderer =
      entity.getComponent<MeshRendererComponent>();
  const facility::Meshes meshes = this->meshes();

  if (!renderer || !meshes.available())
    return;

  const Aabb* bounds = meshes.bounds(renderer->mesh);

  if (!bounds || bounds->empty())
    return;

  const Aabb world = bounds->transformed(hierarchy::worldMatrix(entity));
  const glm::vec2 low(world.min);
  const glm::vec2 span = glm::vec2(world.max) - low;
  const float cell = glm::max(ground.cellSize, 0.05f);
  ground.grid.make(low, cell, glm::ivec2(glm::ceil(span / cell)));
}

void GroundSystem::read()
{
  m_grounds.clear();
  m_materials.clear();

  for (const Entity& entity : getEntities())
  {
    GroundComponent& ground = *entity.getComponent<GroundComponent>();

    if (ground.grid.empty())
      makeCells(entity, ground);

    m_grounds.push_back({.entity = entity,
                         .grid = &ground.grid,
                         .first = m_materials.size(),
                         .count = ground.materials.size()});

    for (std::size_t i = 0; i < ground.materials.size(); ++i)
      m_materials.push_back(ground.materials.get(i));
  }
}

} // namespace sfs
