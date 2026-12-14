#include "../../testHarness.h"
#include "engine/core/components/decalProjectorComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/particles/decal.h"
#include "engine/core/rendering/decalAtlas.h"
#include "engine/core/rendering/projectedDecal.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/framePlan.h"
#include "engine/runtime/rendering/modules/decalModule.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/sceneManager/scene.h"
#include "mockRenderer.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace sfs;
using sfs::testing3d::MockRenderer;

namespace
{
// A 3D scene drawing marks.
struct Harness
{
  AssetStore store;
  MockRenderer renderer;
  Scene scene{0, SceneBackends{.assetStore = store, .renderer = &renderer}};
  RenderSystem& system = scene.addSystem<RenderSystem>(renderer);
  DecalModule& decals = system.withModule<DecalModule>(store, &renderer);

  void frame(double seconds = 0.0)
  {
    scene.update(seconds);
    scene.render();
  }
};

// A mark projected onto a wall facing +x, 1 m off the ground.
DecalSpawn onWall()
{
  DecalSpawn spawn;
  spawn.worldPos = {2.0f, 0.0f};
  spawn.elevation = 1.0f;
  spawn.facing = {1.0f, 0.0f, 0.0f};
  spawn.size = {0.5f, 0.5f};
  spawn.depth = 0.4f;
  spawn.color = glm::vec4(1.0f);
  return spawn;
}

glm::vec3 middleOf(const ProjectedDecal& decal)
{
  return glm::vec3(decal.boxToWorld[3]);
}
} // namespace

int main()
{
  TEST("a mark with depth should be projected: its box where it landed, "
       "facing out of the surface, its image in the atlas")
  {
    Harness h;
    h.decals.addDecal(onWall());
    h.frame();

    CHECK(h.decals.projectedCount() == 1u);
    CHECK(h.renderer.drawn.empty()); // not drawn flat
    CHECK(h.renderer.decals.size() == 1u);
    CHECK(h.renderer.decalAtlasSizes == std::vector<uint32_t>{2048u});
    // Its image at each of the atlas's sizes, each half the last.
    CHECK(h.renderer.decalAtlasWrites.size() == DECAL_ATLAS_LEVELS);
    bool halving = true;

    for (std::size_t i = 0; i < h.renderer.decalAtlasWrites.size(); ++i)
    {
      const auto& level = h.renderer.decalAtlasWrites[i];
      const auto& full = h.renderer.decalAtlasWrites.front();
      halving = halving && level.level == i &&
                level.width == std::max(full.width >> i, 1u) &&
                level.at.x == full.at.x >> i && level.at.y == full.at.y >> i;
    }

    CHECK(halving);

    if (h.renderer.decals.empty() || h.renderer.decalAtlasWrites.empty())
      continue;

    const ProjectedDecal& decal = h.renderer.decals.front();
    CHECK(testing::approx(
        glm::distance(middleOf(decal), {2.0f, 0.0f, 1.0f}), 0.0f));
    const glm::vec3 out(decal.boxToWorld[2]);
    CHECK(testing::approx(glm::length(out), 0.4f));
    CHECK(testing::approx(glm::normalize(out).x, 1.0f));
    CHECK(testing::approx(glm::length(glm::vec3(decal.boxToWorld[0])), 0.5f));
    // Its image's x is level on a wall.
    CHECK(testing::approx(decal.boxToWorld[0].z, 0.0f));
    const auto& write = h.renderer.decalAtlasWrites.front();
    CHECK(write.page == 0u);
    CHECK(testing::approx(decal.rect.z, write.at.z / 2048.0f));
  }

  TEST("a mark on an entity should move with it, and go with it")
  {
    Harness h;
    Entity body = h.scene.createEntity();
    body.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(2.0f, 0.0f, 0.0f)});
    h.frame();

    DecalSpawn spawn = onWall();
    spawn.follow = body;
    h.decals.addDecal(spawn);
    h.frame();
    CHECK(h.renderer.decals.size() == 1u);

    body.getComponent<TransformComponent>()->position = {5.0f, 1.0f, 0.0f};
    h.frame();
    CHECK(h.renderer.decals.size() == 1u);

    if (!h.renderer.decals.empty())
      CHECK(testing::approx(glm::distance(middleOf(h.renderer.decals.front()),
                                          {5.0f, 1.0f, 1.0f}),
                            0.0f));

    h.scene.destroyEntity(body);
    h.frame();
    CHECK(h.renderer.decals.empty());
    CHECK(h.decals.projectedCount() == 0u);
  }

  TEST("a fading projected mark should fade out and go")
  {
    Harness h;
    DecalSpawn spawn = onWall();
    spawn.fadeRate = 1.0f;
    h.decals.addDecal(spawn);
    h.frame(0.5);
    CHECK(h.renderer.decals.size() == 1u);

    if (!h.renderer.decals.empty())
      CHECK(testing::approx(h.renderer.decals.front().color.a, 0.5f));

    h.frame(0.6);
    CHECK(h.decals.projectedCount() == 0u);
    CHECK(h.renderer.decals.empty());
  }

  TEST("a projector should be projected from its entity, while it's enabled, "
       "its image placed in the atlas once")
  {
    Harness h;
    Entity sign = h.scene.createEntity();
    sign.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(0.0f, 3.0f, 1.0f)});
    DecalProjectorComponent projector;
    projector.texture = "white_dot";
    projector.size = {2.0f, 1.0f, 0.5f};
    sign.addComponent<DecalProjectorComponent>(projector);
    h.frame();
    h.frame();

    CHECK(h.renderer.decals.size() == 1u);
    CHECK(h.renderer.decalAtlasWrites.size() == DECAL_ATLAS_LEVELS);

    if (!h.renderer.decals.empty())
    {
      const ProjectedDecal& decal = h.renderer.decals.front();
      CHECK(testing::approx(
          glm::distance(middleOf(decal), {0.0f, 3.0f, 1.0f}), 0.0f));
      CHECK(testing::approx(glm::length(glm::vec3(decal.boxToWorld[0])), 2.0f));
      CHECK(testing::approx(glm::length(glm::vec3(decal.boxToWorld[2])), 0.5f));
    }

    sign.getComponent<DecalProjectorComponent>()->enabled = false;
    h.frame();
    CHECK(h.renderer.decals.empty());
  }

  TEST("a new atlas size should make the atlas again and lay its images in "
       "again")
  {
    Harness h;
    h.decals.addDecal(onWall());
    h.frame();
    h.decals.setAtlasSize(1024);
    h.frame();
    CHECK(h.renderer.decalAtlasSizes == (std::vector<uint32_t>{2048u, 1024u}));
    CHECK(h.renderer.decalAtlasWrites.size() == 2u * DECAL_ATLAS_LEVELS);
    CHECK(h.renderer.decals.size() == 1u);
  }

  TEST("without a decal atlas, a mark with depth should lie flat instead")
  {
    Harness h;
    h.renderer.hasDecalAtlas = false;
    h.decals.addDecal(onWall());
    h.frame();
    CHECK(h.decals.projectedCount() == 0u);
    CHECK(h.decals.count() == 1u);
    CHECK(h.renderer.decals.empty());
    CHECK(h.renderer.drawn.size() == 1u);
  }

  TEST("headless, a projected mark should be kept by no one")
  {
    Harness h;
    h.renderer.headlessRun = true;
    h.decals.addDecal(onWall());
    CHECK(h.decals.count() == 0u);
  }

  TEST("the plan should hand the lit pass each box's inverse, so a point in "
       "the box's middle is at its origin")
  {
    std::vector<ProjectedDecal> list(1);
    list[0].boxToWorld = glm::mat4(glm::vec4(0.0f, 2.0f, 0.0f, 0.0f),
                                   glm::vec4(-1.0f, 0.0f, 0.0f, 0.0f),
                                   glm::vec4(0.0f, 0.0f, 0.5f, 0.0f),
                                   glm::vec4(3.0f, 4.0f, 5.0f, 1.0f));
    list[0].roughness = 0.3f;
    FrameParams frame;
    frame.decals = list;
    FramePlan plan;
    plan.begin(frame);
    CHECK(plan.decals().size() == 1u);

    if (plan.decals().empty())
      continue;

    const GpuDecal& gpu = plan.decals().front();
    const glm::vec4 middle(3.0f, 4.0f, 5.0f, 1.0f);
    const glm::vec4 corner(3.0f + 0.5f, 4.0f + 1.0f, 5.0f + 0.25f, 1.0f);
    CHECK(testing::approx(glm::dot(gpu.toBox[0], middle), 0.0f));
    CHECK(testing::approx(glm::dot(gpu.toBox[1], middle), 0.0f));
    CHECK(testing::approx(glm::dot(gpu.toBox[2], middle), 0.0f));
    CHECK(testing::approx(glm::dot(gpu.toBox[0], corner), 0.5f));
    CHECK(testing::approx(glm::dot(gpu.toBox[1], corner), -0.5f));
    CHECK(testing::approx(glm::dot(gpu.toBox[2], corner), 0.5f));
    CHECK(testing::approx(gpu.params.x, 0.3f));
  }

  return testing::report("projectedDecalsTests");
}
