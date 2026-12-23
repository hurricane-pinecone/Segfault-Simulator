#include "../../testHarness.h"
#include "engine/core/ecs/componentFamily.h"
#include "engine/core/ecs/ecs.h"

#include <cstdint>
#include <vector>

using namespace sfs;

namespace
{
struct Launcher
{
  float speed = 10.0f;
  std::vector<int> shots;
};
struct Homing : Launcher
{
  float turnRate = 2.0f;
};
struct Swarm : Homing
{
  int count = 5;
};
struct Mortar : Launcher
{
  float arc = 1.0f;
};
struct Cooldown
{
};

// A family nothing derives from until a registry holds its root.
struct Lamp
{
  int watts = 60;
};
struct Beacon : Lamp
{
  int range = 100;
};

struct One
{
};
struct Two : One
{
};
struct Three : Two
{
};
struct Four : Three
{
};
struct Five : Four
{
};

// Counts what it's told of entities with a T.
template <typename T>
class Watcher : public System
{
public:
  void create() override { registerComponent<T>(); }
  void onEntityAdded(const Entity& entity) override
  {
    ++joined;
    sawBoth = entity.getComponent<Launcher>() != nullptr;
  }
  void onEntityRemoved(const Entity& entity) override
  {
    ++left;
    stillThere = entity.getComponent<T>() != nullptr;
  }

  int joined = 0;
  int left = 0;
  bool sawBoth = false;
  bool stillThere = false;
};

Entity made(Registry& registry)
{
  const Entity entity = registry.createEntity();
  registry.flushEntities();
  return entity;
}
} // namespace

int main()
{
  declareComponent<Launcher>();
  CHECK((declareComponent<Homing, Launcher>()));
  CHECK((declareComponent<Swarm, Homing>()));
  CHECK((declareComponent<Mortar, Launcher>()));

  TEST("a derived component should be read through each of its bases")
  {
    Registry registry;
    const Entity entity = made(registry);
    entity.addComponent<Swarm>();
    entity.getComponent<Swarm>()->speed = 25.0f;
    entity.getComponent<Swarm>()->count = 9;

    CHECK(entity.hasComponent<Launcher>() && entity.hasComponent<Homing>());
    CHECK(entity.getComponent<Launcher>()->speed == 25.0f);
    CHECK(entity.getComponent<Homing>()->turnRate == 2.0f);
    CHECK(!entity.hasComponent<Mortar>());
    CHECK(entity.getComponent<Mortar>() == nullptr);

    entity.getComponent<Launcher>()->shots = {1, 2, 3};
    CHECK(entity.getComponent<Swarm>()->shots.size() == 3u);
    CHECK(registry.getExactComponent<Launcher>(entity) == nullptr);
    CHECK(registry.getExactComponent<Swarm>(entity) != nullptr);
  }

  TEST("a query on a base should list and unpack every kind of it")
  {
    Registry registry;
    const Entity plain = made(registry);
    const Entity homing = made(registry);
    const Entity mortar = made(registry);
    plain.addComponent<Launcher>();
    homing.addComponent<Homing>();
    mortar.addComponent<Mortar>();
    float speed = 0.0f;

    for (auto [entity, launcher] : registry.query<Launcher>())
      speed += launcher.speed;

    CHECK(speed == 30.0f);
    CHECK(registry.query<Homing>().size() == 1u);
    CHECK((registry.query<Launcher, Excluding<Homing>>().size() == 2u));
  }

  TEST("queries that list the same entities should be one query")
  {
    using detail::makeQuerySignature;
    CHECK((makeQuerySignature<Launcher, Homing>() ==
           makeQuerySignature<Homing>()));
    CHECK((makeQuerySignature<Any<Launcher, Homing>>() ==
           makeQuerySignature<Launcher>()));
    CHECK((makeQuerySignature<Cooldown, Excluding<Launcher, Mortar>>() ==
           makeQuerySignature<Cooldown, Excluding<Launcher>>()));
    CHECK((makeQuerySignature<Homing, Any<Launcher, Cooldown>>() ==
           makeQuerySignature<Homing>()));
    CHECK((makeQuerySignature<Launcher, Any<Homing, Cooldown>>().any.any()));
    CHECK(makeQuerySignature<Swarm>().implies(makeQuerySignature<Launcher>()));
    CHECK(!makeQuerySignature<Launcher>().implies(makeQuerySignature<Swarm>()));
  }

  TEST("an entity should hold one component of a family")
  {
    Registry registry;
    const Entity entity = made(registry);
    entity.addComponent<Homing>(Homing{{40.0f, {}}, 3.0f});
    entity.addComponent<Launcher>();
    entity.addComponent<Mortar>();
    entity.addComponent<Swarm>();
    CHECK(!entity.hasComponent<Mortar>() && !entity.hasComponent<Swarm>());
    CHECK(entity.getComponent<Homing>()->speed == 40.0f);

    entity.addComponent<Homing>(Homing{{50.0f, {}}, 4.0f});
    CHECK(entity.getComponent<Launcher>()->speed == 50.0f);
  }

  TEST("removing a component by its base should take the derived one away")
  {
    Registry registry;
    const Entity entity = made(registry);
    entity.addComponent<Swarm>();
    entity.removeComponent<Mortar>();
    CHECK(entity.hasComponent<Swarm>());
    entity.removeComponent<Launcher>();
    CHECK(!entity.hasComponent<Swarm>() && !entity.hasComponent<Launcher>());
    CHECK(entity.getComponent<Launcher>() == nullptr);

    entity.addComponent<Mortar>();
    CHECK(entity.getComponent<Launcher>()->speed == 10.0f);
  }

  TEST("systems on a base and on the derived type should each hear once")
  {
    Registry registry;
    auto& onBase = registry.addSystem<Watcher<Launcher>>();
    auto& onDerived = registry.addSystem<Watcher<Homing>>();
    const Entity entity = made(registry);
    entity.addComponent<Swarm>();
    CHECK(onBase.joined == 1 && onDerived.joined == 1);
    CHECK(onBase.sawBoth && onDerived.sawBoth);

    entity.removeComponent<Swarm>();
    CHECK(onBase.left == 1 && onDerived.left == 1);
    CHECK(onBase.stillThere && onDerived.stillThere);
  }

  TEST("a destroyed entity's id should carry nothing to the next")
  {
    Registry registry;
    const Entity entity = made(registry);
    entity.addComponent<Swarm>();
    registry.destroyEntity(entity);
    registry.flushEntities();
    const Entity next = made(registry);
    CHECK(next.getId() == entity.getId());
    CHECK(next.getComponent<Launcher>() == nullptr);
    CHECK(registry.query<Launcher>().size() == 0u);
  }

  TEST("a type may be extended after a registry holds it, but not given a base")
  {
    Registry registry;
    const Entity old = made(registry);
    old.addComponent<Lamp>(Lamp{75});
    CHECK((declareComponent<Beacon, Lamp>()));
    CHECK(old.getComponent<Lamp>()->watts == 75);
    const Entity entity = made(registry);
    entity.addComponent<Beacon>();
    CHECK(old.getComponent<Lamp>()->watts == 75);
    CHECK(entity.getComponent<Lamp>()->watts == 60);
    CHECK(!declareComponent<Beacon>());
  }

  TEST("a chain should be four types at most")
  {
    CHECK((declareComponent<Two, One>()));
    CHECK((declareComponent<Three, Two>()));
    CHECK((declareComponent<Four, Three>()));
    CHECK(!(declareComponent<Five, Four>()));
  }

  return testing::report("componentFamilyTests");
}
