#pragma once

// The costmap's inline reads and its templates, included at the end of
// costmap.h. Not to be included on its own.

#include "engine/runtime/navigation/costmap.h" // IWYU pragma: keep

#include <glm/glm/ext/vector_float2.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sfs::nav
{

/**
 * A chunk of a snapshot's shapes, with each one's footprint bounds: shared by
 * every snapshot whose shapes there are the same.
 */
struct CostmapSnapshot::ShapeChunk
{
  /** How many shapes a chunk holds; the last one may hold fewer. */
  static constexpr uint32_t SIZE = 256;

  /** Each shape's footprint's bounds on the ground, in their order. */
  std::vector<Rect> bounds;
  /** The shapes. */
  std::vector<Shape> shapes;
};

/**
 * One tile of a snapshot: per cell, row by row, its ground layer's distance
 * and its overhead layer's, in DISTANCE_STEP steps, and the lowest underside
 * of the overhead shapes near it. An empty layer reads as far everywhere.
 */
struct CostmapSnapshot::Tile
{
  /** A stored distance's byte for no shape near: DISTANCE_MOST or more. */
  static constexpr uint8_t FAR = 255;

  /**
   * A stored distance in metres.
   * @param stored its byte
   * @return metres; DISTANCE_MOST for FAR
   */
  static inline float metres(uint8_t stored)
  {
    return stored == FAR ? DISTANCE_MOST
                         : static_cast<float>(stored) * DISTANCE_STEP;
  }

  /** The ground layer's distances; empty for none near. */
  std::vector<uint8_t> ground;
  /**
   * The lowest underside of the overhead shapes whose footprints, grown by
   * DISTANCE_MOST, meet the tile, in 0.1 m steps rounded down; 255 for none.
   */
  uint8_t lowest = 255;
  /** The overhead layer's distances; empty for none near. */
  std::vector<uint8_t> overhead;
};

inline const CostmapSnapshot::Tile* CostmapSnapshot::tileAt(glm::vec2 point,
                                                            int& cell) const
{
  const glm::vec2 at = point;
  const float tx =
      std::floor(at.x / m_tileSize) - static_cast<float>(m_tileFirst.x);
  const float ty =
      std::floor(at.y / m_tileSize) - static_cast<float>(m_tileFirst.y);

  if (!(tx >= 0.0f && ty >= 0.0f && tx < static_cast<float>(m_tilesW) &&
        ty < static_cast<float>(m_tilesH)))
    return nullptr;

  const int x = static_cast<int>(tx);
  const int y = static_cast<int>(ty);
  const Tile* tile =
      m_tiles[static_cast<std::size_t>(y) * static_cast<std::size_t>(m_tilesW) +
              static_cast<std::size_t>(x)]
          .get();

  if (!tile)
    return nullptr;

  const int n = m_settings.tileCells;
  const glm::vec2 corner(static_cast<float>(x + m_tileFirst.x) * m_tileSize,
                         static_cast<float>(y + m_tileFirst.y) * m_tileSize);
  const int cx = std::clamp(
      static_cast<int>((at.x - corner.x) / m_settings.cell), 0, n - 1);
  const int cy = std::clamp(
      static_cast<int>((at.y - corner.y) / m_settings.cell), 0, n - 1);
  cell = cy * n + cx;
  return tile;
}

inline float CostmapSnapshot::distance(glm::vec2 point) const
{
  int cell = 0;
  const Tile* tile = tileAt(point, cell);

  if (!tile || tile->ground.empty())
    return DISTANCE_MOST;

  return Tile::metres(tile->ground[static_cast<std::size_t>(cell)]);
}

inline float CostmapSnapshot::overheadClearance(glm::vec2 point,
                                                float top) const
{
  int cell = 0;
  const Tile* tile = tileAt(point, cell);

  if (!tile || tile->overhead.empty() ||
      top <= 0.1f * static_cast<float>(tile->lowest))
    return DISTANCE_MOST - m_slack;

  return Tile::metres(tile->overhead[static_cast<std::size_t>(cell)]) - m_slack;
}

inline const Shape& CostmapSnapshot::shape(uint32_t index) const
{
  return m_shapeChunks[index / ShapeChunk::SIZE]
      ->shapes[index % ShapeChunk::SIZE];
}

template <typename F>
void CostmapSnapshot::forShapesIn(const Rect& area, F&& f) const
{
  if (m_tilesW == 0 || area.lo.x > area.hi.x || area.lo.y > area.hi.y)
    return;

  const int x0 = std::max(
      static_cast<int>(std::floor(area.lo.x / m_tileSize)) - m_tileFirst.x, 0);
  const int y0 = std::max(
      static_cast<int>(std::floor(area.lo.y / m_tileSize)) - m_tileFirst.y, 0);
  const int x1 = std::min(
      static_cast<int>(std::floor(area.hi.x / m_tileSize)) - m_tileFirst.x,
      m_tilesW - 1);
  const int y1 = std::min(
      static_cast<int>(std::floor(area.hi.y / m_tileSize)) - m_tileFirst.y,
      m_tilesH - 1);

  if (x0 > x1 || y0 > y1)
    return;

  const auto meets = [&](uint32_t index)
  {
    const Rect& b = m_shapeChunks[index / ShapeChunk::SIZE]
                        ->bounds[index % ShapeChunk::SIZE];
    return b.lo.x <= area.hi.x && b.hi.x >= area.lo.x && b.lo.y <= area.hi.y &&
           b.hi.y >= area.lo.y;
  };

  // One tile's list is sorted and once each already; several are merged.
  if (x0 == x1 && y0 == y1)
  {
    const std::size_t t =
        static_cast<std::size_t>(y0) * static_cast<std::size_t>(m_tilesW) +
        static_cast<std::size_t>(x0);

    for (uint32_t k = m_starts[t]; k < m_starts[t + 1]; ++k)
      if (meets(m_tileShapes[k]))
        f(m_tileShapes[k], shape(m_tileShapes[k]));

    return;
  }

  thread_local std::vector<uint32_t> found;
  found.clear();

  for (int y = y0; y <= y1; ++y)
  {
    for (int x = x0; x <= x1; ++x)
    {
      const std::size_t t =
          static_cast<std::size_t>(y) * static_cast<std::size_t>(m_tilesW) +
          static_cast<std::size_t>(x);

      for (uint32_t k = m_starts[t]; k < m_starts[t + 1]; ++k)
        if (meets(m_tileShapes[k]))
          found.push_back(m_tileShapes[k]);
    }
  }

  std::sort(found.begin(), found.end());
  found.erase(std::unique(found.begin(), found.end()), found.end());

  for (const uint32_t index : found)
    f(index, shape(index));
}

template <typename F>
void Overlay::forShapesIn(const Rect& area, F&& f) const
{
  const auto meets = [&](std::size_t i)
  {
    const Rect& b = m_reach[i];
    return b.lo.x <= area.hi.x && b.hi.x >= area.lo.x && b.lo.y <= area.hi.y &&
           b.hi.y >= area.lo.y;
  };

  if (m_bucketsW == 0)
  {
    for (std::size_t i = 0; i < m_shapes.size(); ++i)
      if (meets(i))
        f(static_cast<uint32_t>(i), m_shapes[i]);

    return;
  }

  const int x0 = std::max(
      static_cast<int>(std::floor((area.lo.x - m_bucketsAt.x) / BUCKET)), 0);
  const int y0 = std::max(
      static_cast<int>(std::floor((area.lo.y - m_bucketsAt.y) / BUCKET)), 0);
  const int x1 = std::min(
      static_cast<int>(std::floor((area.hi.x - m_bucketsAt.x) / BUCKET)),
      m_bucketsW - 1);
  const int y1 = std::min(
      static_cast<int>(std::floor((area.hi.y - m_bucketsAt.y) / BUCKET)),
      m_bucketsH - 1);

  if (x0 > x1 || y0 > y1)
    return;

  thread_local std::vector<uint32_t> found;
  found.clear();

  for (int y = y0; y <= y1; ++y)
  {
    for (int x = x0; x <= x1; ++x)
    {
      const std::size_t b =
          static_cast<std::size_t>(y) * static_cast<std::size_t>(m_bucketsW) +
          static_cast<std::size_t>(x);

      for (uint32_t k = m_starts[b]; k < m_starts[b + 1]; ++k)
        if (meets(m_bucketShapes[k]))
          found.push_back(m_bucketShapes[k]);
    }
  }

  std::sort(found.begin(), found.end());
  found.erase(std::unique(found.begin(), found.end()), found.end());

  for (const uint32_t index : found)
    f(index, m_shapes[index]);
}

} // namespace sfs::nav
