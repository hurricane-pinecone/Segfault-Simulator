#pragma once

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/system.h>
#include "components/Tracker.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <vector>

namespace rotgut
{

/**
 * Hunting: walks every Tracker at the nearest Prey, keeping the pack apart,
 * taking each round what stands in its way and stopping it within reach,
 * facing its prey. It writes their rigid bodies' velocities; anything that
 * hunts (any enemy) is a Tracker.
 *
 * Its own data: a grid of the trackers by where they are, reused each step,
 * so each looks only at its neighbours. Per step: one pass to fill the grid,
 * one to steer, and a short raycast ahead for each tracker now and then;
 * nothing allocated once the buffers have grown to the pack.
 */
class TrackingSystem : public sfs::System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // A tracker as the grid holds it.
  struct Cell
  {
    glm::vec2 position;
    uint32_t next;
  };

  // Its grid cell, or -1 off the grid.
  static int cellOf(const glm::vec2& position);
  // The push away from the trackers near `position`, from the grid.
  glm::vec2 separation(const glm::vec2& position, uint32_t self) const;
  // Turns `heading` along anything standing in its way, looking ahead now
  // and then, and keeps it going round for a while.
  void steerAround(const sfs::Entity& entity,
                   Tracker& tracker,
                   const glm::vec3& position,
                   glm::vec2& heading,
                   float dt);

  // How far apart trackers keep, in metres; also the grid's cell size.
  static constexpr float PERSONAL_SPACE = 0.85f;
  // The grid's reach, centred on the world's origin, in cells a side.
  static constexpr int GRID = 64;
  std::vector<Cell> m_cells;
  std::vector<uint32_t> m_heads;
};

} // namespace rotgut
