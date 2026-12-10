#pragma once

#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/uiDraw.h"

#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>

namespace sfs
{

/**
 * A renderer that draws nothing: what a game runs on with no screen (a
 * headless run, see NullRenderBackend), and what tools that load scenes
 * without showing them use. It hands out a new handle for every mesh,
 * material and grass field it's given, as a real renderer does, so what
 * gameplay keys by them (the mesh library's bounds and CPU copies, a grass
 * field's maps) works as in a drawn game; it keeps none of their data. Every
 * draw is dropped. Its viewport is a nominal size, so screen maths and UI
 * layout have one. As Unreal's null RHI and Godot's headless display server.
 *
 * It holds three counters and a size, and allocates nothing.
 */
class NullRenderer : public IRenderer
{
public:
  /**
   * A renderer with a nominal viewport.
   * @param viewport the viewport's size, in pixels (the game's window size)
   */
  explicit NullRenderer(glm::ivec2 viewport = {1280, 720});

  void beginFrame(const FrameParams& frame) override;

  /**
   * @return a new grass handle; invalid if the ground is empty, as a real
   *         renderer's
   */
  GrassHandle createGrass(const GrassGround& ground) override;

  /** @return a new material handle */
  MaterialHandle createMaterial(const MeshMaterial& material) override;

  /**
   * @return a new mesh handle; invalid if the mesh is empty, as a real
   *         renderer's
   */
  MeshHandle createMesh(const MeshData& mesh) override;

  void destroyGrass(GrassHandle grass) override;
  void destroyMaterial(MaterialHandle material) override;
  void destroyMesh(MeshHandle mesh) override;
  void drawGrass(const GrassBatch& batch) override;
  void drawMesh(const MeshBatch& batch) override;
  void drawUi(const UiDrawList& list) override;
  void endFrame() override;

  /** @return true: nothing it draws is seen */
  inline bool headless() const override { return true; }

  /**
   * Sets the nominal viewport, e.g. as the game's window size changes.
   * @param size its size, in pixels
   */
  inline void setViewportSize(glm::ivec2 size) { m_viewport = size; }

  /** @return the resolution a real renderer's sun shadow map has by default */
  uint32_t shadowMapResolution() const override;

  void updateGrassGround(GrassHandle grass, const GrassGround& ground) override;
  void updateGrassMaps(GrassHandle grass, const GrassMapsImage& image) override;
  void updateGrassTrample(GrassHandle grass,
                          const GrassTrampleImage& image) override;
  void updateMaterial(MaterialHandle handle,
                      const MeshMaterial& material) override;

  /** @return the nominal viewport size */
  inline glm::ivec2 viewportSize() const override { return m_viewport; }

private:
  uint32_t m_lastGrass = 0;
  uint32_t m_lastMaterial = 0;
  uint32_t m_lastMesh = 0;
  glm::ivec2 m_viewport;
};

} // namespace sfs
