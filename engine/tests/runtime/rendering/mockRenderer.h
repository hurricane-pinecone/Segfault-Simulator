#pragma once

#include "engine/core/rendering/debugLines.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/lighting.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/projectedDecal.h"
#include "engine/core/rendering/stains.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/nullRenderer.h"
#include "engine/runtime/rendering/uiDraw.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfs::testing3d
{

// A NullRenderer that also records what the render system hands it, as a
// renderer that's seen (not headless, unless headlessRun); no GPU is
// touched.
class MockRenderer : public sfs::NullRenderer
{
public:
  struct Batch
  {
    MeshHandle mesh;
    std::size_t instances = 0;
    std::size_t shadowInstances = 0;
    std::vector<MaterialHandle> materials;
    std::size_t lightShadowInstances = 0;
    bool together = false;
    std::size_t feedInstances = 0;
  };
  struct MapUpdate
  {
    GrassHandle grass;
    GrassGrid grid;
    glm::ivec2 from, to;
    std::vector<uint8_t> shape; // coverage, length, 0, 0 a texel
  };
  struct TrampleUpdate
  {
    GrassHandle grass;
    glm::ivec2 size;
  };
  struct StainBatch
  {
    uint32_t layer = 0;
    std::vector<uint32_t> cleared;
    std::vector<StainStamp> stamps;
  };
  struct GroundUpdate
  {
    GrassHandle grass;
    GrassGrid grid;
  };
  // Whether it has a decal atlas; the sizes it was made at, and what was
  // written to it.
  struct AtlasWrite
  {
    uint32_t page = 0;
    uint32_t level = 0;
    glm::uvec4 at{0};
    uint32_t width = 0;
    uint32_t height = 0;
  };

  // Camera feeds: the textures a UI showed (as the test says), and this
  // frame's feed (none: nothing filmed).
  void beginFeed(const FeedView& view, const UiTexture& into) override
  {
    feed = view;
    feedInto = into.id;
  }

  void beginFrame(const FrameParams& params) override
  {
    frame = params;
    lights.assign(params.pointLights.begin(), params.pointLights.end());
    decals.assign(params.decals.begin(), params.decals.end());
    batches.clear();
    feed.reset();
    drawn.clear();
    grassDrawn.clear();
    uiDrawn.clear();
    linesDrawn.clear();
    ++frames;
  }

  bool createDecalAtlas(uint32_t size) override
  {
    if (!hasDecalAtlas)
      return false;

    decalAtlasSizes.push_back(size);
    return true;
  }

  GrassHandle createGrass(const GrassGround& ground) override
  {
    const GrassHandle handle = NullRenderer::createGrass(ground);

    if (handle.valid())
      liveGrass[handle.id] = ground.groundTexels();

    return handle;
  }

  MaterialHandle createMaterial(const MeshMaterial& material) override
  {
    const MaterialHandle handle = NullRenderer::createMaterial(material);
    liveMaterials.push_back(handle.id);
    return handle;
  }

  MeshHandle createMesh(const MeshData& mesh) override
  {
    const MeshHandle handle = NullRenderer::createMesh(mesh);

    if (handle.valid())
      live.push_back(handle.id);

    return handle;
  }

  uint32_t createStainLayer(const StainLayerSettings& settings) override
  {
    stainLayers.push_back(settings);
    return static_cast<uint32_t>(stainLayers.size());
  }

  void destroyGrass(GrassHandle grass) override { liveGrass.erase(grass.id); }

  void destroyMaterial(MaterialHandle material) override
  {
    liveMaterials.erase(
        std::remove(liveMaterials.begin(), liveMaterials.end(), material.id),
        liveMaterials.end());
  }

  void destroyMesh(MeshHandle mesh) override
  {
    live.erase(std::remove(live.begin(), live.end(), mesh.id), live.end());
  }

  void destroyStainLayer(uint32_t) override { ++stainLayersDestroyed; }

  void drawGrass(const GrassBatch& batch) override
  {
    grassDrawn.push_back(batch);
  }

  void drawLines(std::span<const DebugLineVertex> vertices) override
  {
    linesDrawn.insert(linesDrawn.end(), vertices.begin(), vertices.end());
  }

  void drawMesh(const MeshBatch& batch) override
  {
    batches.push_back({batch.mesh,
                       batch.instances.size(),
                       batch.shadowInstances.size(),
                       {batch.materials.begin(), batch.materials.end()},
                       batch.lightShadowInstances.size(),
                       batch.together,
                       batch.feedInstances.size()});
    drawn.insert(drawn.end(), batch.instances.begin(), batch.instances.end());
  }

  void drawUi(const UiDrawList& list) override
  {
    uiDrawn.clear();
    list.forEach([&](const UiQuad& quad) { uiDrawn.push_back(quad); });
  }

  bool headless() const override { return headlessRun; }

  void setMeshName(MeshHandle mesh, std::string_view name) override
  {
    names[mesh.id] = name;
  }

  void stampStains(uint32_t layer, const StainUpdate& update) override
  {
    stainBatches.push_back({layer,
                            {update.cleared.begin(), update.cleared.end()},
                            {update.stamps.begin(), update.stamps.end()}});
  }

  bool textureShown(uint32_t id) const override
  {
    return std::find(shown.begin(), shown.end(), id) != shown.end();
  }

  void updateGrassGround(GrassHandle grass, const GrassGround& ground) override
  {
    if (liveGrass.contains(grass.id) && !ground.empty())
    {
      liveGrass[grass.id] = ground.groundTexels();
      groundUpdates.push_back({grass, ground.grid()});
    }
  }

  void updateGrassMaps(GrassHandle grass, const GrassMapsImage& image) override
  {
    if (liveGrass.contains(grass.id))
      mapUpdates.push_back(
          {grass,
           image.grid,
           image.from,
           image.to,
           std::vector<uint8_t>(image.shape.begin(), image.shape.end())});
  }

  void updateGrassTrample(GrassHandle grass,
                          const GrassTrampleImage& image) override
  {
    if (liveGrass.contains(grass.id))
      trampleUpdates.push_back({grass, image.size});
  }

  void updateMaterial(MaterialHandle, const MeshMaterial&) override
  {
    ++materialUpdates;
  }

  void writeDecalAtlas(uint32_t page,
                       uint32_t level,
                       glm::uvec4 at,
                       const TextureData& image) override
  {
    decalAtlasWrites.push_back({page, level, at, image.width, image.height});
  }

  std::vector<uint32_t> shown;
  // Whether it stands in for a headless run's renderer, presenting nothing.
  bool headlessRun = false;
  std::optional<FeedView> feed;
  uint32_t feedInto = 0;

  std::vector<uint32_t> live;
  std::map<uint32_t, std::string> names; // setMeshName()'s, by handle
  std::vector<uint32_t> liveMaterials;
  int materialUpdates = 0;
  FrameParams frame;
  std::vector<PointLight> lights;
  std::vector<ProjectedDecal> decals; // this frame's
  bool hasDecalAtlas = true;
  std::vector<uint32_t> decalAtlasSizes;
  std::vector<AtlasWrite> decalAtlasWrites;
  std::vector<Batch> batches;
  std::vector<MeshInstance> drawn; // every lit instance this frame
  int frames = 0;

  std::map<uint32_t, std::size_t> liveGrass;   // ground texels, by handle
  std::vector<GrassBatch> grassDrawn;          // this frame
  std::vector<UiQuad> uiDrawn;                 // this frame's UI
  std::vector<DebugLineVertex> linesDrawn;     // this frame's debug lines
  std::vector<MapUpdate> mapUpdates;           // all of them
  std::vector<TrampleUpdate> trampleUpdates;   // all of them
  std::vector<GroundUpdate> groundUpdates;     // all of them
  std::vector<StainBatch> stainBatches;        // all of them
  std::vector<StainLayerSettings> stainLayers; // created, by id - 1
  int stainLayersDestroyed = 0;
};

} // namespace sfs::testing3d
