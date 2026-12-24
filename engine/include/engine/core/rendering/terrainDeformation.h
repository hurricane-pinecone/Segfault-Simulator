#pragma once

#include "engine/core/rendering/deformationMap.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <memory>
#include <vector>

namespace sfs
{

/**
 * A terrain material's deformation, as drawn (IRenderer::
 * setTerrainDeformation()): nested windows of its marks around the camera, on
 * the GPU (GroundMarks: each coarser and wider than the last), which the
 * terrain's patch (a fine mesh following the camera, drawn with `patch`, a
 * copy of its material) is displaced by, and the rest of the ground is
 * parallax-mapped with out to the widest one's edge.
 */
struct TerrainDeformation
{
  /** Whether it has no windows (nothing to draw). */
  inline bool empty() const { return size <= 0; }

  /** Whether two are the same, field by field (the ground by pointer). */
  bool operator==(const TerrainDeformation&) const = default;

  /** The map's lowest offset (DeformationMap::deepest()). */
  float deepest = 0.0f;
  /** The ground under the patch (GroundSurface::raster()). */
  std::shared_ptr<const std::vector<glm::vec4>> ground;
  /** Where the ground's grid starts (world XY). */
  glm::vec2 groundOrigin{0.0f};
  /** The ground's grid's texels in x and y. */
  glm::ivec2 groundSize{0};
  /** World units across a texel of the ground's grid. */
  float groundTexel = 0.25f;
  /** The material the patch is drawn with (a copy of the terrain's). */
  MaterialHandle patch;
  /** The band inside the patch's edge where its displacement hands over to
   * parallax (world units). */
  float patchBand = 4.0f;
  /** The patch's centre (world XY). */
  glm::vec2 patchCenter{0.0f};
  /** Half the patch's size (world units). */
  float patchHalf = 0.0f;
  /**
   * How much of the patch's displacement shows, 0..1: the rest is parallax, as
   * past its edge.
   */
  float patchShown = 1.0f;
  /**
   * Each window's texels each way (a multiple of GroundMarks::BLOCK),
   * wrapping: its texel t of the world is at t mod size.
   */
  int size = 0;
  /** World units across a texel of the finest window. */
  float texel = DEFORMATION_TEXEL;
  /** Where each window's valid from, the finest first: its own texels. */
  GroundMarks::Windows windows{};
};

} // namespace sfs
