#include "engine/runtime/navigation/costLayer.h"

#include "engine/runtime/navigation/geometry.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <span>
#include <utility>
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

CombinedCost::CombinedCost(std::vector<std::shared_ptr<const CostLayer>> layers)
    : m_layers(std::move(layers))
{
  for (std::size_t i = 0; i < m_layers.size() && m_cellsOf < 0; ++i)
    if (m_layers[i]->costCells().cell > 0.0f)
      m_cellsOf = static_cast<int>(i);
}

CostCells CombinedCost::costCells() const
{
  if (m_cellsOf < 0)
    return {};

  CostCells out = m_layers[static_cast<std::size_t>(m_cellsOf)]->costCells();

  for (std::size_t i = 0; i < m_layers.size(); ++i)
    if (static_cast<int>(i) != m_cellsOf)
      if (const CostCells more = m_layers[i]->costCells(); more.cell > 0.0f)
        out.least *= more.least;

  return out;
}

float CombinedCost::factor(Pose2 pose, int mode) const
{
  float f = 1.0f;

  for (const auto& l : m_layers)
    f *= l->factor(pose, mode);

  return f;
}

void CombinedCost::fillCells(glm::ivec2 first,
                             int width,
                             int height,
                             int mode,
                             std::span<float> out) const
{
  if (m_cellsOf < 0)
    return;

  const CostLayer& lattice = *m_layers[static_cast<std::size_t>(m_cellsOf)];
  lattice.fillCells(first, width, height, mode, out);
  const CostCells at = lattice.costCells();

  // Another layer's cells, on a lattice of their own, are read one at a time
  // at the middle of each of the first's.
  for (std::size_t i = 0; i < m_layers.size(); ++i)
  {
    const CostCells more = m_layers[i]->costCells();

    if (static_cast<int>(i) == m_cellsOf || more.cell <= 0.0f)
      continue;

    for (int y = 0; y < height; ++y)
      for (int x = 0; x < width; ++x)
      {
        const glm::vec2 middle =
            at.origin + (glm::vec2(first + glm::ivec2(x, y)) + 0.5f) * at.cell;
        const glm::ivec2 c(glm::floor((middle - more.origin) / more.cell));
        float f = 1.0f;
        m_layers[i]->fillCells(c, 1, 1, mode, std::span<float>(&f, 1));
        out[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
            static_cast<std::size_t>(x)] *= f;
      }
  }
}

float CombinedCost::floor() const
{
  float f = 1.0f;

  for (const auto& l : m_layers)
    f *= l->floor();

  return f;
}

bool CombinedCost::noWait(glm::vec2 point) const
{
  for (const auto& l : m_layers)
    if (l->noWait(point))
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

WindowCost::WindowCost(std::shared_ptr<const CostLayer> base,
                       Pose2 frame,
                       glm::vec2 lo,
                       glm::vec2 hi)
    : m_base(std::move(base)), m_frame(frame), m_hi(hi), m_lo(lo)
{
}

CostCells WindowCost::costCells() const
{
  return m_base ? m_base->costCells() : CostCells{};
}

float WindowCost::factor(Pose2 pose, int mode) const
{
  if (!contains(pose.position))
    return std::numeric_limits<float>::infinity();

  return m_base ? m_base->factor(pose, mode) : 1.0f;
}

void WindowCost::fillCells(glm::ivec2 first,
                           int width,
                           int height,
                           int mode,
                           std::span<float> out) const
{
  if (m_base)
    m_base->fillCells(first, width, height, mode, out);
}

float WindowCost::floor() const { return m_base ? m_base->floor() : 1.0f; }

bool WindowCost::noWait(glm::vec2 point) const
{
  return m_base && m_base->noWait(point);
}

void WindowCost::raster(glm::vec2 origin,
                        float cell,
                        int width,
                        int height,
                        int mode,
                        std::vector<float>& out) const
{
  if (m_base)
    m_base->raster(origin, cell, width, height, mode, out);
  else
    CostLayer::raster(origin, cell, width, height, mode, out);

  // A cell is wholly outside when its middle is further outside the window
  // than half its diagonal along either of the window's axes.
  const float half = 0.5f * cell * std::sqrt(2.0f);

  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x)
    {
      const glm::vec2 middle =
          origin + glm::vec2(static_cast<float>(x) + 0.5f,
                             static_cast<float>(y) + 0.5f) *
                       cell;
      const glm::vec2 p = local(middle);

      if (p.x < m_lo.x - half || p.x > m_hi.x + half || p.y < m_lo.y - half ||
          p.y > m_hi.y + half)
        out[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
            static_cast<std::size_t>(x)] =
            std::numeric_limits<float>::infinity();
    }
}

bool WindowCost::contains(glm::vec2 point) const
{
  const glm::vec2 p = local(point);
  return p.x >= m_lo.x && p.x <= m_hi.x && p.y >= m_lo.y && p.y <= m_hi.y;
}

glm::vec2 WindowCost::local(glm::vec2 point) const
{
  const glm::vec2 d = point - m_frame.position;
  const glm::vec2 along = math::directionOf(m_frame.heading);
  return {glm::dot(d, along), along.x * d.y - along.y * d.x};
}

} // namespace sfs::nav
