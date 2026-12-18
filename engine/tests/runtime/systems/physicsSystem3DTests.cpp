#include "../../testHarness.h"
#include "../rendering/mockRenderer.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/sceneData/physicsLayers3D.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/physics3D.h"
#include "engine/runtime/game/collision.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/rendering/standardScene.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/sceneManager/sceneManager.h"
#include "engine/runtime/scripting/scriptRegistry.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "engine/runtime/systems/contactEvents3D.h"
#include "engine/runtime/systems/overlapFilter3D.h"
#include "engine/runtime/systems/physicsSystem3D.h"

#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <thread>
#include <vector>

using namespace sfs;

namespace
{
constexpr double FRAME = 1.0 / 60.0;

// Reads the contact news of each update, as a game system would.
class ContactReader : public System
{
public:
  void create() override
  {
    begunNews = consumer<ContactBegunEvent>();
    endedNews = consumer<ContactEndedEvent>();
  }

  void update(double) override
  {
    begun.clear();
    ended.clear();

    for (auto [about, news] : begunNews.read())
      begun.emplace_back(about, news.contact);

    for (auto [about, news] : endedNews.read())
      ended.emplace_back(about, news.contact);
  }

  std::vector<std::pair<Entity, Contact3D>> begun;
  EventConsumer<ContactBegunEvent> begunNews;
  std::vector<std::pair<Entity, Contact3D>> ended;
  EventConsumer<ContactEndedEvent> endedNews;
};

struct World
{
  AssetStore store;
  Scene scene{0, SceneBackends{.assetStore = store}};
  PhysicsSystem3D& physics = scene.addSystem<PhysicsSystem3D>();
  ContactReader& reader = scene.addSystem<ContactReader>();

  Entity box(const glm::vec3& position,
             const glm::vec3& size,
             bool dynamic,
             bool trigger = false)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{position});
    entity.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{size, glm::vec3(0.0f), trigger});

    if (dynamic)
      entity.addComponent<RigidBody3DComponent>();

    return entity;
  }

  // A 20 x 20 floor whose top is at z = 0.
  Entity ground()
  {
    return box({0.0f, 0.0f, -0.5f}, {20.0f, 20.0f, 1.0f}, false);
  }

  // Run for a while, collecting every contact that began or ended.
  void run(double seconds,
           std::vector<Contact3D>* begun = nullptr,
           std::vector<Contact3D>* ended = nullptr,
           std::vector<Contact3D>* deepened = nullptr)
  {
    for (double t = 0.0; t < seconds; t += FRAME)
    {
      scene.update(FRAME);

      if (deepened)
        deepened->insert(deepened->end(),
                         physics.contactsDeepened().begin(),
                         physics.contactsDeepened().end());

      if (begun)
        begun->insert(begun->end(),
                      physics.contactsBegun().begin(),
                      physics.contactsBegun().end());

      if (ended)
        ended->insert(ended->end(),
                      physics.contactsEnded().begin(),
                      physics.contactsEnded().end());
    }
  }

  float z(const Entity& entity) { return hierarchy::worldPosition(entity).z; }

  // A kinematic box that reports touching static ones, sending its contacts
  // or not.
  Entity cart(const glm::vec3& position, bool sends = true)
  {
    Entity entity = box(position, {1.0f, 1.0f, 1.0f}, false);
    RigidBody3DComponent body;
    body.kinematic = true;
    body.touchStatic = true;
    body.sendsContacts = sends;
    entity.addComponent<RigidBody3DComponent>(body);
    return entity;
  }

  // Runs one frame, adding the contact news about `about` to the lists (each
  // with `a` checked to be `about`).
  void step(const Entity& about,
            std::vector<Contact3D>* begun,
            std::vector<Contact3D>* ended = nullptr)
  {
    scene.update(FRAME);
    const auto collect = [&about](const auto& news, std::vector<Contact3D>* to)
    {
      for (const auto& [entity, contact] : news)
        if (to && entity == about)
        {
          CHECK(contact.a == about);
          to->push_back(contact);
        }
    };
    collect(reader.begun, begun);
    collect(reader.ended, ended);
  }

  // Moves a body from `from` to `to` in 60 frames, adding the contact news
  // about `about` to the lists.
  void slide(const Entity& entity,
             const glm::vec3& from,
             const glm::vec3& to,
             const Entity& about,
             std::vector<Contact3D>* begun,
             std::vector<Contact3D>* ended = nullptr)
  {
    for (int i = 1; i <= 60; ++i)
    {
      place(entity, from + (to - from) * (static_cast<float>(i) / 60.0f));
      step(about, begun, ended);
    }
  }

  // Teleports a body to `position`.
  static void place(const Entity& entity, const glm::vec3& position)
  {
    hierarchy::setWorldMatrix(entity, TransformComponent(position).matrix());
  }
};

// Records the collision callbacks it gets.
class Listener : public GameObject
{
public:
  int collisions = 0;
  int triggers = 0;
  Entity lastOther;

protected:
  void onCollisionEnter(const Collision3D& collision) override
  {
    ++collisions;
    lastOther = collision.other;
  }
  void onTriggerEnter(const Collision3D&) override { ++triggers; }
};

// A scene running at a game speed the way a game does (several steps a
// frame, none longer than 1/30 s), where a driver moves a body each step
// before the physics and a tally counts its steps and contacts after.
class Driver : public System
{
public:
  float x = 0.0f;

  void setSpeed(double speed)
  {
    registry->setTimeScale(speed);
    registry->setMaxTimeStep(1.0 / 30.0, 32);
  }
  void drive(const Entity& entity, float metresPerSecond)
  {
    m_entity = entity;
    m_speed = metresPerSecond;
    x = entity.getComponent<const TransformComponent>()->position.x;
  }

protected:
  void update(double deltaTime) override
  {
    if (!m_entity.isValid())
      return;

    x += m_speed * static_cast<float>(deltaTime);
    m_entity.getComponent<TransformComponent>()->position.x = x;
  }

private:
  Entity m_entity;
  float m_speed = 0.0f;
};

class Tally : public System
{
public:
  PhysicsSystem3D* physics = nullptr;
  int steps = 0;
  int updates = 0;
  std::vector<Contact3D> begun, ended;

protected:
  void update(double) override
  {
    steps += physics->lastUpdateStats().steps;
    ++updates;
    begun.insert(begun.end(),
                 physics->contactsBegun().begin(),
                 physics->contactsBegun().end());
    ended.insert(ended.end(),
                 physics->contactsEnded().begin(),
                 physics->contactsEnded().end());
  }
};

struct Fast
{
  AssetStore store;
  Scene scene{0, SceneBackends{.assetStore = store}};
  Driver& driver = scene.addSystem<Driver>();
  PhysicsSystem3D& physics = scene.addSystem<PhysicsSystem3D>();
  Tally& tally = scene.addSystem<Tally>();

  explicit Fast(double speed)
  {
    driver.setSpeed(speed);
    tally.physics = &physics;
  }

  // A kinematic body that reports touching static ones.
  Entity bar(const glm::vec3& position, const glm::vec3& size)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{position});
    entity.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{size, glm::vec3(0.0f), false});
    RigidBody3DComponent body;
    body.kinematic = true;
    body.touchStatic = true;
    entity.addComponent<RigidBody3DComponent>(body);
    return entity;
  }

  // A thin static post, 5 cm square.
  Entity post(const glm::vec3& position)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{position});
    entity.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{0.05f, 0.05f, 1.0f}, glm::vec3(0.0f), false});
    return entity;
  }

  // A dynamic box resting on its own floor.
  void crate(const glm::vec3& position)
  {
    Entity floor = scene.createEntity();
    floor.addComponent<TransformComponent>(
        TransformComponent{position - glm::vec3(0.0f, 0.0f, 1.0f)});
    floor.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{4.0f, 4.0f, 1.0f}, glm::vec3(0.0f), false});
    Entity crate = scene.createEntity();
    crate.addComponent<TransformComponent>(TransformComponent{position});
    crate.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{1.0f, 1.0f, 1.0f}, glm::vec3(0.0f), false});
    crate.addComponent<RigidBody3DComponent>();
  }

  // Frames of 1/144 s.
  void frames(int count)
  {
    for (int i = 0; i < count; ++i)
      scene.update(1.0 / 144.0);
  }
};

bool involves(const Contact3D& contact, const Entity& a, const Entity& b)
{
  return (contact.a == a && contact.b == b) ||
         (contact.a == b && contact.b == a);
}
} // namespace

int main()
{
  TEST("a dynamic box should fall and come to rest on static ground")
  {
    World world;
    world.ground();
    Entity crate = world.box({0.0f, 0.0f, 5.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.run(0.5);
    CHECK(world.z(crate) < 5.0f); // falling
    world.run(3.0);
    CHECK(testing::approx(
        world.z(crate), 0.5f, 0.03f)); // its bottom on the floor
  }

  TEST("touching should begin a contact once, and parting should end it")
  {
    World world;
    Entity floor = world.ground();
    Entity crate = world.box({0.0f, 0.0f, 2.0f}, {1.0f, 1.0f, 1.0f}, true);
    std::vector<Contact3D> begun, ended;
    world.run(2.0, &begun, &ended);
    CHECK(std::count_if(begun.begin(),
                        begun.end(),
                        [&](const Contact3D& c)
                        { return involves(c, floor, crate); }) == 1);
    CHECK(!begun.empty() && !begun.front().trigger);

    crate.getComponent<RigidBody3DComponent>()->velocity = {0.0f, 0.0f, 8.0f};
    world.run(0.3, nullptr, &ended);
    CHECK(std::any_of(ended.begin(),
                      ended.end(),
                      [&](const Contact3D& c)
                      { return involves(c, floor, crate); }));
  }

  TEST("a trigger should report what passes through without stopping it")
  {
    World world;
    world.ground();
    Entity zone =
        world.box({0.0f, 0.0f, 3.0f}, {4.0f, 4.0f, 1.0f}, false, true);
    Entity ball = world.scene.createEntity();
    ball.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 6.0f}});
    ball.addComponent<SphereCollider3DComponent>();
    ball.addComponent<RigidBody3DComponent>();

    std::vector<Contact3D> begun, ended;
    world.run(3.0, &begun, &ended);
    const auto withZone = [&](const Contact3D& c)
    { return involves(c, zone, ball) && c.trigger; };
    CHECK(std::count_if(begun.begin(), begun.end(), withZone) == 1);
    CHECK(std::count_if(ended.begin(), ended.end(), withZone) == 1);
    CHECK(testing::approx(
        world.z(ball), 0.5f, 0.05f)); // fell through it to the floor
  }

  TEST("a raycast should hit the nearest solid body, skipping triggers")
  {
    World world;
    Entity floor = world.ground();
    world.box({0.0f, 0.0f, 4.0f},
              {2.0f, 2.0f, 1.0f},
              false,
              true); // a trigger in the way
    world.run(FRAME);

    const auto hit =
        world.physics.raycast(Ray{{0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(hit.has_value());
    CHECK(hit->entity == floor);
    CHECK(testing::approx(hit->distance, 10.0f, 1e-3f));
    CHECK(testing::approx(hit->normal.z, 1.0f, 1e-3f));
    CHECK(!world.physics.raycast(Ray{{50.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}})
               .has_value());
  }

  TEST("raycastAll should hit every solid body along the ray once, nearest "
       "first, skipping triggers")
  {
    World world;
    Entity floor = world.ground();
    Entity low = world.box({0.0f, 0.0f, 2.0f}, {2.0f, 2.0f, 1.0f}, false);
    Entity high = world.box({0.0f, 0.0f, 6.0f}, {2.0f, 2.0f, 1.0f}, false);
    world.box({0.0f, 0.0f, 4.0f},
              {2.0f, 2.0f, 1.0f},
              false,
              true); // a trigger in the way
    world.run(FRAME);

    const Ray down{{0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}};
    std::array<RaycastHit3D, 4> hits{};
    const std::size_t count = world.physics.raycastAll(down, hits);
    CHECK(count == 3u);

    if (count == 3u)
    {
      CHECK(hits[0].entity == high);
      CHECK(testing::approx(hits[0].distance, 3.5f, 1e-3f));
      CHECK(hits[1].entity == low);
      CHECK(hits[2].entity == floor);
      CHECK(testing::approx(hits[2].normal.z, 1.0f, 1e-3f));
    }

    // Only as many as there's room for: the nearest.
    std::array<RaycastHit3D, 1> nearest{};
    CHECK(world.physics.raycastAll(down, nearest) == 1u);
    CHECK(nearest[0].entity == high);
    CHECK(world.physics.raycastAll(down, nearest, 3.0f) == 0u);
  }

  TEST("moving a body's transform from code should move the body")
  {
    World world;
    Entity wall = world.box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
    world.run(FRAME);
    wall.getComponent<TransformComponent>()->position = {10.0f, 0.0f, 0.0f};
    world.run(FRAME);
    const auto hit =
        world.physics.raycast(Ray{{10.0f, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(hit.has_value() && hit->entity == wall);
  }

  TEST("reparenting a body, or an ancestor of it, should move the body")
  {
    World world;
    Entity left = world.scene.createEntity();
    left.addComponent<TransformComponent>(
        TransformComponent{{10.0f, 0.0f, 0.0f}});
    Entity right = world.scene.createEntity();
    right.addComponent<TransformComponent>(
        TransformComponent{{20.0f, 0.0f, 0.0f}});
    Entity group = world.scene.createEntity(); // only groups: no transform
    Entity wall = world.box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
    hierarchy::setParent(wall, group);
    world.run(FRAME);
    const auto hitAt = [&](float x)
    {
      const auto hit =
          world.physics.raycast(Ray{{x, 0.0f, 5.0f}, {0.0f, 0.0f, -1.0f}});
      return hit.has_value() && hit->entity == wall;
    };
    CHECK(hitAt(0.0f));

    hierarchy::setParent(group, left); // an ancestor gains a parent
    world.run(FRAME);
    CHECK(hitAt(10.0f));
    hierarchy::setParent(group, right); // and moves to another
    world.run(FRAME);
    CHECK(hitAt(20.0f));
    CHECK(!hitAt(10.0f));
    hierarchy::setParent(wall, {}); // the body itself becomes a root
    world.run(FRAME);
    CHECK(hitAt(0.0f));
  }

  TEST("a kinematic body should follow its transform and not fall")
  {
    World world;
    Entity lift = world.box({0.0f, 0.0f, 2.0f}, {2.0f, 2.0f, 0.2f}, true);
    lift.getComponent<RigidBody3DComponent>()->kinematic = true;
    world.run(1.0);
    CHECK(testing::approx(world.z(lift), 2.0f));
    lift.getComponent<TransformComponent>()->position.z = 3.0f;
    world.run(0.2);
    CHECK(testing::approx(world.z(lift), 3.0f));
  }

  TEST("a dynamic child should land where physics puts it, relative to its "
       "parent")
  {
    World world;
    world.ground();
    Entity rack = world.scene.createEntity();
    rack.addComponent<TransformComponent>(
        TransformComponent{{5.0f, 0.0f, 0.0f}});
    Entity crate = world.box({0.0f, 0.0f, 3.0f}, {1.0f, 1.0f, 1.0f}, true);
    hierarchy::setParent(crate, rack);
    world.run(3.0);
    CHECK(testing::approx(hierarchy::worldPosition(crate).x, 5.0f, 0.02f));
    CHECK(testing::approx(world.z(crate), 0.5f, 0.03f));
    CHECK(testing::approx(crate.getComponent<TransformComponent>()->position.x,
                          0.0f,
                          0.02f)); // local
  }

  TEST("velocity and impulses should move a dynamic body")
  {
    World world;
    world.physics.setGravity(glm::vec3(0.0f));
    Entity puck = world.box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
    puck.getComponent<RigidBody3DComponent>()->linearDamping = 0.0f;
    world.run(FRAME);
    puck.getComponent<RigidBody3DComponent>()->velocity = {2.0f, 0.0f, 0.0f};
    world.run(1.0);
    CHECK(testing::approx(hierarchy::worldPosition(puck).x, 2.0f, 0.1f));
    CHECK(testing::approx(world.physics.velocity(puck).x, 2.0f, 1e-3f));
    world.physics.addImpulse(puck, {0.0f, 3.0f, 0.0f}); // mass 1: +3 m/s
    world.run(FRAME);
    CHECK(testing::approx(world.physics.velocity(puck).y, 3.0f, 1e-2f));
  }

  TEST("an impulse off a body's middle should spin it as well as push it")
  {
    World world;
    world.physics.setGravity(glm::vec3(0.0f));
    Entity puck = world.box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.run(FRAME);
    // At its +x face, pushed along +y: it turns about +z.
    world.physics.addImpulseAt(puck, {0.0f, 1.0f, 0.0f}, {0.5f, 0.0f, 0.0f});
    world.run(FRAME);
    CHECK(testing::approx(world.physics.velocity(puck).y, 1.0f, 0.02f));
    CHECK(world.physics.angularVelocity(puck).z > 1.0f);

    // Through its middle, it only moves.
    Entity other = world.box({5.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.run(FRAME);
    world.physics.addImpulseAt(other, {0.0f, 1.0f, 0.0f}, {5.0f, 0.0f, 0.0f});
    world.run(FRAME);
    CHECK(testing::approx(world.physics.angularVelocity(other).z, 0.0f, 1e-3f));
  }

  TEST("a blast should push bodies out, less towards its edge, none past it")
  {
    World world;
    world.physics.setGravity(glm::vec3(0.0f));
    Entity near = world.box({1.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, true);
    Entity far = world.box({0.0f, -3.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, true);
    Entity out = world.box({6.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, true);
    world.run(FRAME);

    for (const Entity& body : {near, far, out})
      world.physics.addExplosionImpulse(body, 10.0f, glm::vec3(0.0f), 5.0f);

    world.run(FRAME);
    // Mass 1: 10 m/s at the middle, falling evenly to none at 5 m.
    CHECK(testing::approx(world.physics.velocity(near).x, 8.0f, 0.05f));
    CHECK(testing::approx(world.physics.velocity(far).y, -4.0f, 0.05f));
    CHECK(testing::approx(world.physics.velocity(far).x, 0.0f, 1e-3f));
    CHECK(world.physics.velocity(out) == glm::vec3(0.0f));

    // From below its middle, it lifts what it throws.
    Entity lifted = world.box({-2.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, true);
    world.run(FRAME);
    world.physics.addExplosionImpulse(
        lifted, 10.0f, glm::vec3(0.0f), 5.0f, 1.0f);
    world.run(FRAME);
    CHECK(world.physics.velocity(lifted).x < -1.0f);
    CHECK(world.physics.velocity(lifted).z > 1.0f);
  }

  TEST("a body come to rest should fall asleep, and wake when it's pushed")
  {
    World world;
    Entity floor = world.ground();
    Entity crate = world.box({0.0f, 0.0f, 3.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.run(0.3);
    CHECK(!world.physics.sleeping(crate)); // falling
    world.run(4.0);
    CHECK(world.physics.sleeping(crate));
    CHECK(!world.physics.sleeping(floor)); // static: never a sleeper

    world.physics.addImpulse(crate, {0.0f, 0.0f, 5.0f});
    world.run(FRAME);
    CHECK(!world.physics.sleeping(crate));
  }

  TEST("a body should go no faster than its max speed")
  {
    World world;
    Entity thrown = world.box({0.0f, 0.0f, 50.0f}, {1.0f, 1.0f, 1.0f}, true);
    RigidBody3DComponent* body = thrown.getComponent<RigidBody3DComponent>();
    body->maxSpeed = 5.0f;
    body->velocity = {40.0f, 0.0f, 0.0f};
    world.run(FRAME);
    CHECK(glm::length(world.physics.velocity(thrown)) <= 5.01f);

    // Falling a long way, it never passes it either.
    world.run(2.0);
    CHECK(glm::length(world.physics.velocity(thrown)) <= 5.01f);
    CHECK(glm::length(world.physics.velocity(thrown)) > 4.0f);
  }

  TEST("a body made with a velocity should move at it from its first update")
  {
    World world;
    world.physics.setGravity(glm::vec3(0.0f));
    Entity thrown = world.box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, true);
    RigidBody3DComponent* body = thrown.getComponent<RigidBody3DComponent>();
    body->linearDamping = 0.0f;
    body->angularDamping = 0.0f;
    body->velocity = {0.0f, 4.0f, 0.0f};
    body->angularVelocity = {0.0f, 0.0f, 2.0f};
    world.run(FRAME);
    CHECK(testing::approx(world.physics.velocity(thrown).y, 4.0f, 1e-3f));
    CHECK(
        testing::approx(world.physics.angularVelocity(thrown).z, 2.0f, 1e-2f));
    world.run(1.0);
    CHECK(testing::approx(hierarchy::worldPosition(thrown).y, 4.0f, 0.15f));
  }

  TEST("a body's velocity field should hold what code wrote, not what it does")
  {
    World world;
    world.ground();
    Entity crate = world.box({0.0f, 0.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, true);
    RigidBody3DComponent* body = crate.getComponent<RigidBody3DComponent>();
    body->velocity = {0.0f, 0.0f, 6.0f};
    world.run(0.3);
    // Gravity slows it, but the field keeps what was asked.
    CHECK(world.physics.velocity(crate).z < 5.0f);
    CHECK(body->velocity == glm::vec3(0.0f, 0.0f, 6.0f));

    // A new value is given to the body at the next update.
    body->velocity = {0.0f, 0.0f, 3.0f};
    world.run(FRAME);
    CHECK(testing::approx(world.physics.velocity(crate).z, 3.0f, 0.3f));
  }

  TEST("a velocity on a kinematic body should be ignored")
  {
    World world;
    Entity lift = world.box({0.0f, 0.0f, 1.0f}, {1.0f, 1.0f, 1.0f}, true);
    lift.getComponent<RigidBody3DComponent>()->kinematic = true;
    world.run(FRAME);
    lift.getComponent<RigidBody3DComponent>()->velocity = {5.0f, 0.0f, 0.0f};
    world.run(0.5);
    CHECK(testing::approx(hierarchy::worldPosition(lift).x, 0.0f, 1e-4f));
  }

  TEST("removing an entity's colliders or the entity should remove its body")
  {
    World world;
    Entity a = world.box({0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
    Entity b = world.box({3.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 1.0f}, false);
    world.run(FRAME);
    CHECK(world.physics.hasBody(a) && world.physics.hasBody(b));
    a.removeComponent<BoxCollider3DComponent>();
    world.scene.destroyEntity(b);
    world.run(FRAME);
    CHECK(!world.physics.hasBody(a));
    CHECK(!world.physics.hasBody(b));
  }

  TEST("a disabled physics system should leave everything where it is")
  {
    World world;
    Entity crate = world.box({0.0f, 0.0f, 5.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.physics.setEnabled(false); // the editor, while editing
    world.run(1.0);
    CHECK(testing::approx(world.z(crate), 5.0f));
    CHECK(!world.physics.hasBody(crate));
  }

  TEST("a StandardScene should have physics only when it lists the system")
  {
    AssetStore store;
    testing3d::MockRenderer renderer;
    SceneBackends backends{.assetStore = store, .renderer = &renderer};
    SceneManager manager;
    manager.setSceneBackends(&backends);
    StandardScene& scene = *manager.createScene<StandardScene>();
    CHECK(!scene.physics().available());
    startScripts(scene, {{"PhysicsSystem3D"}});
    CHECK(scene.physics().available());
  }

  TEST("game objects on a StandardScene should hear about their collisions and "
       "triggers")
  {
    AssetStore store;
    testing3d::MockRenderer renderer;
    SceneBackends backends{.assetStore = store, .renderer = &renderer};
    SceneManager manager;
    manager.setSceneBackends(&backends);
    StandardScene& scene = *manager.createScene<StandardScene>();
    startScripts(
        scene, {{"PhysicsSystem3D"}}); // as when a scene lists it and plays

    Entity floor = scene.createEntity();
    floor.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, -0.5f}});
    floor.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{20.0f, 20.0f, 1.0f}});
    Entity zone = scene.createEntity();
    zone.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 2.0f}});
    zone.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{3.0f, 3.0f, 0.5f}, {}, true});
    Entity crate = scene.createEntity();
    crate.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 4.0f}});
    crate.addComponent<BoxCollider3DComponent>();
    crate.addComponent<RigidBody3DComponent>();
    Listener& listener = scene.attachObject<Listener>(crate);

    for (int i = 0; i < 180; ++i)
      scene.update(FRAME);

    CHECK(listener.triggers == 1);
    CHECK(listener.collisions == 1);
    CHECK(listener.lastOther == floor);
  }

  TEST("a snapshot should answer overlaps exactly, turned, by layer, leaving "
       "out what it's told to")
  {
    World world;
    Entity post = world.box({0.0f, 0.0f, 0.6f}, {0.2f, 0.2f, 1.2f}, false);
    Entity wall = world.box({5.0f, 0.0f, 1.0f}, {0.2f, 4.0f, 2.0f}, false);
    wall.getComponent<BoxCollider3DComponent>()->layer = 3;
    world.run(FRAME);
    const auto frozen = world.physics.snapshot();
    CHECK(frozen->size() == 2);
    // A 2 x 1 x 1 box standing on the ground.
    const CollisionShape3D box{
        CollisionShape3D::Kind::Box, {2.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.5f}};
    const CollisionWorld3D::Probe probe(std::span(&box, 1));
    // Its side 1 cm off the post's side, then 1 cm into it.
    CHECK(!frozen->overlaps(
        probe, {1.11f + 0.01f, 0.0f, 0.0f}, yawRotation(0.0f)));
    CHECK(frozen->overlaps(probe, {1.09f, 0.0f, 0.0f}, yawRotation(0.0f)));
    // Turned square, its end is only half a metre from its middle.
    CHECK(
        !frozen->overlaps(probe, {0.62f, 0.0f, 0.0f}, yawRotation(1.5707963f)));
    // Over the post's top (1.2 m): clear.
    CHECK(!frozen->overlaps(probe, {0.0f, 0.0f, 1.25f}, yawRotation(0.0f)));
    // The wall is on layer 3: counted only when asked for.
    CHECK(frozen->overlaps(probe, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f)));
    CHECK(!frozen->overlaps(
        probe, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f), ~(1u << 3)));
    const uint64_t skip[] = {wall.getId()};
    CHECK(!frozen->overlaps(
        probe, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f), ~0u, skip));
    const auto hit =
        frozen->overlap(probe, {1.0f, 0.0f, 0.0f}, yawRotation(0.0f));
    CHECK(hit && hit->id == post.getId() && hit->depth > 0.05f);
    // Swept along x from -3 m: it meets the post's side after 1.89 of 6 m.
    const auto along = frozen->cast(
        probe, {-3.0f, 0.0f, 0.0f}, yawRotation(0.0f), {3.0f, 0.0f, 0.0f});
    CHECK(along && testing::approx(*along * 6.0f, 1.89f, 0.02f));
  }

  TEST("a snapshot should stay as it was when the scene changes, and be "
       "queried from several threads at once")
  {
    World world;
    Entity post = world.box({0.0f, 0.0f, 0.5f}, {0.5f, 0.5f, 1.0f}, false);
    world.run(FRAME);
    const uint64_t before = world.physics.revision();
    const auto frozen = world.physics.snapshot();
    hierarchy::setWorldMatrix(
        post, TransformComponent({10.0f, 0.0f, 0.5f}).matrix());
    world.run(FRAME);
    CHECK(world.physics.revision() != before);
    const CollisionShape3D ball{
        CollisionShape3D::Kind::Sphere, {0.3f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.5f}};
    const CollisionWorld3D::Probe probe(std::span(&ball, 1));
    CHECK(frozen->overlaps(probe, {0.0f, 0.0f, 0.0f}, yawRotation(0.0f)));
    CHECK(world.physics.snapshot()->overlaps(
        probe, {10.0f, 0.0f, 0.0f}, yawRotation(0.0f)));
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;

    for (int t = 0; t < 4; ++t)
      threads.emplace_back(
          [&, t]
          {
            for (int i = 0; i < 2000; ++i)
            {
              const float x =
                  -2.0f + 0.002f * static_cast<float>(i) + 0.0001f * t;
              const bool expect = std::abs(x) < 0.25f + 0.3f;

              if (frozen->overlaps(probe, {x, 0.0f, 0.0f}, yawRotation(0.0f)) !=
                  expect)
                ++wrong;
            }
          });

    for (std::thread& thread : threads)
      thread.join();

    CHECK(wrong.load() == 0);
  }

  TEST("the static revision should follow only the bodies a snapshot holds")
  {
    World world;
    Entity post = world.box({0.0f, 0.0f, 0.5f}, {0.5f, 0.5f, 1.0f}, false);
    world.run(FRAME);
    const uint64_t revision = world.physics.revision();
    const uint64_t first = world.physics.staticRevision();

    // A dynamic body and a trigger come: the revision goes up, the static
    // one doesn't, and no snapshot holds them.
    world.box({-5.0f, 0.0f, 3.0f}, {0.5f, 0.5f, 0.5f}, true);
    world.box({0.0f, 5.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, false, true);
    world.run(FRAME);
    CHECK(world.physics.revision() != revision);
    CHECK(world.physics.staticRevision() == first);
    CHECK(world.physics.snapshot()->bodies().size() == 1u);

    // A kinematic body comes, which snapshots hold: it goes up. Moving it
    // changes neither.
    Entity cart = world.cart({5.0f, 0.0f, 0.5f});
    world.run(FRAME);
    const uint64_t came = world.physics.staticRevision();
    CHECK(came > first);
    CHECK(world.physics.snapshot()->bodies().size() == 2u);
    const uint64_t before = world.physics.revision();
    hierarchy::setWorldMatrix(
        cart, TransformComponent({6.0f, 0.0f, 0.5f}).matrix());
    world.run(FRAME);
    CHECK(world.physics.revision() == before);
    CHECK(world.physics.staticRevision() == came);

    // The static body moves, then goes: it goes up each time.
    hierarchy::setWorldMatrix(
        post, TransformComponent({2.0f, 0.0f, 0.5f}).matrix());
    world.run(FRAME);
    const uint64_t moved = world.physics.staticRevision();
    CHECK(moved > came);
    world.scene.destroyEntity(post);
    world.run(FRAME);
    CHECK(world.physics.staticRevision() > moved);
    CHECK(world.physics.snapshot()->bodies().size() == 1u);
  }

  TEST("an overlap query should find each live body a shape touches once, "
       "by kind")
  {
    World world;
    world.ground();
    Entity post = world.box({0.0f, 0.0f, 0.6f}, {0.2f, 0.2f, 1.2f}, false);
    // Two colliders, both in the shape's way: still one entity.
    post.addComponent<SphereCollider3DComponent>(
        SphereCollider3DComponent{0.3f, glm::vec3(0.0f)});
    Entity cart = world.cart({3.0f, 0.0f, 0.5f});
    Entity crate = world.box({6.0f, 0.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, true);
    world.run(FRAME);
    const facility::Physics3D physics = world.scene.physics();
    // A slab above the ground, across all three.
    const CollisionShape3D slab{
        CollisionShape3D::Kind::Box, {10.0f, 2.0f, 0.5f}};
    const glm::vec3 at{3.0f, 0.0f, 0.75f};
    EntityView found[8];
    const auto ask = [&](const OverlapFilter3D& filter)
    {
      const std::size_t count =
          physics.overlap(slab, at, yawRotation(0.0f), found, filter);
      return std::vector<EntityView>(found, found + count);
    };
    const auto has = [](const std::vector<EntityView>& list, const Entity& e) {
      return std::find(list.begin(), list.end(), EntityView(e)) != list.end();
    };

    const std::vector<EntityView> all = ask({});
    CHECK(all.size() == 3);
    CHECK(has(all, post) && has(all, cart) && has(all, crate));

    const std::vector<EntityView> still = ask({.dynamicBodies = false});
    CHECK(still.size() == 2 && has(still, post) && has(still, cart));

    const std::vector<EntityView> fixed =
        ask({.kinematicBodies = false, .dynamicBodies = false});
    CHECK(fixed.size() == 1 && has(fixed, post));

    const std::vector<EntityView> moving = ask({.staticBodies = false});
    CHECK(moving.size() == 2 && has(moving, cart) && has(moving, crate));

    // A full buffer stops it.
    CHECK(physics.overlap(slab, at, yawRotation(0.0f), std::span(found, 1)) ==
          1);
    CHECK(physics.overlap(slab, at, yawRotation(0.0f), {}) == 0);
  }

  TEST("an overlap query should be exact, turned, and leave out triggers, "
       "other layers and ignored entities unless told otherwise")
  {
    World world;
    world.box({0.0f, 0.0f, 0.6f}, {0.2f, 0.2f, 1.2f}, false);
    Entity wall = world.box({5.0f, 0.0f, 1.0f}, {0.2f, 4.0f, 2.0f}, false);
    wall.getComponent<BoxCollider3DComponent>()->layer = 3;
    world.box({-5.0f, 0.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, false, true);
    world.run(FRAME);
    const facility::Physics3D physics = world.scene.physics();
    // A 2 x 1 x 1 box standing on the ground.
    const CollisionShape3D box{
        CollisionShape3D::Kind::Box, {2.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.5f}};
    // Its side 1 cm off the post's side, then 1 cm into it.
    CHECK(!physics.overlaps(box, {1.12f, 0.0f, 0.0f}, yawRotation(0.0f)));
    CHECK(physics.overlaps(box, {1.09f, 0.0f, 0.0f}, yawRotation(0.0f)));
    // Turned square, its end is only half a metre from its middle.
    CHECK(!physics.overlaps(box, {0.62f, 0.0f, 0.0f}, yawRotation(1.5707963f)));
    // Over the post's top (1.2 m): clear.
    CHECK(!physics.overlaps(box, {0.0f, 0.0f, 1.25f}, yawRotation(0.0f)));

    // The trigger counts only when asked for.
    const CollisionShape3D ball{
        CollisionShape3D::Kind::Sphere, {0.3f, 0.0f, 0.0f}};
    CHECK(!physics.overlaps(ball, {-5.0f, 0.0f, 0.5f}, yawRotation(0.0f)));
    CHECK(physics.overlaps(
        ball, {-5.0f, 0.0f, 0.5f}, yawRotation(0.0f), {.triggers = true}));

    // The wall is on layer 3, and can be ignored.
    CHECK(physics.overlaps(box, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f)));
    CHECK(!physics.overlaps(
        box, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f), {.layers = ~(1u << 3)}));
    CHECK(physics.overlaps(
        box, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f), {.layers = 1u << 3}));
    const EntityView skip[] = {wall};
    CHECK(!physics.overlaps(
        box, {4.5f, 0.0f, 0.0f}, yawRotation(0.0f), {.ignore = skip}));
  }

  TEST("an overlap query should see a dynamic body where it is now, which a "
       "snapshot leaves out")
  {
    World world;
    world.ground();
    Entity crate = world.box({0.0f, 0.0f, 3.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.run(2.0); // fallen onto the ground
    CHECK(testing::approx(world.z(crate), 0.5f, 0.05f));
    const facility::Physics3D physics = world.scene.physics();
    // An upright capsule, 2 m tall, its foot at its origin.
    const CollisionShape3D pole{CollisionShape3D::Kind::Capsule,
                                {0.3f, 2.0f, 0.0f},
                                {0.0f, 0.0f, 1.0f}};
    const OverlapFilter3D moving{.staticBodies = false};
    EntityView found[2];
    CHECK(physics.overlap(
              pole, {0.7f, 0.0f, 0.0f}, yawRotation(0.0f), found, moving) == 1);
    CHECK(found[0] == crate);
    CHECK(
        !physics.overlaps(pole, {0.9f, 0.0f, 0.0f}, yawRotation(0.0f), moving));
    CHECK(
        !physics.overlaps(pole, {0.0f, 0.0f, 3.0f}, yawRotation(0.0f), moving));

    const CollisionWorld3D::Probe probe(std::span(&pole, 1));
    CHECK(!physics.snapshot()->overlaps(
        probe, {0.7f, 0.0f, 0.1f}, yawRotation(0.0f)));
  }

  TEST("a kinematic body that asks to should begin and end contacts with "
       "static ones, and say where")
  {
    World world;
    Entity post = world.box({2.0f, 0.0f, 0.5f}, {0.2f, 0.2f, 1.0f}, false);
    Entity cart = world.box({0.0f, 0.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, false);
    RigidBody3DComponent body;
    body.kinematic = true;
    body.touchStatic = true;
    cart.addComponent<RigidBody3DComponent>(body);
    std::vector<Contact3D> begun, ended;
    world.run(FRAME);

    for (int i = 0; i <= 40; ++i)
    {
      hierarchy::setWorldMatrix(
          cart, TransformComponent({0.05f * i, 0.0f, 0.5f}).matrix());
      world.run(FRAME, &begun, &ended);
    }

    const auto touched = std::find_if(begun.begin(),
                                      begun.end(),
                                      [&](const Contact3D& c)
                                      { return involves(c, post, cart); });
    CHECK(touched != begun.end());
    CHECK(touched != begun.end() && std::abs(touched->point.x - 1.9f) < 0.15f);

    for (int i = 0; i <= 40; ++i)
    {
      hierarchy::setWorldMatrix(
          cart, TransformComponent({2.0f - 0.1f * i, 0.0f, 0.5f}).matrix());
      world.run(FRAME, nullptr, &ended);
    }

    CHECK(std::any_of(ended.begin(),
                      ended.end(),
                      [&](const Contact3D& c)
                      { return involves(c, post, cart); }));
  }

  TEST("a kinematic body passing close by should begin a contact only if it "
       "touches, not within the speculative distance")
  {
    // (Jolt reports shapes up to 2 cm apart as speculative contacts.)
    for (float gap : {0.005f, 0.015f, 0.05f, -0.01f})
    {
      World world;
      Entity post = world.box({2.0f, 0.0f, 0.5f}, {0.2f, 0.2f, 1.0f}, false);
      Entity cart =
          world.box({0.0f, 0.6f + gap, 0.5f}, {1.0f, 1.0f, 1.0f}, false);
      RigidBody3DComponent body;
      body.kinematic = true;
      body.touchStatic = true;
      cart.addComponent<RigidBody3DComponent>(body);
      std::vector<Contact3D> begun, ended;
      world.run(FRAME);

      for (int i = 0; i <= 80; ++i)
      {
        hierarchy::setWorldMatrix(
            cart, TransformComponent({0.05f * i, 0.6f + gap, 0.5f}).matrix());
        world.run(FRAME, &begun, &ended);
      }

      const auto with = [&](const std::vector<Contact3D>& list)
      {
        return std::count_if(list.begin(),
                             list.end(),
                             [&](const Contact3D& c)
                             { return involves(c, post, cart); });
      };
      CHECK(with(begun) == (gap < 0.0f ? 1 : 0));
      CHECK(with(ended) == with(begun));
    }
  }

  TEST("bodies on layers the scene ignores should pass through each other, "
       "and still meet every other layer")
  {
    World world;
    world.ground();
    // A block on layer 2 stands in the way of a crate on layer 1 dropped on
    // it.
    Entity block = world.box({0.0f, 0.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, false);
    block.getComponent<BoxCollider3DComponent>()->layer = 2;
    Entity crate = world.box({0.0f, 0.0f, 2.5f}, {0.5f, 0.5f, 0.5f}, true);
    crate.getComponent<BoxCollider3DComponent>()->layer = 1;
    world.run(1.5);
    CHECK(world.z(crate) > 1.1f);

    // Layers 1 and 2 pass through each other: it drops through the block
    // onto the ground (layer 0).
    PhysicsLayers3D& layers = world.scene.addSceneData<PhysicsLayers3D>();
    ignoreLayerCollision(layers, 1, 2);
    CHECK(!layersCollide(layers, 2, 1));
    CHECK(layersCollide(layers, 1, 0));
    crate.getComponent<TransformComponent>()->position = {0.0f, 0.0f, 2.5f};
    world.run(1.5);
    CHECK(testing::approx(world.z(crate), 0.25f, 0.05f));
  }

  TEST("a contact should tell how fast the bodies met, from either side")
  {
    World world;
    Entity floor = world.ground();
    // Dropped from 1.25 m (its bottom), it lands at about 5 m/s.
    Entity crate = world.box({0.0f, 0.0f, 1.75f}, {1.0f, 1.0f, 1.0f}, true);
    std::vector<Contact3D> begun;
    world.run(1.0, &begun);
    const Contact3D* landed = nullptr;

    for (const Contact3D& contact : begun)
      if (involves(contact, floor, crate))
        landed = &contact;

    CHECK(landed != nullptr);

    if (landed)
    {
      // Seen from the crate, the floor comes up at it.
      const glm::vec3 floorAgainstCrate = landed->a == crate
                                              ? landed->relativeVelocity
                                              : -landed->relativeVelocity;
      CHECK(testing::approx(floorAgainstCrate.z, 4.95f, 0.4f));
      CHECK(std::abs(landed->relativeVelocity.x) < 0.1f);
    }
  }

  TEST("a contact should tell how deep it went: began shallow, deepened to "
       "its deepest, ended with that")
  {
    World world;
    Entity post = world.box({2.0f, 0.0f, 0.5f}, {0.2f, 0.2f, 1.0f}, false);
    Entity cart = world.box({2.0f, 0.65f, 0.5f}, {1.0f, 1.0f, 1.0f}, false);
    RigidBody3DComponent body;
    body.kinematic = true;
    body.touchStatic = true;
    cart.addComponent<RigidBody3DComponent>(body);
    std::vector<Contact3D> begun, ended, deepened;
    world.run(FRAME);
    // (In from 5 cm away to 8 cm deep, 5 mm a frame, then back out.)
    const auto place = [&](float y)
    {
      hierarchy::setWorldMatrix(
          cart, TransformComponent({2.0f, y, 0.5f}).matrix());
      world.run(FRAME, &begun, &ended, &deepened);
    };

    for (float y = 0.65f; y >= 0.52f - 1e-4f; y -= 0.005f)
      place(y);

    for (float y = 0.52f; y <= 0.7f; y += 0.005f)
      place(y);

    const auto with = [&](const std::vector<Contact3D>& list)
    {
      std::vector<Contact3D> found;

      for (const Contact3D& c : list)
        if (involves(c, post, cart))
          found.push_back(c);

      return found;
    };
    const std::vector<Contact3D> b = with(begun), e = with(ended),
                                 d = with(deepened);
    CHECK(b.size() == 1);
    CHECK(e.size() == 1);
    CHECK(!d.empty());

    if (b.size() == 1 && e.size() == 1 && !d.empty())
    {
      CHECK(b[0].depth < 0.01f);
      CHECK(std::abs(d.back().depth - 0.08f) < 0.01f);
      CHECK(std::abs(e[0].depth - d.back().depth) < 1e-6f);

      for (size_t i = 1; i < d.size(); ++i)
        CHECK(d[i].depth > d[i - 1].depth);
    }
  }

  TEST("with nothing changing, updates should neither search the scene nor "
       "step")
  {
    World world;

    for (int i = 0; i < 30; ++i)
      world.box({3.0f * i, 0.0f, 0.5f}, {0.5f, 0.5f, 1.0f}, false);

    Entity cart = world.box({0.0f, 10.0f, 0.5f}, {1.0f, 1.0f, 1.0f}, false);
    RigidBody3DComponent body;
    body.kinematic = true;
    cart.addComponent<RigidBody3DComponent>(body);
    world.run(FRAME);
    CHECK(world.physics.lastUpdateStats().lookedForBodies);
    world.run(FRAME);
    int searches = 0, steps = 0;

    for (int i = 0; i < 30; ++i)
    {
      world.run(FRAME);
      searches += world.physics.lastUpdateStats().lookedForBodies ? 1 : 0;
      steps += world.physics.lastUpdateStats().steps;
    }

    CHECK(searches == 0);
    CHECK(steps == 0);

    // Still noticed: a static body moved by code, and a new one.
    const uint64_t revision = world.physics.revision();
    Entity post = world.box({0.0f, 20.0f, 0.5f}, {0.5f, 0.5f, 1.0f}, false);
    world.run(FRAME);
    CHECK(world.physics.lastUpdateStats().lookedForBodies);
    CHECK(world.physics.hasBody(post));
    post.getComponent<TransformComponent>()->position.x = 5.0f;
    world.run(FRAME);
    CHECK(!world.physics.lastUpdateStats().lookedForBodies);
    CHECK(world.physics.revision() > revision + 1);
    const auto hit =
        world.physics.raycast(Ray{{5.0f, 20.0f, 5.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(hit && hit->entity == post);
    // And a collider changed in place.
    post.getComponent<BoxCollider3DComponent>()->size = {0.5f, 0.5f, 3.0f};
    world.run(FRAME);
    const auto taller =
        world.physics.raycast(Ray{{5.0f, 20.0f, 5.0f}, {0.0f, 0.0f, -1.0f}});
    CHECK(taller && testing::approx(taller->point.z, 2.0f, 0.01f));
  }

  TEST("with no dynamic bodies, a slow kinematic body should cost about 60 "
       "steps a second at any game speed")
  {
    for (const double speed : {1.0, 16.0})
    {
      Fast fast(speed);
      Entity cart = fast.bar({0.0f, 0.0f, 0.5f}, {2.0f, 2.0f, 1.0f});
      fast.driver.drive(cart, 0.5f);
      fast.frames(144); // a second
      CHECK(fast.tally.steps >= 40);
      CHECK(fast.tally.steps <= 80); // (16x: was 960)
      CHECK(fast.tally.updates >= (speed > 1.0 ? 144 * 4 : 144));
    }
  }

  TEST("a dynamic body should keep the fixed steps of 60 a second")
  {
    World world;
    world.ground();
    world.box({0.0f, 0.0f, 3.0f}, {1.0f, 1.0f, 1.0f}, true);
    world.scene.update(1.0 / 60.0); // (just short of a step)
    int steps = 0;

    for (int i = 0; i < 10; ++i)
    {
      world.scene.update(1.0 / 60.0);
      steps += world.physics.lastUpdateStats().steps;
    }

    CHECK(steps == 10);
    steps = 0;

    for (int i = 0; i < 20; ++i)
    {
      world.scene.update(1.0 / 120.0);
      steps += world.physics.lastUpdateStats().steps;
    }

    CHECK(steps >= 9 && steps <= 11);
  }

  TEST("a fast kinematic body should begin and end a contact with every thin "
       "post it passes, at any game speed")
  {
    for (const bool dynamics : {false, true})
      for (const double speed : {1.0, 2.0, 16.0})
      {
        Fast fast(speed);
        std::vector<Entity> posts;

        for (int i = 0; i < 20; ++i)
          posts.push_back(fast.post({1.0f * i, 0.0f, 0.5f}));

        if (dynamics) // (fixed steps, far off)
          fast.crate({0.0f, 100.0f, 0.5f});

        Entity bar = fast.bar({-2.0f, 0.0f, 0.5f}, {0.3f, 2.0f, 1.0f});
        fast.driver.drive(bar, 10.0f);
        fast.frames(static_cast<int>(144.0 * 2.5 / speed) + 4);
        CHECK(fast.driver.x > 21.0f);
        int missed = 0, unended = 0, twice = 0;

        for (const Entity& post : posts)
        {
          const auto touching = [&](const Contact3D& c)
          { return involves(c, post, bar); };
          const auto began = std::count_if(
              fast.tally.begun.begin(), fast.tally.begun.end(), touching);
          missed += began == 0 ? 1 : 0;
          twice += began > 1 ? 1 : 0;
          unended +=
              std::none_of(
                  fast.tally.ended.begin(), fast.tally.ended.end(), touching)
                  ? 1
                  : 0;
        }

        CHECK(missed == 0);
        CHECK(twice == 0);
        CHECK(unended == 0);
      }
  }

  TEST("turning a kinematic body shouldn't rebuild it or restart its "
       "contacts")
  {
    World world;
    Entity post = world.box({0.0f, 0.0f, 0.5f}, {0.2f, 0.2f, 1.0f}, false);
    Entity spinner = world.box({0.0f, 0.0f, 0.5f}, {3.0f, 0.5f, 1.0f}, false);
    RigidBody3DComponent body;
    body.kinematic = true;
    body.touchStatic = true;
    spinner.addComponent<RigidBody3DComponent>(body);
    std::vector<Contact3D> begun, ended;
    world.run(FRAME, &begun, &ended);
    world.run(FRAME, &begun, &ended);
    const uint64_t revision = world.physics.revision();

    for (int i = 0; i < 200; ++i)
    {
      spinner.getComponent<TransformComponent>()->setYaw(0.037f * i);
      world.run(FRAME, &begun, &ended);
    }

    CHECK(world.physics.revision() == revision);
    CHECK(std::count_if(begun.begin(),
                        begun.end(),
                        [&](const Contact3D& c)
                        { return involves(c, post, spinner); }) == 1);
    CHECK(ended.empty());
  }

  TEST("a body that sends contacts should be told of a contact beginning and "
       "ending, as news about it")
  {
    World world;
    Entity post = world.box({3.0f, 0.0f, 0.5f}, {0.2f, 0.2f, 1.0f}, false);
    Entity cart = world.cart({0.0f, 0.0f, 0.5f});
    std::vector<Contact3D> begun, ended;
    world.step(cart, &begun, &ended);
    world.slide(cart, {0.0f, 0.0f, 0.5f}, {3.0f, 0.0f, 0.5f}, cart, &begun);
    CHECK(begun.size() == 1);
    CHECK(!begun.empty() && begun[0].b == post && !begun[0].trigger);
    world.slide(
        cart, {3.0f, 0.0f, 0.5f}, {0.0f, 0.0f, 0.5f}, cart, nullptr, &ended);
    CHECK(ended.size() == 1);
    CHECK(!ended.empty() && ended[0].b == post);
  }

  TEST("a body that doesn't send contacts, nor the static one it hits, should "
       "have no contact news")
  {
    World world;
    world.box({3.0f, 0.0f, 0.5f}, {0.2f, 0.2f, 1.0f}, false);
    Entity cart = world.cart({0.0f, 0.0f, 0.5f}, false);
    bool heard = false;
    bool touched = false;

    for (int i = 1; i <= 60; ++i)
    {
      World::place(cart, {0.05f * i, 0.0f, 0.5f});
      world.scene.update(FRAME);
      heard = heard || !world.reader.begun.empty();
      touched = touched || !world.physics.contactsBegun().empty();
    }

    CHECK(touched && !heard);
  }

  TEST("two bodies that send contacts should each be told of the one contact, "
       "from their own side")
  {
    World world;
    Entity post = world.cart({3.0f, 0.0f, 0.5f});
    Entity cart = world.cart({0.0f, 0.0f, 0.5f});
    std::vector<Contact3D> postHeard, cartHeard;

    for (int i = 1; i <= 60; ++i)
    {
      World::place(cart, {0.05f * i, 0.0f, 0.5f});
      world.scene.update(FRAME);

      for (const auto& [about, contact] : world.reader.begun)
        (about == post ? postHeard : cartHeard).push_back(contact);
    }

    CHECK(postHeard.size() == 1 && postHeard[0].a == post &&
          postHeard[0].b == cart);
    CHECK(cartHeard.size() == 1 && cartHeard[0].a == cart &&
          cartHeard[0].b == post);
    CHECK(!postHeard.empty() && !cartHeard.empty() &&
          postHeard[0].relativeVelocity == -cartHeard[0].relativeVelocity);
  }

  TEST("a trigger should be told of what enters it, and a body that doesn't "
       "send contacts not")
  {
    World world;
    world.ground();
    Entity zone =
        world.box({0.0f, 0.0f, 3.0f}, {4.0f, 4.0f, 1.0f}, false, true);
    Entity ball = world.scene.createEntity();
    ball.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 6.0f}});
    ball.addComponent<SphereCollider3DComponent>();
    ball.addComponent<RigidBody3DComponent>();
    std::vector<Contact3D> begun;
    bool ballHeard = false;

    for (double t = 0.0; t < 3.0; t += FRAME)
    {
      world.step(zone, &begun);

      for (const auto& [about, contact] : world.reader.begun)
        ballHeard = ballHeard || about == ball;
    }

    CHECK(begun.size() == 1);
    CHECK(!begun.empty() && begun[0].trigger && begun[0].b == ball);
    CHECK(!ballHeard);
  }

  return testing::report("physicsSystem3DTests");
}
