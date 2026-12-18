#include "heuristic.h"

#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "heuristic2d.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace sfs::nav::vehicle
{

float Heuristic::at(glm::vec2 p) const
{
  if (none())
    return 0.0f;

  const int64_t i = indexOf(p);
  return i < 0 ? UNKNOWN : m_obstacle->secsAt(static_cast<std::size_t>(i));
}

bool Heuristic::blocked(glm::vec2 p) const
{
  if (!m_obstacle || m_obstacle->ground().solid().empty())
    return false;

  const int64_t i = indexOf(p);
  return i >= 0 && m_obstacle->ground().solid()[static_cast<std::size_t>(i)];
}

bool Heuristic::contains(glm::vec2 p) const { return indexOf(p) >= 0; }

float Heuristic::metresAt(glm::vec2 p) const
{
  if (none())
    return 0.0f;

  const int64_t i = indexOf(p);
  return i < 0 ? UNKNOWN : m_obstacle->metresAt(static_cast<std::size_t>(i));
}

void Heuristic::reset(std::shared_ptr<const ObstacleHeuristic> obstacle)
{
  m_obstacle = std::move(obstacle);
}

int64_t Heuristic::indexOf(glm::vec2 p) const
{
  if (!m_obstacle)
    return -1;

  const Grid2& g = m_obstacle->ground().grid();
  const glm::ivec2 c = g.cellOf(p);
  return g.contains(c) ? static_cast<int64_t>(c.y) * g.w + c.x : -1;
}

} // namespace sfs::nav::vehicle
