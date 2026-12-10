#pragma once

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace sfs
{

/**
 * A terrain mesh's top surface as placed, to ask its height (and texture
 * coordinates) under any world XY point quickly: its triangles facing up,
 * bucketed over a coarse grid. (Built once for a mesh and its placement.)
 */
class GroundSurface
{
public:
  /** A point on the surface. */
  struct Point
  {
    /** Its height (world Z). */
    float height = 0.0f;
    /** Its texture coordinates. */
    glm::vec2 uv{0.0f};
  };

  /** No surface (empty()). */
  GroundSurface() = default;
  /**
   * A mesh's top surface as placed.
   * @param positions the mesh's vertices
   * @param indices its triangles, three indices each
   * @param uvs its texture coordinates (one for each vertex, or none)
   * @param model where it's placed
   */
  GroundSurface(std::span<const glm::vec3> positions,
                std::span<const uint32_t> indices,
                std::span<const glm::vec2> uvs,
                const glm::mat4& model);
  /** The highest of its surface over a point, if any. */
  std::optional<Point> at(glm::vec2 point) const;
  /** And which of its triangles that's on (for heightOn()). */
  std::optional<Point> at(glm::vec2 point, uint32_t& triangle) const;
  /** Whether it has no triangles facing up. */
  bool empty() const { return m_triangles.empty(); }
  /**
   * The height of one of its triangles' plane over a point: at()'s there,
   * if it's on that triangle (as at() found it at points all round it).
   */
  float heightOn(uint32_t triangle, glm::vec2 point) const;
  /** Its highest corner (world XY). */
  glm::vec2 high() const { return m_high; }
  /** Its lowest corner (world XY). */
  glm::vec2 low() const { return m_low; }
  /**
   * Its surface over a grid (`origin` its corner, `texel` across, `size`
   * texels; row-major from the lowest y), each texel (height, u, v, 1), or
   * zeros off it: the patch's ground, for the GPU.
   */
  std::vector<glm::vec4>
  raster(glm::vec2 origin, float texel, glm::ivec2 size) const;

private:
  struct Triangle
  {
    glm::vec3 p[3];
    glm::vec2 uv[3];
  };

  std::vector<Triangle> m_triangles;
  glm::vec2 m_low{0.0f};
  glm::vec2 m_high{0.0f};
  float m_cell = 4.0f;
  glm::ivec2 m_cells{0};
  std::vector<std::vector<uint32_t>> m_buckets; // triangles over each cell
};

} // namespace sfs
