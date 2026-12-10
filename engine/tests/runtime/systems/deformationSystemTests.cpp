#include "../../testHarness.h"
#include "../rendering/mockRenderer.h"
#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/components/deformerComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/core/rendering/terrain.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/deformation.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/deformationSystem.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace sfs;
using sfs::testing3d::MockRenderer;

namespace
{

// A frame's game time: one step (the scene sets no longest step).
constexpr double FRAME = 0.1;

// A scene whose render system has the meshes, with a deformable ground 40 m
// square at the origin and a box mesh to press it with.
struct World
{
  AssetStore store;
  MockRenderer renderer;
  Scene scene{0, SceneBackends{.assetStore = store, .renderer = &renderer}};
  RenderSystem& render = scene.addSystem<RenderSystem>(renderer);
  DeformationSystem& deformation =
      scene.addSystem<DeformationSystem>(render.meshes(), store);
  MeshHandle box;
  Entity ground;
  // Each contact with the ground: its deformer's id and its mesh's.
  std::vector<std::pair<Entity::EntityId, Entity::EntityId>> pressed;

  World()
  {
    MeshMaterial soil;
    auto terrain = std::make_shared<TerrainMaterial>();
    terrain->deformable = true;
    soil.terrain = terrain;
    render.meshes().setMaterial("soil", soil);
    box = render.meshes().add(meshes::box({1, 1, 1}));
    ground = spawn(render.meshes().add(meshes::plane({40.0f, 40.0f})), {});
    ground.getComponent<MeshRendererComponent>()->materials = {"soil"};
    scene.deformation().setContacts(
        ground,
        [this](const DeformerContact& contact) {
          pressed.emplace_back(contact.deformer.getId(), contact.mesh.getId());
        });
  }

  // A box (its base at its origin) at `at`, under `parent` if one's given.
  Entity boxAt(glm::vec3 at, const Entity& parent = {})
  {
    Entity entity = spawn(box, at);

    if (parent.isValid())
      hierarchy::setParent(entity, parent);

    return entity;
  }

  Entity spawn(MeshHandle mesh, glm::vec3 at)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{at});
    entity.addComponent<MeshRendererComponent>(MeshRendererComponent{mesh});
    return entity;
  }

  // A frame's update: its steps.
  void frame() { scene.update(FRAME); }
};

} // namespace

int main()
{
  TEST("deformers' meshes should press the ground, theirs and their "
       "children's, in id order")
  {
    World w;
    // A first frame: its first step presses nothing (nothing's moved yet).
    w.frame();
    // Boxes sat a little into the ground, apart: a deformer covering its
    // children and grandchildren, one of whose children has its own covering
    // only itself, a disabled one, and a mesh with none.
    w.boxAt({0.0f, -8.0f, -0.05f});
    Entity root = w.boxAt({0.0f, 0.0f, -0.05f});
    root.addComponent<DeformerComponent>();
    Entity child = w.boxAt({3.0f, 0.0f, 0.0f}, root);
    Entity grandchild = w.boxAt({0.0f, 3.0f, 0.0f}, child);
    Entity own = w.boxAt({-3.0f, 0.0f, 0.0f}, root);
    own.addComponent<DeformerComponent>(DeformerComponent{.children = false});
    w.boxAt({0.0f, -3.0f, 0.0f}, own);
    Entity off = w.boxAt({8.0f, 8.0f, -0.05f});
    off.addComponent<DeformerComponent>(DeformerComponent{.enabled = false});

    w.frame();
    const std::vector<std::pair<Entity::EntityId, Entity::EntityId>> expected =
        {{root.getId(), root.getId()},
         {root.getId(), child.getId()},
         {root.getId(), grandchild.getId()},
         {own.getId(), own.getId()}};
    CHECK((w.pressed == expected));
    CHECK(root.getComponent<const DeformerComponent>()->presses.size() == 3u);
    CHECK(w.scene.deformation().offsetAt(w.ground, {0.0f, 0.0f}) < 0.0f);
  }

  TEST("the first step should press nothing, as nothing has moved yet")
  {
    World w;
    Entity box = w.boxAt({0.0f, 0.0f, -0.05f});
    box.addComponent<DeformerComponent>();
    w.frame();
    CHECK(w.pressed.empty());

    w.frame();
    CHECK(w.pressed.size() == 1u);
  }

  TEST("a deformer should press again only once it has gone its stride")
  {
    World w;
    w.frame();
    Entity box = w.boxAt({0.0f, 0.0f, -0.05f});
    box.addComponent<DeformerComponent>();

    w.frame();
    CHECK(w.pressed.size() == 1u);

    // Still: nothing more.
    w.frame();
    CHECK(w.pressed.size() == 1u);

    // Moved along a stride: pressed again, once.
    box.getComponent<TransformComponent>()->position.x += 0.5f;
    w.frame();
    CHECK(w.pressed.size() == 2u);

    // Disabled: forgotten, so pressed afresh once it's enabled again.
    box.getComponent<DeformerComponent>()->enabled = false;
    w.frame();
    CHECK(box.getComponent<const DeformerComponent>()->presses.empty());
  }

  TEST("the deformation facility should keep a surface's map, made when it's "
       "first asked for")
  {
    World w;
    const facility::Deformation deformation = w.scene.deformation();
    CHECK(deformation.available());

    // Before its mesh is laid: a map, but no height.
    CHECK(deformation.map(w.ground) != nullptr);
    CHECK(!deformation.heightAt(w.ground, {1.0f, 1.0f}).has_value());
    CHECK(w.ground.hasComponent<DeformableSurfaceComponent>());

    w.frame();
    CHECK(
        w.ground.getComponent<const DeformableSurfaceComponent>()->deformable);
    const std::optional<float> flat =
        deformation.heightAt(w.ground, {1.0f, 1.0f});
    CHECK(flat.has_value());

    deformation.stamp(w.ground, {1.0f, 1.0f}, 0.0f, {0.4f, 0.4f}, 0.05f);
    CHECK(deformation.offsetAt(w.ground, {1.0f, 1.0f}) < -0.01f);
    CHECK(*deformation.heightAt(w.ground, {1.0f, 1.0f}) < *flat);

    // Saved and loaded back onto a flattened map.
    const std::vector<uint8_t> saved = deformation.save(w.ground);
    deformation.clearRegion(w.ground, {0.0f, 0.0f}, {2.0f, 2.0f});
    CHECK(deformation.offsetAt(w.ground, {1.0f, 1.0f}) == 0.0f);
    CHECK(deformation.load(w.ground, saved));
    CHECK(deformation.offsetAt(w.ground, {1.0f, 1.0f}) < -0.01f);
  }

  return testing::report("deformationSystemTests");
}
