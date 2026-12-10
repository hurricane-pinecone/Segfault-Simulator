#pragma once

#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/debugLines.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/puddles.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/uiDraw.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

namespace sfs
{

/**
 * What a renderer can draw, for a backend that can't do everything (e.g. one
 * without compute shaders). Render modules and the editor skip what it lacks
 * rather than ask for it; the renderer ignores such draws anyway.
 */
struct RendererCapabilities
{
  /** Multisampled edges. */
  bool antiAliasing = true;
  /** DepthOfFieldSettings. */
  bool depthOfField = true;
  /** drawGrass(), whose blades a compute pass grows. */
  bool grass = true;
  /** Materials with a compiled graph shader. */
  bool materialGraphs = true;
  /** PointLight::castsShadow. */
  bool pointLightShadows = true;
  /** Bloom. */
  bool postEffects = true;
  /** The most cascades the sun's shadow may have. */
  uint32_t sunShadowCascades = 4;
};

/**
 * Backend-agnostic renderer: the contract RenderSystem draws through (for
 * flat, isometric and 3D games alike), and the seam a second graphics API
 * plugs into (WebGpuRenderer today).
 *
 * A frame is beginFrame(), any number of drawMesh(), then endFrame(), which
 * renders the sun's shadow map and the lit scene into the backend's current
 * target.
 */
class IRenderer
{
public:
  virtual ~IRenderer() = default;

  /**
   * Film a camera feed this frame: `view` drawn into `into` (a RenderTexture's,
   * UiTexture::gpu) with the frame's light, shadows and sky, from the draws'
   * feedInstances (MeshBatch) and the frame's grass. Between beginFrame() and
   * the draws. A backend that can't draws nothing (the picture stays as it
   * was).
   */
  inline virtual void beginFeed(const FeedView& view, const UiTexture& into)
  {
    (void)view;
    (void)into;
  }

  /** Start a frame. Draws issued before this are ignored. */
  virtual void beginFrame(const FrameParams& frame) = 0;

  /** What it can draw. Everything, unless a backend says otherwise. */
  inline virtual RendererCapabilities capabilities() const { return {}; }

  /**
   * Upload the ground a grass field grows on (see grass.h), to draw with
   * drawGrass(). Its maps start unpainted, and nothing's flattened.
   * @return a handle, or an invalid one if the ground is empty or the upload
   * failed.
   */
  virtual GrassHandle createGrass(const GrassGround& ground) = 0;

  /**
   * Upload a material (and its textures) for objects to use in place of a
   * mesh section's own (see MeshBatch::materials).
   *
   * @return a handle, or an invalid handle if the upload failed.
   */
  virtual MaterialHandle createMaterial(const MeshMaterial& material) = 0;

  /**
   * Upload a mesh to the GPU.
   *
   * @return a handle for drawing it, or an invalid handle if the mesh is empty
   * or the upload failed.
   */
  virtual MeshHandle createMesh(const MeshData& mesh) = 0;

  /**
   * A copy of a skinned mesh (one made from MeshData with a skin) that
   * deforms by its own pose (setSkinPose()): one per character drawing it.
   * It draws like any mesh, with the original's sections and materials, in
   * every pass; destroyMesh() frees it. Until it's posed it draws as bound
   * (the original's vertices).
   *
   * @return its handle, or an invalid one if `mesh` isn't skinned or the
   * backend can't skin (it then draws the original, undeformed)
   */
  inline virtual MeshHandle createSkinnedMesh(MeshHandle mesh)
  {
    (void)mesh;
    return {};
  }

  /** Free a grass field. Unknown or invalid handles are ignored. */
  virtual void destroyGrass(GrassHandle grass) = 0;

  /** Free a material. Unknown or invalid handles are ignored. */
  virtual void destroyMaterial(MaterialHandle material) = 0;

  /** Free a mesh. Unknown or invalid handles are ignored. */
  virtual void destroyMesh(MeshHandle mesh) = 0;

  /** Queue a grass field (its blades in view, thinning with distance). */
  virtual void drawGrass(const GrassBatch& batch) = 0;

  /**
   * Queue debug lines (see DebugLines): each pair of vertices a line, drawn
   * in the scene with what's opaque (hidden behind what's in front of it),
   * a pixel wide, in its own colour (not lit, and kept as seen through the
   * frame's exposure). All of a frame's in one draw. The span need only live
   * until the call returns. A backend without them draws none.
   */
  inline virtual void drawLines(std::span<const DebugLineVertex> vertices)
  {
    (void)vertices;
  }

  /** Queue one mesh's instances. The spans need only live until the call
   * returns. */
  virtual void drawMesh(const MeshBatch& batch) = 0;

  /**
   * Queue UI to draw over the finished frame (after bloom and depth of
   * field), back to front. Its textures must live until endFrame().
   */
  virtual void drawUi(const UiDrawList& list) = 0;

  /** Render everything queued since beginFrame(). */
  virtual void endFrame() = 0;

  /**
   * Whether nothing it draws is ever seen: a renderer that only stands in for
   * one (NullRenderer, in a headless run). Visual-only work may then be
   * skipped; gameplay never depends on it.
   * @return whether it's headless
   */
  inline virtual bool headless() const { return false; }

  /**
   * Whether what's drawn with it is presented: it isn't headless, or a
   * headless run presents anyway (debugFeatures::presentHeadless()). Where
   * nothing's presented, the engine skips what's only seen: presentation
   * systems (System::presentation()), and render modules' updates and drawing.
   * @return whether it's presented
   */
  inline bool presents() const
  {
    return !headless() || debugFeatures::presentHeadless();
  }

  /**
   * Name a mesh, for tools: what a GPU capture or a timing row shows it as,
   * and what debug switches pick meshes by (see the renderer's measuring
   * switches). A renderer may ignore it.
   * @param mesh the mesh (unknown or invalid handles are ignored)
   * @param name its name, e.g. the mesh library's
   */
  inline virtual void setMeshName(MeshHandle mesh, std::string_view name)
  {
    (void)mesh;
    (void)name;
  }

  /**
   * A skinned copy's pose: its palette (a matrix a joint of its skin, see
   * skinPalette()) and the bounds it has posed (its own space), shown from
   * the next frame it's drawn in. Its vertices are deformed only in frames
   * it's drawn in after a new pose.
   */
  inline virtual void setSkinPose(MeshHandle skinned,
                                  std::span<const glm::mat4> palette,
                                  const Aabb& bounds)
  {
    (void)skinned;
    (void)palette;
    (void)bounds;
  }

  /**
   * How the ground drawn with a terrain material is deformed (see
   * DeformationModule): its window of the map, its patch's material (drawn
   * displaced near the camera; the material itself is cut away under it and
   * parallax-mapped beyond) and the ground under the patch, kept with the
   * material through its updates until set again (empty: none). The
   * window's texels are written with writeTerrainDeformation(); they start
   * flat. Ignored for other materials.
   */
  inline virtual void
  setTerrainDeformation(MaterialHandle material,
                        const TerrainDeformation& deformation)
  {
    (void)material;
    (void)deformation;
  }

  /**
   * Where water stands on the ground drawn with a terrain material (see
   * PuddleModule and puddles.h): the window to find it in, the ground under
   * it and its settings, kept with the material through its updates until
   * set again (empty: none). The renderer finds the puddles again (on the
   * GPU) when they change, or the material's deformation window moves.
   * Ignored for other materials.
   */
  inline virtual void setTerrainPuddles(MaterialHandle material,
                                        const TerrainPuddles& puddles)
  {
    (void)material;
    (void)puddles;
  }

  /** Edge length of the square sun shadow map, in texels. */
  virtual uint32_t shadowMapResolution() const = 0;

  /**
   * Whether a UI drew from GPU-drawn texture `id` (UiTexture::gpu) in the
   * last couple of frames: a camera feed's filmed only while it's shown.
   */
  inline virtual bool textureShown(uint32_t id) const
  {
    (void)id;
    return false;
  }

  /**
   * The field grows on another ground now (a big mesh's grass, as its window
   * moves with the camera): its maps and trample map are kept until updated
   * (over the new grid), and so is its room for blades. An empty ground is
   * ignored.
   */
  virtual void updateGrassGround(GrassHandle grass,
                                 const GrassGround& ground) = 0;

  /**
   * Part of the field's maps changed (or all of them, over a new grid: then
   * `image` covers all of it).
   */
  virtual void updateGrassMaps(GrassHandle grass,
                               const GrassMapsImage& image) = 0;

  /** Where the field's grass is flattened now (until the next update). */
  virtual void updateGrassTrample(GrassHandle grass,
                                  const GrassTrampleImage& image) = 0;

  /**
   * The field it grows by (GrassVigourField; empty: none), with its batch's
   * GrassVigourSettings. A backend without it grows grass as its maps say.
   */
  inline virtual void updateGrassVigour(GrassHandle /*grass*/,
                                        const GrassVigourImage& /*image*/)
  {
  }

  /** Change a material in place: everything drawn with it changes. */
  virtual void updateMaterial(MaterialHandle handle,
                              const MeshMaterial& material) = 0;

  /**
   * A texture's pixels changed in a rectangle (`from` inclusive, `to`
   * exclusive): show them, on every material using it. For textures edited
   * as a game or the editor runs (a terrain's splat map being painted); only
   * those uploaded without mipmaps (splat maps) change; others keep what they
   * showed until a material using them is made again. Nothing if the
   * texture isn't uploaded.
   */
  inline virtual void
  updateTexture(const std::shared_ptr<const TextureData>& texture,
                glm::ivec2 from,
                glm::ivec2 to)
  {
    (void)texture;
    (void)from;
    (void)to;
  }

  /** Size of the render target in pixels; zero while minimised. */
  virtual glm::ivec2 viewportSize() const = 0;

  /**
   * One tile of a terrain material's deformation window (setTerrainDeformation
   * first): DeformationMap::TILE square from world texel `from` (a multiple
   * of the tile), as half floats (DeformationMap::halves()).
   */
  inline virtual void writeTerrainDeformation(MaterialHandle material,
                                              glm::ivec2 from,
                                              std::span<const uint16_t> halves)
  {
    (void)material;
    (void)from;
    (void)halves;
  }
};

} // namespace sfs
