#include "engine/runtime/rendering/nullRenderer.h"

#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/uiDraw.h"

#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>

namespace sfs
{

namespace
{
// What the sun's shadow map would have, so the frame's shadow cascades are
// fitted as for a drawn game.
constexpr uint32_t SHADOW_MAP_RESOLUTION = 2048;
} // namespace

NullRenderer::NullRenderer(glm::ivec2 viewport) : m_viewport(viewport) {}

void NullRenderer::beginFrame(const FrameParams& /*frame*/) {}

GrassHandle NullRenderer::createGrass(const GrassGround& ground)
{
  if (ground.empty())
    return {};

  return GrassHandle{++m_lastGrass};
}

MaterialHandle NullRenderer::createMaterial(const MeshMaterial& /*material*/)
{
  return MaterialHandle{++m_lastMaterial};
}

MeshHandle NullRenderer::createMesh(const MeshData& mesh)
{
  if (mesh.empty())
    return {};

  return MeshHandle{++m_lastMesh};
}

void NullRenderer::destroyGrass(GrassHandle /*grass*/) {}

void NullRenderer::destroyMaterial(MaterialHandle /*material*/) {}

void NullRenderer::destroyMesh(MeshHandle /*mesh*/) {}

void NullRenderer::drawGrass(const GrassBatch& /*batch*/) {}

void NullRenderer::drawMesh(const MeshBatch& /*batch*/) {}

void NullRenderer::drawUi(const UiDrawList& /*list*/) {}

void NullRenderer::endFrame() {}

uint32_t NullRenderer::shadowMapResolution() const
{
  return SHADOW_MAP_RESOLUTION;
}

void NullRenderer::updateGrassGround(GrassHandle /*grass*/,
                                     const GrassGround& /*ground*/)
{
}

void NullRenderer::updateGrassMaps(GrassHandle /*grass*/,
                                   const GrassMapsImage& /*image*/)
{
}

void NullRenderer::updateGrassTrample(GrassHandle /*grass*/,
                                      const GrassTrampleImage& /*image*/)
{
}

void NullRenderer::updateMaterial(MaterialHandle /*handle*/,
                                  const MeshMaterial& /*material*/)
{
}

} // namespace sfs
