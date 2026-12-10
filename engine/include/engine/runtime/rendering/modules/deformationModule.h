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
  void setHost(RenderModuleHost<RenderContext>& host) override
  {
    m_host = &host;
  }
  void update(double deltaTime) override;

  // The patch: half its size; its finest spacing (doubling with each of
  // PATCH_RINGS rings); the band inside its edge where it hands over to
  // parallax; and how far from the camera its centre goes, at most.
  static constexpr int PATCH_CELLS = 64; // a ring's cells from its middle
  static constexpr int PATCH_RINGS = 4;
  static constexpr float PATCH_SPACING = 0.04f;
  static constexpr float PATCH_HALF =
      PATCH_SPACING * PATCH_CELLS * (1 << (PATCH_RINGS - 1));
  static constexpr float PATCH_BAND = 4.0f;
  static constexpr float REACH = 24.0f;
  // The window of the map on the GPU, texels square (2048 at 3 cm: 61 m).
  static constexpr int WINDOW_TEXELS = 2048;
  // The ground under the patch, as the GPU reads it: texels square, and
  // their size.
  static constexpr int GROUND_TEXELS = 256;
  static constexpr float GROUND_TEXEL = 0.5f;
  // Seconds between telling the puddles the ground's changed (they're found
  // again on the GPU).
  static constexpr double PUDDLE_INTERVAL = 0.5;

protected:
  bool rebuildsEveryFrame() const override { return true; }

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

  // The patch's rings, made once.
  void buildPatchMesh();
  // Draws a surface drawn with `material` (`look` its data): its window of
  // the map sent to the GPU, and its patch.
  void draw(const RenderContext& context,
            MaterialHandle material,
            const MeshMaterial& look,
            DeformableSurfaceComponent& surface,
            Drawn& drawn);
  // An entity's key in m_drawn: ids are reused once an entity's gone, so the
  // generation tells them apart.
  static uint64_t keyOf(const Entity& entity);
  // Where the patch goes this frame (world XY), from the camera.
  static glm::vec2 patchCenterFor(const Camera& camera, float ground);
  // Whether two deformations sent to the GPU are the same.
  static bool sameDeformation(const TerrainDeformation& a,
                              const TerrainDeformation& b);
  // Sends one of a map's tiles to its window on the GPU.
  void upload(const DeformationMap& map, const Drawn& drawn, glm::ivec2 tile);

  // What's drawn of each deformable surface, by keyOf() its entity.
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
