#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrainDeformation.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/markGatherer.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace sfs
{

class AssetStore;
class GroundSurface;
class IRenderer;
class MeshLibrary;
class Registry;
struct MeshMaterial;

/**
 * Render module that marks and draws ground that gives: each entity drawn with
 * a terrain material that's TerrainMaterial::deformable. Tyres leave tracks,
 * tines furrows, feet prints: whatever a DeformerComponent's meshes press
 * (MarkGatherer), and what a game asks through the `ground()` facility
 * (GroundMark). Marks are only seen; what a game plays by is the ground's own
 * state (GroundComponent), and where nothing is presented (a headless run)
 * this does nothing at all.
 *
 * The marks are made on a worker, one job at a time (GroundMarks), a moment
 * behind what makes them, so however much is pressed no frame waits for it.
 *
 * They're drawn as real geometry near the camera: a patch of fine rings (4 cm
 * between vertices at its middle, coarser outwards, PATCH_HALF either side)
 * around where the view meets the ground (at most REACH from the camera, and
 * its height), displaced on the GPU by nested windows of the marks
 * (GroundMarks::LEVELS, each coarser and wider), with the surface's own mesh
 * cut away under it. Out to the widest window's edge the rest of the ground is
 * parallax-mapped, cross-fading with the patch over a band inside its edge.
 * Normals, shadows and the puddles follow the pressed ground: its puddles
 * (PuddleModule) are found with it, so ruts fill with water after rain.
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
  /**
   * The patch is drawn while its finest triangles are this many pixels across
   * or more: smaller ones cost far more than they show.
   */
  static constexpr float PATCH_LEAST_PIXELS = 3.0f;
  /**
   * And shows all its displacement from this many: between the two it hands
   * over to parallax.
   */
  static constexpr float PATCH_FULL_PIXELS = 6.0f;
  /**
   * The farthest its centre goes from the camera, world units, besides how
   * high up the camera is.
   */
  static constexpr float REACH = 10.0f;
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
  // A deformable surface: its marks, and what the GPU has of them.
  struct Drawn
  {
    Entity entity;
    // Its mesh's top surface as placed, and what it was laid from.
    std::shared_ptr<const GroundSurface> surface;
    uint32_t mesh = 0;
    glm::mat4 model{1.0f};
    // Its marks (the job's while there's one), and what's to be done to them
    // by the next.
    std::shared_ptr<GroundMarks> marks;
    AsyncResult<GroundMarks::Shown> job;
    std::vector<MarkStep> steps;
    uint64_t taken = 0; // how many jobs there have been
    // What the last job showed, all but its blocks.
    GroundMarks::Shown shown;
    bool any = false; // whether there's been a job
    // The GPU's windows are flat and new, whatever the last job showed: all of
    // them wants sending.
    bool fresh = true;
    // Drawn with (given its deformation), and its patch's copy of it.
    MaterialHandle material;
    MaterialHandle patch;
    std::shared_ptr<const MeshMaterial> patchMadeFrom;
    // The ground under the patch, laid from `laidFrom`.
    std::shared_ptr<const std::vector<glm::vec4>> ground;
    std::shared_ptr<const GroundSurface> laidFrom;
    glm::vec2 groundOrigin{0.0f};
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
  // Draws a surface drawn with `look`: its deformation as the last job left
  // it, and its patch.
  void
  draw(const RenderContext& context, const MeshMaterial& look, Drawn& drawn);
  // The patch's draw command, at `patchCenter`.
  void drawPatch(const RenderContext& context,
                 glm::vec2 patchCenter,
                 const Drawn& drawn);
  // The scene's deformable surfaces, laid (m_drawn), each with its look
  // (m_looks).
  void findSurfaces();
  // A job that's done: what it found the GPU is missing, sent.
  void finish(Drawn& drawn);
  // What's been asked of the marks and pressed into them since the last frame
  // (Drawn::steps).
  void gather();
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
  // How much of the patch's displacement shows (0..1), by how many pixels
  // across its finest triangles are from the camera: 0, and it isn't drawn.
  static float patchShownFrom(const RenderContext& context,
                              const GroundSurface& ground,
                              glm::vec2 patchCenter);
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
  // The next job, if there's anything for one to do.
  void submit(const RenderContext& context, Drawn& drawn);
  // Where the view meets the ground at height `ground` (world XY), at most
  // REACH and the camera's height from it.
  static glm::vec2 viewOnGround(const Camera& camera, float ground);

  AssetStore* m_assets = nullptr;
  // What's drawn of each deformable surface, by its entity's key
  // (Entity::getKey()).
  std::unordered_map<uint64_t, Drawn> m_drawn;
  MarkGatherer m_gatherer;
  std::vector<MarkGatherer::Ground> m_grounds; // scratch: those marked
  RenderModuleHost<RenderContext>* m_host = nullptr;
  MeshLibrary* m_meshes = nullptr; // the frame's
  // What each surface seen this frame is drawn with, by its key.
  std::unordered_map<uint64_t, const MeshMaterial*> m_looks;
  // Measuring switch (a debug feature): deformers press nothing
  // (SFS_DEFORMATION_NO_PRESS).
  bool m_noPress = false;
  // Measuring switch (a debug feature): no patch, the ground's parallax only
  // (SFS_DEFORMATION_NO_PATCH). Read as it's set up (init()).
  bool m_noPatch = false;
  MeshHandle m_patchMesh;
  Registry* m_registry = nullptr;
  IRenderer& m_renderer;
};

} // namespace sfs
