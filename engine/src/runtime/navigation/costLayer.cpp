#include "engine/runtime/navigation/costLayer.h"

#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <vector>

namespace sfs::nav
{

void CostLayer::raster(glm::vec2,
                       float,
                       int width,
                       int height,
                       int,
                       std::vector<float>& out) const
{
  out.assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
             floor());
}

float CombinedCost::factor(Pose2 pose, int mode) const
{
  float f = 1.0f;

  for (const auto& l : m_layers)
    f *= l->factor(pose, mode);

  return f;
}

float CombinedCost::floor() const
{
  float f = 1.0f;

  for (const auto& l : m_layers)
    f *= l->floor();

  return f;
}

bool CombinedCost::noWait(glm::vec2 p) const
{
  for (const auto& l : m_layers)
    if (l->noWait(p))
      return true;

  return false;
}

void CombinedCost::raster(glm::vec2 origin,
                          float cell,
                          int width,
                          int height,
                          int mode,
                          std::vector<float>& out) const
{
  out.assign(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 1.0f);
  thread_local std::vector<float> one;

  for (const auto& l : m_layers)
  {
    l->raster(origin, cell, width, height, mode, one);

    for (std::size_t i = 0; i < out.size() && i < one.size(); ++i)
      out[i] *= one[i];
  }
}

} // namespace sfs::nav
