#include "../../testHarness.h"
#include "engine/core/components/deformerComponent.h"
#include "engine/core/components/groundComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ground/groundMark.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/groundSurface.h"
#include "engine/core/rendering/markPresser.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/ground.h"
#include "engine/runtime/rendering/markGatherer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/groundSystem.h"
#include "mockRenderer.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <span>
#include <variant>
#include <vector>

using namespace sfs;
using sfs::testing3d::MockRenderer;

namespace
{

// A flat ground 40 m square at the origin and a box mesh to press it with.
struct World
{
  Registry registry;
  MockRenderer renderer;
  MeshLibrary library{renderer};
  MeshHandle box = library.add(sfs::meshes::box({1, 1, 1}));
  Entity ground = spawn(library.add(sfs::meshes::plane({40.0f, 40.0f})), {});
  GroundSurface surface = surfaceOf(ground);
  MarkGatherer gatherer;
  std::vector<MarkStep> steps;
  double now = 0.0;
  uint64_t taken = 0;

  // A box (its base at its origin) at `at`, under `parent` if one's given.
  Entity boxAt(glm::vec3 at, const Entity& parent = {})
  {
    Entity entity = spawn(box, at);

    if (parent.isValid())
      hierarchy::setParent(entity, parent);

    return entity;
  }

  // What's pressed since the last look.
  std::size_t look()
  {
    const std::size_t before = steps.size();
    now += 0.1;
    registry.flushEntities();
    const MarkGatherer::Ground marked{.cells = nullptr,
                                      .entity = ground,
                                      .steps = &steps,
                                      .surface = &surface,
                                      .taken = taken};
    gatherer.gather(registry, library, nullptr, std::span(&marked, 1), now);
    return steps.size() - before;
  }

  Entity spawn(MeshHandle mesh, glm::vec3 at)
  {
    Entity entity = registry.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{at});
    entity.addComponent<MeshRendererComponent>(MeshRendererComponent{mesh});
    return entity;
  }

  GroundSurface surfaceOf(const Entity& entity)
  {
    const MeshHandle mesh =
        entity.getComponent<const MeshRendererComponent>()->mesh;
    return GroundSurface(library.positions(mesh),
                         library.indices(mesh),
                         library.uvs(mesh),
                         glm::mat4(1.0f));
  }

  // Where each step's mesh is along x, in order.
  std::vector<float> placesOf() const
  {
    std::vector<float> places;

    for (const MarkStep& step : steps)
      places.push_back(std::get<MarkPress>(step).model[3].x);

    return places;
  }
};

} // namespace

int main()
{
  TEST("deformers' meshes should press the ground, theirs and their "
       "children's, in id order")
  {
    World w;
    // A deformer covering its children and grandchildren, one of whose
    // children has its own covering only itself, a disabled one, and a mesh
    // with none.
    w.boxAt({0.0f, -8.0f, -0.05f});
    Entity root = w.boxAt({0.0f, 0.0f, -0.05f});
    root.addComponent<DeformerComponent>();
    Entity child = w.boxAt({3.0f, 0.0f, 0.0f}, root);
    w.boxAt({1.0f, 3.0f, 0.0f}, child);
    Entity own = w.boxAt({-3.0f, 0.0f, 0.0f}, root);
    own.addComponent<DeformerComponent>(DeformerComponent{.children = false});
    w.boxAt({0.0f, -3.0f, 0.0f}, own);
    Entity off = w.boxAt({8.0f, 8.0f, -0.05f});
    off.addComponent<DeformerComponent>(DeformerComponent{.enabled = false});

    w.look();
    CHECK((w.placesOf() == std::vector<float>{0.0f, 3.0f, 4.0f, -3.0f}));
    CHECK(root.getComponent<const DeformerComponent>()->presses.size() == 3u);
  }

  TEST("a deformer should press again only once it has gone its stride")
  {
    World w;
    Entity box = w.boxAt({0.0f, 0.0f, -0.05f});
    box.addComponent<DeformerComponent>();
    CHECK(w.look() == 1u);

    // Still: nothing more.
    CHECK(w.look() == 0u);

    // Moved along a stride: pressed again, once.
    box.getComponent<TransformComponent>()->position.x += 0.5f;
    CHECK(w.look() == 1u);
    CHECK(w.look() == 0u);

    // Disabled: forgotten, so pressed afresh once it's enabled again.
    box.getComponent<DeformerComponent>()->enabled = false;
    w.look();
    CHECK(box.getComponent<const DeformerComponent>()->presses.empty());
  }

  TEST("a mesh off the ground should press nothing")
  {
    World w;
    w.boxAt({0.0f, 0.0f, 2.0f}).addComponent<DeformerComponent>();
    w.boxAt({30.0f, 0.0f, -0.05f}).addComponent<DeformerComponent>();
    CHECK(w.look() == 0u);
  }

  TEST("presses should wait while the worker's behind, then go all the way")
  {
    World w;
    Entity box = w.boxAt({0.0f, 0.0f, -0.05f});
    box.addComponent<DeformerComponent>();
    w.look();
    const auto go = [&](int times)
    {
      for (int i = 0; i < times; ++i)
      {
        box.getComponent<TransformComponent>()->position.x += 0.1f;
        w.look();
      }
    };
    go(10);
    CHECK(w.steps.size() <= 1u + MarkGatherer::MOST_WAITING);

    // Taken: one press more covers all it went meanwhile.
    float covered = 0.0f;

    for (const MarkStep& step : w.steps)
      covered += std::get<MarkPress>(step).motion.x;

    w.steps.clear();
    ++w.taken;
    go(1);
    CHECK(w.steps.size() == 1u);
    covered += std::get<MarkPress>(w.steps.front()).motion.x;
    CHECK(covered > 1.09f);
    CHECK(covered < 1.11f);
  }

  TEST("where nothing's presented the ground should keep no marks")
  {
    AssetStore store;
    Scene scene{0, SceneBackends{.assetStore = store}};
    scene.addSystem<GroundSystem>();
    Entity ground = scene.createEntity();
    ground.addComponent<GroundComponent>();
    scene.ground().imprint(ground, GroundImprint{.depth = 0.05f});
    CHECK(ground.getComponent<const GroundComponent>()->marks.empty());
  }

  return testing::report("markGathererTests");
}
