#pragma once

#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace sfs
{

class IRenderer;
class MeshLibrary;
class Registry;
struct MeshMaterial;

/**
 * Render module that draws deformable surfaces pressed in as they are: each
 * entity with a DeformableSurfaceComponent the DeformationSystem found
 * deformable (drawn with a terrain material that's TerrainMaterial::
 * deformable), from its DeformationMap. It changes no map: the
 * DeformationSystem presses them, and game code changes them through the
 * `deformation()` facility.
 *
 * It's drawn as real geometry near the camera: a patch of fine rings (4 cm
 * between vertices at its middle, coarser outwards, PATCH_HALF either side)
 * around where the view meets the ground (at most REACH from the camera),
 * displaced on the GPU by a window of the map (WINDOW_TEXELS square,
 * wrapping, so moving it only uploads what comes into it), with the
 * surface's own mesh cut away under it. Out to the window's edge, the rest of
 * the ground is parallax-mapped, cross-fading with the patch over a band
 * inside its edge. Normals, shadows and the puddles follow the pressed ground:
 * where it's pressed in, its puddles (PuddleModule) are found with it (on the
 * GPU, from its window), so ruts fill with water after rain.
 *
 * Where nothing is presented (a headless run) it does nothing at all.
 */
class DeformationModule : public CommandModule<RenderContext, MeshDrawCommand>
{
public:
  /**
   * A module drawing through a renderer.
   * @param renderer the renderer, which keeps each surface's window
   */
  explicit DeformationModule(IRenderer& renderer);
  DeformationModule(const DeformationModule&) = delete;
  ~DeformationModule() override;
  DeformationModule& operator=(const DeformationModule&) = delete;

  void computeCommands(const RenderContext& context) override;
  void init(const ModuleInit& m) override;
  void setHost(RenderModuleHost<RenderContext>& host) override;
  void update(double deltaTime) override;

  /** A ring of the patch's cells from its middle to its edge. */
  static constexpr int PATCH_CELLS = 64;
  /** The patch's rings, each twice the last's spacing and size. */
  static constexpr int PATCH_RINGS = 4;
  /** The patch's finest spacing (its first ring's), world units. */
  static constexpr float PATCH_SPACING = 0.04f;
  /** Half the patch's size, world units. */
  static constexpr float PATCH_HALF =
      PATCH_SPACING * PATCH_CELLS * (1 << (PATCH_RINGS - 1));
  /** The band inside its edge where it hands over to parallax, world units. */
  static constexpr float PATCH_BAND = 4.0f;
  /** The farthest its centre goes from the camera, world units. */
  static constexpr float REACH = 24.0f;
  /** The window of the map on the GPU, texels square (2048 at 3 cm: 61 m). */
  static constexpr int WINDOW_TEXELS = 2048;
  /** The ground under the patch as the GPU reads it, texels square. */
  static constexpr int GROUND_TEXELS = 256;
  /** World units across a texel of the ground under the patch. */
  static constexpr float GROUND_TEXEL = 0.5f;
  /**
   * Seconds between telling the puddles the ground's changed (they're found
   * again on the GPU).
   */
  static constexpr double PUDDLE_INTERVAL = 0.5;

protected:
  inline bool rebuildsEveryFrame() const override { return true; }

private:
  // What's drawn of a deformable surface, and what the GPU has of it.
  struct Drawn
  {
    Entity entity;
    // Drawn with (given its deformation), and its patch's copy of it.
    MaterialHandle material;
    MaterialHandle patch;
    std::shared_ptr<const MeshMaterial> patchMadeFrom;
    // What the GPU has: the window, and the ground under the patch, laid from
    // `laidFrom`.
    bool windowed = false;
    glm::ivec2 windowFrom{0};
    std::shared_ptr<const std::vector<glm::vec4>> ground;
    std::shared_ptr<const GroundSurface> laidFrom;
    glm::vec2 groundOrigin{0.0f};
    glm::vec2 patchCenter{0.0f};
    TerrainDeformation sent;
    // Its puddles want finding again.
    bool reshaped = false;
    double sincePuddles = 0.0;
    bool seen = false; // this frame
  };

  // One of the patch's rings (`ring` from its middle, 0 a full square) added
  // to `mesh`; its first vertex.
  static uint32_t addPatchRing(MeshData& mesh, int ring);
  // The skirt hung under the patch's last ring (its first vertex `first`,
  // `spacing` apart).
  static void addPatchSkirt(MeshData& mesh, uint32_t first, float spacing);
  // The patch's rings, made once.
  void buildPatchMesh();
  // Draws a surface drawn with `material` (`look` its data): its window of
  // the map sent to the GPU, and its patch.
  void draw(const RenderContext& context,
            MaterialHandle material,
            const MeshMaterial& look,
            DeformableSurfaceComponent& surface,
            Drawn& drawn);
  // The patch's draw command, at `patchCenter`.
  void drawPatch(const RenderContext& context,
                 const DeformableSurfaceComponent& surface,
                 glm::vec2 patchCenter,
                 const Drawn& drawn);
  // Drawn with another material now (a style's variant): its deformation
  // goes over to it, sent afresh.
  void handOver(MaterialHandle material, Drawn& drawn);
  // The ground under the patch (drawn.ground), laid again once the patch has
  // moved a good way.
  static void layGroundUnder(const GroundSurface& ground,
                             glm::vec2 patchCenter,
                             Drawn& drawn);
  // Where the patch goes this frame (world XY), from the camera over `ground`.
  static glm::vec2 patchCenterFor(const Camera& camera,
                                  const GroundSurface& ground);
  // Adds a vertex of the patch to `mesh`: at `at`, its stitch (uv), and the
  // spacing it's smoothed over (its normal's length; down for the skirt).
  static uint32_t patchVertex(MeshData& mesh,
                              glm::vec2 at,
                              glm::vec2 stitch,
                              bool skirt,
                              float smoothing);
  // The patch's material, a copy of the terrain's as drawn (`look`), made
  // again when that changes; false if there's none.
  bool readyPatchMaterial(const MeshMaterial& look, Drawn& drawn);
  // The index of a ring's vertex (i, j from its middle; `first` its first).
  static uint32_t ringVertex(uint32_t first, int i, int j);
  // The surface's deformation, its window from `from`, sent to the GPU when
  // it's changed.
  void sendDeformation(MaterialHandle material,
                       const DeformationMap& map,
                       glm::ivec2 from,
                       glm::vec2 patchCenter,
                       Drawn& drawn);
  // Sends one of a map's tiles to its window on the GPU.
  void upload(const DeformationMap& map, const Drawn& drawn, glm::ivec2 tile);
  // Sends the window's tiles from `from`: those come into it (all of them,
  // the first time), and those changed in it (m_changed).
  void
  uploadWindow(const DeformationMap& map, glm::ivec2 from, const Drawn& drawn);
  // Where the view meets the ground at height `ground` (world XY), at most
  // REACH from the camera.
  static glm::vec2 viewOnGround(const Camera& camera, float ground);
  // The first texel of the window round the patch (whole tiles).
  static glm::ivec2 windowFrom(const DeformationMap& map,
                               glm::vec2 patchCenter);

  // Scratch: a surface's tiles changed since it was last drawn.
  std::vector<glm::ivec2> m_changed;
  // What's drawn of each deformable surface, by its entity's key
  // (Entity::getKey()).
  std::unordered_map<uint64_t, Drawn> m_drawn;
  std::vector<uint16_t> m_halves; // scratch: a tile's
  RenderModuleHost<RenderContext>* m_host = nullptr;
  MeshLibrary* m_meshes = nullptr; // the frame's
  // Measuring switch (a debug feature): no patch, the ground's parallax only
  // (SFS_DEFORMATION_NO_PATCH). Read as it's set up (init()).
  bool m_noPatch = false;
  MeshHandle m_patchMesh;
  Registry* m_registry = nullptr;
  IRenderer& m_renderer;
};

} // namespace sfs
