#include "engine/core/rendering/groundSurface.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sfs
{

GroundSurface::GroundSurface(std::span<const glm::vec3> positions,
                             std::span<const uint32_t> indices,
                             std::span<const glm::vec2> uvs,
                             const glm::mat4& model)
{
  const bool hasUvs = uvs.size() == positions.size();
  glm::vec2 low(std::numeric_limits<float>::max());
  glm::vec2 high(std::numeric_limits<float>::lowest());

  for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
  {
    const uint32_t i[3] = {indices[t], indices[t + 1], indices[t + 2]};

    if (i[0] >= positions.size() || i[1] >= positions.size() ||
        i[2] >= positions.size())
      continue;

    Triangle triangle;

    for (int k = 0; k < 3; ++k)
    {
      triangle.p[k] = glm::vec3(model * glm::vec4(positions[i[k]], 1.0f));
      triangle.uv[k] = hasUvs ? uvs[i[k]] : glm::vec2(0.0f);
    }

    // Ground only: facing up enough, not walls (as the puddles take it).
    const glm::vec3 normal = glm::cross(
        triangle.p[1] - triangle.p[0], triangle.p[2] - triangle.p[0]);

    if (std::abs(normal.z) < 1e-8f ||
        std::abs(normal.z) < 0.2f * glm::length(normal))
      continue;

    for (const glm::vec3& p : triangle.p)
    {
      low = glm::min(low, glm::vec2(p));
      high = glm::max(high, glm::vec2(p));
    }

    m_triangles.push_back(triangle);
  }

  if (m_triangles.empty())
    return;

  m_low = low;
  m_high = high;
  // Cells of about a triangle each, at most 512 a side.
  const glm::vec2 extent = glm::max(high - low, glm::vec2(1e-3f));
  m_cell = std::max(
      std::sqrt(extent.x * extent.y / static_cast<float>(m_triangles.size())),
      std::max(extent.x, extent.y) / 512.0f);
  m_cell = std::max(m_cell, 0.25f);
  m_cells = glm::max(glm::ivec2(glm::ceil(extent / m_cell)), glm::ivec2(1));
  m_buckets.assign(std::size_t(m_cells.x) * m_cells.y, {});

  for (uint32_t t = 0; t < m_triangles.size(); ++t)
  {
    const Triangle& triangle = m_triangles[t];
    glm::vec2 a = glm::vec2(triangle.p[0]);
    glm::vec2 b = a;

    for (const glm::vec3& p : triangle.p)
    {
      a = glm::min(a, glm::vec2(p));
      b = glm::max(b, glm::vec2(p));
    }

    const glm::ivec2 from = glm::clamp(
        glm::ivec2(glm::floor((a - low) / m_cell)), glm::ivec2(0), m_cells - 1);
    const glm::ivec2 to = glm::clamp(
        glm::ivec2(glm::floor((b - low) / m_cell)), glm::ivec2(0), m_cells - 1);

    for (int y = from.y; y <= to.y; ++y)
      for (int x = from.x; x <= to.x; ++x)
        m_buckets[std::size_t(y) * m_cells.x + x].push_back(t);
  }
}

namespace
{

// A point's weights (barycentric) on a triangle, seen from above.
glm::vec3 weightsOn(const glm::vec3* p, glm::vec2 point)
{
  const float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) -
                     (p[1].y - p[0].y) * (p[2].x - p[0].x);
  const auto edge = [&](int a, int b)
  {
    return ((p[b].x - p[a].x) * (point.y - p[a].y) -
            (p[b].y - p[a].y) * (point.x - p[a].x)) /
           area;
  };
  return {edge(1, 2), edge(2, 0), edge(0, 1)};
}

} // namespace

std::optional<GroundSurface::Point> GroundSurface::at(glm::vec2 point) const
{
  uint32_t triangle = 0;
  return at(point, triangle);
}

std::optional<GroundSurface::Point> GroundSurface::at(glm::vec2 point,
                                                      uint32_t& triangle) const
{
  if (m_triangles.empty())
    return std::nullopt;

  const glm::ivec2 cell(glm::floor((point - m_low) / m_cell));

  if (cell.x < 0 || cell.y < 0 || cell.x >= m_cells.x || cell.y >= m_cells.y)
    return std::nullopt;

  std::optional<Point> best;

  for (const uint32_t t : m_buckets[std::size_t(cell.y) * m_cells.x + cell.x])
  {
    const Triangle& tri = m_triangles[t];
    const glm::vec3* p = tri.p;
    const glm::vec3 w = weightsOn(p, point);
    constexpr float SLACK = -1e-4f; // so shared edges leave no gaps

    if (w[0] < SLACK || w[1] < SLACK || w[2] < SLACK)
      continue;

    const float z = w[0] * p[0].z + w[1] * p[1].z + w[2] * p[2].z;

    if (!best || z > best->height)
    {
      best = Point{z, w[0] * tri.uv[0] + w[1] * tri.uv[1] + w[2] * tri.uv[2]};
      triangle = t;
    }
  }

  return best;
}

float GroundSurface::heightOn(uint32_t triangle, glm::vec2 point) const
{
  const glm::vec3* p = m_triangles[triangle].p;
  const glm::vec3 w = weightsOn(p, point);
  return w[0] * p[0].z + w[1] * p[1].z + w[2] * p[2].z;
}

std::vector<glm::vec4>
GroundSurface::raster(glm::vec2 origin, float texel, glm::ivec2 size) const
{
  std::vector<glm::vec4> out(
      std::size_t(std::max(size.x, 0)) * std::max(size.y, 0), glm::vec4(0.0f));

  for (int y = 0; y < size.y; ++y)
    for (int x = 0; x < size.x; ++x)
      if (const std::optional<Point> point =
              at(origin + (glm::vec2(x, y) + 0.5f) * texel))
        out[std::size_t(y) * size.x + x] =
            glm::vec4(point->height, point->uv, 1.0f);

  return out;
}

} // namespace sfs
