#include "../../testHarness.h"
#include "engine/core/components/lifespanComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scripting/scriptRegistry.h"
#include "engine/runtime/systems/lifespanSystem.h"

using namespace sfs;

namespace
{
// Gives a test the registry the scene's systems run in.
class Peek : public System
{
public:
  Registry& world() { return *registry; }
};

struct World
{
  AssetStore store;
  Scene scene{0, SceneBackends{.assetStore = store}};
  Registry& registry = scene.addSystem<Peek>().world();

  // An entity with a child, the parent given `seconds` to live.
  Entity dying(float seconds, Entity* child = nullptr)
  {
    Entity parent = scene.createEntity();
    parent.addComponent<TransformComponent>();
    parent.addComponent<LifespanComponent>(LifespanComponent{seconds});
    Entity below = scene.createEntity();
    below.addComponent<TransformComponent>();
    hierarchy::setParent(below, parent);

    if (child)
      *child = below;

    return parent;
  }

  void run(double seconds)
  {
    for (double t = 0.0; t < seconds; t += 0.1)
      scene.update(0.1);

    scene.update(0.0); // the flush that destroys what ran out
  }
};
} // namespace

int main()
{
  TEST("an entity should go with everything below it once its lifespan runs "
       "out, and not before")
  {
    World world;
    world.scene.addSystem<LifespanSystem>(world.scene);
    Entity child;
    Entity parent = world.dying(1.0f, &child);
    Entity lasting = world.dying(5.0f);
    world.run(0.55);
    CHECK(parent.isValid() && child.isValid());
    CHECK(parent.getComponent<const LifespanComponent>()->seconds < 0.5f);
    world.run(0.6);
    CHECK(!parent.isValid());
    CHECK(!child.isValid());
    CHECK(lasting.isValid());
  }

  TEST("a paused game's lifespans should wait")
  {
    World world;
    world.scene.addSystem<LifespanSystem>(world.scene);
    Entity parent = world.dying(0.5f);
    world.registry.setPaused(true);
    world.run(2.0);
    CHECK(parent.isValid());
    world.registry.setPaused(false);
    world.run(0.7);
    CHECK(!parent.isValid());
  }

  TEST("a scene should count lifespans down only once it plays")
  {
    World world;
    Entity parent = world.dying(0.5f);
    world.run(1.0); // edited, not playing: nothing counts down
    CHECK(parent.isValid());
    CHECK(world.scene.tryGetSystem<LifespanSystem>() == nullptr);

    startScripts(world.scene, {});
    startScripts(world.scene, {}); // played again: still the one
    CHECK(world.scene.tryGetSystem<LifespanSystem>() != nullptr);
    world.run(0.7);
    CHECK(!parent.isValid());
  }

  return testing::report("lifespanSystemTests");
}
