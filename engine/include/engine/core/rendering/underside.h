#pragma once

#include "engine/core/rendering/deformationMap.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace sfs
{

/**
 * The lowest point of a mesh's surface, as placed, over each texel of a
 * deformation map's grid, where it reaches below `below` (world Z): a
 * deformer's underside, seen from under the ground. NaN where nothing is.
 * Triangles entirely above `below` are skipped, so a truck's body costs
 * nothing; its tyres' lugs and a dozer blade's edge show texel by texel.
 * Each texel is looked at in sixteen places: its bottom is theirs averaged
 * (where there's any), its coverage how many of them the mesh is over, so
 * edges are smooth, not stepped.
 */
struct Underside
{
  /** Whether it covers no texels. */
  bool empty() const { return size.x <= 0 || size.y <= 0; }

  /** Each texel's bottom (world Z; row-major, NaN where nothing is). */
  std::vector<float> bottom;
  /** How much of each texel it's over, 0 to 1 (row-major). */
  std::vector<float> coverage;
  /** Its first texel (world texel index). */
  glm::ivec2 from{0};
  /** Its texels in x and y. */
  glm::ivec2 size{0};
};

/**
 * A mesh's underside as placed.
 * @param positions the mesh's vertices
 * @param indices its triangles, three indices each
 * @param model where it's placed
 * @param below the height (world Z) its triangles must reach below
 * @param texel the grid's texel (world units across)
 * @return its underside (empty where none of it reaches below)
 */
Underside underside(std::span<const glm::vec3> positions,
                    std::span<const uint32_t> indices,
                    const glm::mat4& model,
                    float below,
                    float texel = DEFORMATION_TEXEL);

/**
 * underside() into an underside kept from call to call, its buffers reused.
 * @param positions the mesh's vertices
 * @param indices its triangles, three indices each
 * @param model where it's placed
 * @param below the height (world Z) its triangles must reach below
 * @param texel the grid's texel (world units across)
 * @param out its underside (empty where none of it reaches below)
 */
void underside(std::span<const glm::vec3> positions,
               std::span<const uint32_t> indices,
               const glm::mat4& model,
               float below,
               float texel,
               Underside& out);

/**
 * A mesh made ready to find its underside often (a deformer's, each time it
 * moves): its triangles in small groups of neighbours, each group's bounds
 * in the mesh's own space, so underside() passes over the groups nowhere
 * near `below` (a tyre's top, a truck's body) without placing them, and
 * which of them face up on a closed solid (one facing down is always under
 * those). The underside's the same as from the mesh itself, but for a hair
 * where a solid's cut by `below`. Made once for a mesh.
 */
class UndersideMesh
{
public:
  /** No mesh (empty()). */
  UndersideMesh() = default;
  /**
   * A mesh made ready.
   * @param positions its vertices
   * @param indices its triangles, three indices each
   */
  UndersideMesh(std::span<const glm::vec3> positions,
                std::span<const uint32_t> indices);

  /** Whether it has no triangles. */
  bool empty() const { return m_groups.empty(); }

private:
  friend void underside(const UndersideMesh& mesh,
                        const glm::mat4& model,
                        float below,
                        float texel,
                        Underside& out);
  friend float lowestPoint(const UndersideMesh& mesh, const glm::mat4& model);
  struct Group
  {
    glm::vec3 center{0.0f}; // its bounding sphere's
    float radius = 0.0f;
    uint32_t firstVertex = 0, vertices = 0;
    uint32_t firstIndex = 0, indices = 0; // into its own vertices
  };

  std::vector<glm::vec3> m_vertices;
  std::vector<uint32_t> m_indices;
  // Each triangle's (as m_indices): on a closed solid, 1 if it goes round
  // anticlockwise seen from outside, -1 clockwise; 0 not on one.
  std::vector<int8_t> m_outwards;
  std::vector<Group> m_groups;
};

/**
 * A mesh made ready's underside as placed: as underside() of the mesh itself.
 * @param mesh the mesh made ready
 * @param model where it's placed
 * @param below the height (world Z) its triangles must reach below
 * @param texel the grid's texel (world units across)
 * @return its underside (empty where none of it reaches below)
 */
Underside underside(const UndersideMesh& mesh,
                    const glm::mat4& model,
                    float below,
                    float texel = DEFORMATION_TEXEL);

/**
 * underside() of a mesh made ready, into an underside kept from call to call,
 * its buffers reused.
 * @param mesh the mesh made ready
 * @param model where it's placed
 * @param below the height (world Z) its triangles must reach below
 * @param texel the grid's texel (world units across)
 * @param out its underside (empty where none of it reaches below)
 */
void underside(const UndersideMesh& mesh,
               const glm::mat4& model,
               float below,
               float texel,
               Underside& out);

/**
 * The lowest a mesh's points are placed (`model`): world Z, exactly (only
 * the groups that could reach lower than the lowest found so far are
 * placed). Unlike its bounds placed, the same however it's turned.
 */
float lowestPoint(const UndersideMesh& mesh, const glm::mat4& model);

/**
 * Two undersides as one.
 * @param a one underside
 * @param b the other
 * @return the lowest of both over both
 */
Underside merged(const Underside& a, const Underside& b);

} // namespace sfs
