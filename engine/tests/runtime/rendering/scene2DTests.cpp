#include "../../testHarness.h"
#include "engine/core/components/cameraComponent.h"
#include "engine/core/components/pointLightComponent.h"
#include "engine/core/components/spriteComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/particles/decal.h"
#include "engine/core/particles/particleEffect.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/types/blendMode.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/modules/decalModule.h"
#include "engine/runtime/rendering/modules/particleModule.h"
#include "engine/runtime/rendering/modules/spriteModule.h"
#include "engine/runtime/rendering/picking.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/rendering/space2D.h"
#include "engine/runtime/sceneManager/scene.h"
#include "mockRenderer.h"

#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <string>
#include <vector>

using namespace sfs;
using sfs::testing3d::MockRenderer;

namespace
{
// A 2D game's scene: pixels on a plane whose y runs down the screen.
struct Harness
{
  AssetStore store;
  MockRenderer renderer;
  Scene scene{0, SceneBackends{.assetStore = store, .renderer = &renderer}};
  RenderSystem& system = scene.addSystem<RenderSystem>(renderer);

  Harness()
  {
    Space2D space;
    space.yDown = true;
    system.setSpace2D(space);
    store.addWhitePixelTexture("white_pixel");
    store.addRadialTexture("white_dot", 32);
  }

  void frame(double seconds = 0.0)
  {
    scene.update(seconds);
    scene.render();
  }
};
} // namespace

int main()
{
  TEST("a flat plane should be the world's, its y flipped if it runs down")
  {
    Space2D flat;
    CHECK(testing::approx(flat.place({3.0f, 4.0f}).y, 4.0f));
    flat.yDown = true;
    CHECK(testing::approx(flat.place({3.0f, 4.0f}).y, -4.0f));
    CHECK(testing::approx(flat.place({3.0f, 4.0f}, 0.0f, 2).z, 2.0f));
  }

  TEST("an isometric grid should draw as 2:1 diamonds, nearer tiles in front")
  {
    Space2D iso;
    iso.projection = Space2D::Projection::Isometric;
    const glm::vec3 origin = iso.place({0.0f, 0.0f});
    const glm::vec3 alongX = iso.place({1.0f, 0.0f}) - origin;
    const glm::vec3 alongY = iso.place({0.0f, 1.0f}) - origin;
    CHECK(testing::approx(alongX.x, 16.0f) && testing::approx(alongX.y, -8.0f));
    CHECK(testing::approx(alongY.x, -16.0f) &&
          testing::approx(alongY.y, -8.0f));
    CHECK(iso.place({1.0f, 1.0f}).z > origin.z);
    // A unit of height lifts it up the screen.
    CHECK(testing::approx(iso.place({0.0f, 0.0f}, 1.0f).y - origin.y, 8.0f));
    // And what's drawn somewhere, at a height, is found again.
    const glm::vec2 found =
        iso.unplace(glm::vec2(iso.place({3.0f, -2.0f}, 4.0f)), 4.0f);
    CHECK(testing::approx(found.x, 3.0f) && testing::approx(found.y, -2.0f));
  }

  TEST("a sprite should be a quad of its frame where the plane puts it")
  {
    Harness h;
    h.system.withModule<SpriteModule>(h.store);
    SpriteComponent sprite;
    sprite.image = "white_pixel";
    Entity e = h.scene.createEntity();
    e.addComponent<SpriteComponent>(sprite);
    e.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{10.0f, 20.0f}, glm::vec2{4.0f, 2.0f}});
    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    const MeshInstance& quad = h.renderer.drawn.front();
    CHECK(testing::approx(quad.model[3].x, 10.0f));
    CHECK(testing::approx(quad.model[3].y, -20.0f));
    CHECK(testing::approx(quad.model[0].x, 4.0f));
    CHECK(testing::approx(quad.model[1].y, 2.0f));
    CHECK(testing::approx(quad.uvRect.z, 1.0f));
  }

  TEST("a sprite scaled negative should be mirrored, not turned away")
  {
    Harness h;
    h.system.withModule<SpriteModule>(h.store);
    h.store.addRadialTexture("glow", 8);
    Entity e = h.scene.createEntity();
    SpriteComponent sprite;
    sprite.image = "glow";
    e.addComponent<SpriteComponent>(sprite);
    e.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{1.0f, 2.0f}, glm::vec2{-1.0f, 1.0f}});
    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    const MeshInstance& quad = h.renderer.drawn.front();
    CHECK(testing::approx(quad.model[0].x, 8.0f)); // facing the camera
    CHECK(testing::approx(quad.uvRect.x, 1.0f));   // its picture flipped
    CHECK(testing::approx(quad.uvRect.z, -1.0f));
  }

  TEST("a sprite saved by image name should draw the whole image")
  {
    Harness h;
    h.system.withModule<SpriteModule>(h.store);
    h.store.addRadialTexture("glow", 8);
    Entity e = h.scene.createEntity();
    SpriteComponent sprite;
    sprite.image = "glow";
    e.addComponent<SpriteComponent>(sprite);
    e.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{1.0f, 2.0f}});
    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    const MeshInstance& quad = h.renderer.drawn.front();
    CHECK(testing::approx(quad.model[0].x, 8.0f)); // its pixels, 1 a unit
    CHECK(testing::approx(quad.uvRect.x, 0.0f));
    CHECK(testing::approx(quad.uvRect.w, 1.0f));

    // No image: nothing to draw.
    e.getComponent<SpriteComponent>()->image.clear();
    h.renderer.drawn.clear();
    h.frame();
    CHECK(h.renderer.drawn.empty());
  }

  TEST("a sprite should be tinted, and cast shadows if it says so")
  {
    Harness h;
    h.system.withModule<SpriteModule>(h.store);
    SpriteComponent sprite;
    sprite.image = "white_pixel";
    sprite.tint = glm::vec4(0.5f, 1.0f, 1.0f, 0.25f);
    Entity e = h.scene.createEntity();
    e.addComponent<SpriteComponent>(sprite);
    e.addComponent<TransformComponent>(TransformComponent{glm::vec2{0.0f}});
    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    CHECK(testing::approx(h.renderer.drawn.front().tint.x, 0.5f));
    CHECK(testing::approx(h.renderer.drawn.front().tint.w, 0.25f));
    CHECK(h.renderer.batches.size() == 1u &&
          h.renderer.batches.front().shadowInstances == 0u);

    e.getComponent<SpriteComponent>()->castsShadow = true;
    h.frame();
    CHECK(h.renderer.batches.size() == 1u &&
          h.renderer.batches.front().shadowInstances == 1u);
  }

  TEST("a child sprite should be drawn where its parent puts it")
  {
    Harness h;
    h.system.withModule<SpriteModule>(h.store);
    Entity parent = h.scene.createEntity();
    // Moved, turned a quarter (the plane's y runs down: so the other way on
    // screen) and doubled.
    parent.addComponent<TransformComponent>(TransformComponent{
        glm::vec2{100.0f, 50.0f}, glm::vec2{2.0f}, glm::radians(90.0f)});
    SpriteComponent sprite;
    sprite.image = "white_pixel";
    Entity child = h.scene.createEntity();
    child.addComponent<SpriteComponent>(sprite);
    child.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{10.0f, 0.0f}});
    hierarchy::setParent(child, parent);
    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    const MeshInstance& quad = h.renderer.drawn.front();
    // 10 along the parent's x: 20 down its turned (game) y.
    CHECK(testing::approx(quad.model[3].x, 100.0f));
    CHECK(testing::approx(quad.model[3].y, -70.0f));
    CHECK(testing::approx(glm::length(glm::vec3(quad.model[0])), 2.0f));
  }

  TEST("a click should pick a sprite where it's drawn, and a light's marker")
  {
    Harness h;
    h.system.withModule<SpriteModule>(h.store);
    h.store.addRadialTexture("glow", 8);
    Entity sprite = h.scene.createEntity();
    SpriteComponent look;
    look.image = "glow";
    sprite.addComponent<SpriteComponent>(look);
    sprite.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{10.0f, 20.0f}});
    Entity lamp = h.scene.createEntity();
    lamp.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{50.0f, 5.0f}});
    lamp.addComponent<PointLightComponent>(glm::vec3(1.0f), 1.0f, 40.0f);
    h.frame();

    // Straight down at a world point (y runs down here, so the game's y is
    // the world's -y).
    const auto at = [&](float x, float y)
    {
      Ray ray;
      ray.origin = {x, y, 100.0f};
      ray.direction = {0.0f, 0.0f, -1.0f};
      return pickEntity(h.scene, h.system.meshes(), ray, &h.system);
    };
    const auto onSprite = at(12.0f, -18.0f); // inside its 8-pixel quad
    CHECK(onSprite && onSprite->entity == sprite);
    const auto onLamp = at(50.0f, -5.0f);
    CHECK(onLamp && onLamp->entity == lamp);
    CHECK(!at(30.0f, -30.0f).has_value());
  }

  TEST("a 2D game with no camera entity should still look straight at it")
  {
    Harness h;
    h.system.camera().projection = Camera::Projection::Perspective;
    h.system.camera().pitch = 0.3f; // as a 3D view was saved
    h.system.camera().target = {7.0f, -3.0f, 0.0f};
    h.frame();

    // Over the same point (to a hair: the eye is far above the plane).
    CHECK(h.renderer.frame.cameraForward.z < -0.99f);
    CHECK(testing::approx(h.renderer.frame.cameraPosition.x, 7.0f, 0.01f));
    CHECK(testing::approx(h.renderer.frame.cameraPosition.y, -3.0f, 0.01f));
    CHECK(h.system.camera().projection == Camera::Projection::Orthographic);
  }

  TEST("a 2D game's camera and lights should be placed on its plane")
  {
    Harness h;
    Entity camera = h.scene.createEntity();
    camera.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{100.0f, 50.0f}});
    CameraComponent lens;
    lens.orthographic = true;
    camera.addComponent<CameraComponent>(lens);
    Entity lamp = h.scene.createEntity();
    lamp.addComponent<TransformComponent>(
        TransformComponent{glm::vec2{5.0f, 5.0f}});
    lamp.addComponent<PointLightComponent>(glm::vec3(1.0f), 1.0f, 40.0f);
    h.frame();

    CHECK(testing::approx(h.renderer.frame.cameraPosition.x, 100.0f));
    CHECK(testing::approx(h.renderer.frame.cameraPosition.y, -50.0f));
    CHECK(h.renderer.frame.cameraForward.z < -0.99f);
    CHECK(h.renderer.lights.size() == 1u);
    CHECK(testing::approx(h.renderer.lights[0].position.y, -5.0f));
    CHECK(h.renderer.lights[0].position.z >= 10.0f); // in front of the plane
  }

  TEST("a mark should be cut to its surface, and fade as it should")
  {
    Harness h;
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    DecalSpawn spawn;
    spawn.worldPos = {0.0f, 0.0f};
    spawn.size = {4.0f, 4.0f};
    spawn.clipMin = {-1.0f, -1.0f};
    spawn.clipMax = {1.0f, 1.0f};
    spawn.color = glm::vec4(1.0f);
    spawn.fadeRate = 1.0f; // gone in a second
    decals.addDecal(spawn);
    h.frame(0.5);

    CHECK(h.renderer.drawn.size() == 1u);

    if (h.renderer.drawn.empty())
      continue;

    const MeshInstance& mark = h.renderer.drawn.front();
    CHECK(testing::approx(glm::length(glm::vec3(mark.model[0])), 2.0f));
    CHECK(testing::approx(mark.uvRect.x, 0.25f));
    CHECK(testing::approx(mark.uvRect.z, 0.5f));
    CHECK(testing::approx(mark.tint.a, 0.5f));
    CHECK(h.renderer.batches.front().together);

    h.frame(0.6);
    CHECK(decals.count() == 0u);
  }

  TEST("in 3D a mark should lie on the ground, a hair above it")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    DecalSpawn spawn;
    spawn.worldPos = {2.0f, 3.0f};
    spawn.elevation = 1.0f;
    spawn.size = {0.5f, 0.25f};
    spawn.color = glm::vec4(1.0f);
    decals.addDecal(spawn);
    h.frame();

    CHECK(h.renderer.batches.size() == 1u);
    CHECK(h.renderer.drawn.size() == 1u);

    if (h.renderer.drawn.empty())
      continue;

    const MeshInstance& mark = h.renderer.drawn.front();
    CHECK(testing::approx(mark.model[3].x, 2.0f));
    CHECK(testing::approx(mark.model[3].y, 3.0f));
    CHECK(mark.model[3].z > 1.0f && mark.model[3].z < 1.05f);
    CHECK(testing::approx(mark.model[0].x, 0.5f)); // flat on the ground
    CHECK(testing::approx(mark.model[1].y, 0.25f));
  }

  TEST("a spot hit again and again should keep only its newest few lasting "
       "marks, each size on its own")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    DecalSpawn spawn;
    spawn.size = {0.3f, 0.3f};
    spawn.color = glm::vec4(1.0f);

    // Ten on one spot, each a little further along it: the last four stay.
    for (int i = 0; i < 10; ++i)
    {
      spawn.worldPos = {0.01f * static_cast<float>(i), 0.0f};
      decals.addDecal(spawn);
    }

    CHECK(decals.count() == 4u);
    h.frame();
    CHECK(h.renderer.drawn.size() == 4u);

    for (const MeshInstance& mark : h.renderer.drawn)
      CHECK(mark.model[3].x > 0.055f);

    // Elsewhere, a much bigger mark, and ones that fade, aren't counted with
    // them.
    spawn.worldPos = {20.0f, 20.0f};
    decals.addDecal(spawn);
    spawn.worldPos = {0.0f, 0.0f};
    spawn.size = {4.0f, 4.0f};
    decals.addDecal(spawn);
    spawn.size = {0.3f, 0.3f};
    spawn.fadeRate = 0.1f;
    decals.addDecal(spawn);
    decals.addDecal(spawn);
    CHECK(decals.count() == 8u);

    // With no limit, every one stays.
    decals.setMaxDecals(100);
    decals.setCoverage(0.0f, 0);
    spawn.fadeRate = 0.0f;

    for (int i = 0; i < 10; ++i)
      decals.addDecal(spawn);

    CHECK(decals.count() == 10u);
  }

  TEST("marks should be drawn with their surface: their own normal map and "
       "roughness, one material for each look")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    const std::string normal = "white_pixel";
    DecalSpawn spawn;
    spawn.color = glm::vec4(1.0f);
    spawn.worldPos = {0.0f, 0.0f};
    decals.addDecal(spawn);
    spawn.worldPos = {5.0f, 0.0f};
    spawn.normalTextureId = &normal;
    spawn.roughness = 0.1f;
    decals.addDecal(spawn);
    spawn.worldPos = {10.0f, 0.0f};
    decals.addDecal(spawn);
    h.frame();

    CHECK(h.renderer.batches.size() == 2u);
    CHECK(h.renderer.drawn.size() == 3u);
    float roughest = 0.0f, smoothest = 1.0f;

    for (const auto& batch : h.renderer.batches)
    {
      const MeshMaterial* material =
          batch.materials.empty()
              ? nullptr
              : h.system.meshes().materialData(batch.materials.front());
      CHECK(material != nullptr);

      if (!material)
        continue;

      roughest = std::max(roughest, material->roughness);
      smoothest = std::min(smoothest, material->roughness);
      CHECK((material->roughness < 0.5f) ==
            (material->normalTexture != nullptr));
    }

    CHECK(testing::approx(roughest, 1.0f));
    CHECK(testing::approx(smoothest, 0.1f));
  }

  TEST("a spreading mark should grow from a fifth of its size to all of it "
       "over its spread time, about its middle")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    DecalSpawn spawn;
    spawn.worldPos = {3.0f, 4.0f};
    spawn.size = {2.0f, 2.0f};
    spawn.color = glm::vec4(1.0f);
    spawn.spreadTime = 2.0f;
    decals.addDecal(spawn);
    h.frame();
    CHECK(h.renderer.drawn.size() == 1u);

    if (h.renderer.drawn.empty())
      continue;

    CHECK(testing::approx(h.renderer.drawn.front().model[0].x, 0.4f));
    h.frame(1.0);
    CHECK(testing::approx(h.renderer.drawn.front().model[0].x, 1.2f));
    h.frame(1.5);
    CHECK(testing::approx(h.renderer.drawn.front().model[0].x, 2.0f));
    CHECK(testing::approx(h.renderer.drawn.front().model[3].x, 3.0f));
    CHECK(testing::approx(h.renderer.drawn.front().model[3].y, 4.0f));
  }

  TEST("marks to merge should be stamped into a tile of the stain layer, "
       "drawn as the tile")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals =
        h.system.withModule<DecalModule>(h.store, &h.renderer);
    StainLayerSettings settings;
    settings.texel = 0.02f;
    settings.maxTiles = 4;
    decals.setStainLayer(settings);
    DecalSpawn spawn;
    spawn.worldPos = {1.0f, 1.0f};
    spawn.size = {0.5f, 0.5f};
    spawn.color = glm::vec4(0.5f, 0.0f, 0.0f, 1.0f);
    spawn.merge = true;
    decals.addDecal(spawn);
    h.frame();
    CHECK(h.renderer.stainLayers.size() == 1u);
    CHECK(h.renderer.stainBatches.size() == 1u);
    CHECK(decals.count() == 0u);
    CHECK(decals.stainTiles() == 1u);

    // Drawn where it stains (its rim round it): the cells of a tile, 0.6 m
    // each, a quad a row (columns 1 and 2 of rows 5 and 6).
    if (h.renderer.stainBatches.size() != 1u ||
        h.renderer.stainBatches[0].stamps.size() != 1u ||
        h.renderer.drawn.size() != 2u)
    {
      CHECK(false);
      continue;
    }

    // A tile is 240 texels inside a gutter of 8: 4.8 m, 5.12 m with it.
    const StainStamp& stamp = h.renderer.stainBatches[0].stamps[0];
    CHECK(h.renderer.stainBatches[0].cleared == std::vector<uint32_t>{0u});
    CHECK(testing::approx(stamp.centre.x, 1.16f / 5.12f));
    CHECK(testing::approx(stamp.centre.y, 3.96f / 5.12f));
    CHECK(testing::approx(stamp.halfU.x, 0.25f / 5.12f));
    CHECK(testing::approx(stamp.halfV.y, 0.25f / 5.12f));
    const float cellUv = 240.0f / 256.0f / 8.0f;
    const MeshInstance& row = h.renderer.drawn[0];
    CHECK(testing::approx(row.model[0].x, 1.2f));
    CHECK(testing::approx(row.model[1].y, 0.6f));
    CHECK(testing::approx(row.model[3].x, 1.2f));
    CHECK(testing::approx(row.model[3].y, 4.8f - 5.5f * 0.6f));
    CHECK(testing::approx(row.uvRect.x, 8.0f / 256.0f + cellUv));
    CHECK(testing::approx(row.uvRect.y, 8.0f / 256.0f + 5.0f * cellUv));
    CHECK(testing::approx(row.uvRect.z, 2.0f * cellUv));

    // Stamped once: the next frame stamps nothing, its cells still drawn.
    h.frame();
    CHECK(h.renderer.stainBatches.size() == 1u);
    CHECK(h.renderer.drawn.size() == 2u);
  }

  TEST("a mark to merge near a tile's edge should be stamped into the tile "
       "beside it too")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals =
        h.system.withModule<DecalModule>(h.store, &h.renderer);
    DecalSpawn spawn;
    spawn.worldPos = {4.75f, 1.0f};
    spawn.size = {0.2f, 0.2f};
    spawn.color = glm::vec4(1.0f);
    spawn.merge = true;
    decals.addDecal(spawn);
    h.frame();
    CHECK(decals.stainTiles() == 2u);
    CHECK(h.renderer.drawn.size() == 2u);

    if (h.renderer.stainBatches.size() != 1u ||
        h.renderer.stainBatches[0].stamps.size() != 2u)
    {
      CHECK(false);
      continue;
    }

    // In the second tile's space it lands left of its inside, in its gutter.
    const std::vector<StainStamp>& stamps = h.renderer.stainBatches[0].stamps;
    CHECK(stamps[0].tile != stamps[1].tile);
    CHECK(testing::approx(stamps[1].centre.x, (4.75f - 4.64f) / 5.12f));
  }

  TEST("past its most tiles, the stain layer should empty the tile stained "
       "longest ago for the next")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals =
        h.system.withModule<DecalModule>(h.store, &h.renderer);
    StainLayerSettings settings;
    settings.maxTiles = 1;
    decals.setStainLayer(settings);
    DecalSpawn spawn;
    spawn.worldPos = {1.0f, 1.0f};
    spawn.size = {0.2f, 0.2f};
    spawn.color = glm::vec4(1.0f);
    spawn.merge = true;
    decals.addDecal(spawn);
    h.frame();
    spawn.worldPos = {11.0f, 1.0f};
    decals.addDecal(spawn);
    h.frame();
    CHECK(decals.stainTiles() == 1u);
    CHECK(h.renderer.stainBatches.size() == 2u);

    if (h.renderer.stainBatches.size() != 2u || h.renderer.drawn.size() != 1u)
    {
      CHECK(false);
      continue;
    }

    CHECK(h.renderer.stainBatches[1].cleared == std::vector<uint32_t>{0u});
    CHECK(testing::approx(h.renderer.drawn[0].model[3].x, 9.6f + 2.5f * 0.6f));
  }

  TEST("a spreading mark to merge should be stamped again as it grows, and "
       "let go once grown")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals =
        h.system.withModule<DecalModule>(h.store, &h.renderer);
    DecalSpawn spawn;
    spawn.worldPos = {1.0f, 1.0f};
    spawn.size = {1.0f, 1.0f};
    spawn.color = glm::vec4(1.0f);
    spawn.spreadTime = 0.5f;
    spawn.merge = true;
    decals.addDecal(spawn);
    h.frame();
    h.frame(0.05);
    h.frame(0.1);
    h.frame(1.0);
    const std::size_t stamped = h.renderer.stainBatches.size();
    h.frame(0.2);
    CHECK(stamped == 3u);
    CHECK(h.renderer.stainBatches.size() == stamped);

    if (stamped != 3u)
      continue;

    const float span = 256.0f * 0.02f;
    CHECK(testing::approx(
        h.renderer.stainBatches[0].stamps[0].halfU.x, 0.1f / span));
    CHECK(testing::approx(
        h.renderer.stainBatches[2].stamps[0].halfU.x, 0.5f / span));
  }

  TEST("without stain layers to merge into, marks to merge should be drawn "
       "one by one")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    DecalSpawn spawn;
    spawn.worldPos = {1.0f, 1.0f};
    spawn.size = {0.5f, 0.5f};
    spawn.color = glm::vec4(1.0f);
    spawn.merge = true;
    decals.addDecal(spawn);
    h.frame();
    CHECK(decals.count() == 1u);
    CHECK(h.renderer.drawn.size() == 1u);
    CHECK(h.renderer.stainBatches.empty());
  }

  TEST("past the most marks, the oldest should make way, its spot freed")
  {
    Harness h;
    h.system.clearSpace2D();
    DecalModule& decals = h.system.withModule<DecalModule>(h.store);
    decals.setMaxDecals(3);
    decals.setCoverage(0.0f, 2);
    DecalSpawn spawn;
    spawn.size = {0.3f, 0.3f};
    spawn.color = glm::vec4(1.0f);

    for (int i = 0; i < 5; ++i)
    {
      spawn.worldPos = {10.0f * static_cast<float>(i), 0.0f};
      decals.addDecal(spawn);
    }

    CHECK(decals.count() == 3u);
    h.frame();
    CHECK(h.renderer.drawn.size() == 3u);

    for (const MeshInstance& mark : h.renderer.drawn)
      CHECK(mark.model[3].x > 15.0f);

    // The first spot's mark is gone, so it takes two again.
    spawn.worldPos = {0.0f, 0.0f};
    decals.addDecal(spawn);
    decals.addDecal(spawn);
    h.frame();
    CHECK(decals.count() == 3u);
    std::size_t first = 0;

    for (const MeshInstance& mark : h.renderer.drawn)
      first += mark.model[3].x < 1.0f ? 1u : 0u;

    CHECK(first == 2u);
  }

  TEST("particles should draw together, glowing ones additively")
  {
    Harness h;
    ParticleModule& particles = h.system.withModule<ParticleModule>(h.store);
    ParticleEffectDesc spark;
    spark.burstCount = 5;
    spark.lifetime = {1.0f, 1.0f};
    spark.blend = BlendMode::Additive;
    particles.registerEffect("spark", spark);
    particles.spawnBurst("spark", {0.0f, 0.0f}, 0.0f);
    h.frame(0.01);

    CHECK(h.renderer.batches.size() == 1u);
    const MockRenderer::Batch& batch = h.renderer.batches.front();
    CHECK(batch.together);
    CHECK(batch.instances == 5u);
    const MeshMaterial* look =
        h.system.meshes().materialData(batch.materials.front());
    CHECK(look && look->alphaMode == AlphaMode::Additive && look->unlit);
  }

  TEST("a stretched effect's particles should streak along their motion")
  {
    Harness h;
    ParticleModule& particles = h.system.withModule<ParticleModule>(h.store);
    ParticleEffectDesc tracer;
    tracer.burstCount = 1;
    tracer.lifetime = {1.0f, 1.0f};
    tracer.speed = {0.0f, 0.0f};
    tracer.size = {0.1f, 0.1f};
    tracer.ground = GroundBehavior::None;
    tracer.stretch = 0.5f;
    particles.registerEffect("tracer", tracer);
    ParticleSpawnParams shot;
    shot.velocity = {0.0f, 4.0f};
    particles.spawnBurst("tracer", {0.0f, 0.0f}, 0.0f, shot);
    h.frame(0.01);

    CHECK(h.renderer.drawn.size() == 1u);

    if (h.renderer.drawn.size() == 1u)
    {
      // 0.1 across, and 0.1 + 4 * 0.5 long, along +y.
      const MeshInstance& streak = h.renderer.drawn.front();
      CHECK(std::abs(streak.model[0].y - 2.1f) < 1e-3f);
      CHECK(std::abs(streak.model[0].x) < 1e-3f);
      CHECK(std::abs(glm::length(glm::vec3(streak.model[1])) - 0.1f) < 1e-3f);
    }
  }

  return testing::report("scene2DTests");
}
