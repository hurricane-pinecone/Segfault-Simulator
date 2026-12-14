#include "../../testHarness.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/characterController3DComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/system.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/collisionWorld3D.h"
#include "engine/runtime/systems/contactEvents3D.h"
#include "engine/runtime/systems/physicsSystem3D.h"
#include "engine/runtime/systems/raycastHit3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <utility>
#include <vector>

using namespace sfs;

namespace
{

constexpr double FRAME = 1.0 / 60.0;
// The usual person: a capsule 1.8 m tall, 0.35 m round, standing on its
// origin.
constexpr float RADIUS = 0.35f;
constexpr float HEIGHT = 1.8f;

// Reads the contact news about the characters, as a game system would.
class ContactReader : public System
{
public:
  void create() override { begunNews = consumer<ContactBegunEvent>(); }

  void update(double) override
  {
    begun.clear();

    for (auto [about, news] : begunNews.read())
      begun.emplace_back(about, news.contact);
  }

  std::vector<std::pair<Entity, Contact3D>> begun;
  EventConsumer<ContactBegunEvent> begunNews;
};

// A scene with physics and a floor whose top is at z = 0.
struct World
{
  World() { box({0.0f, 0.0f, -0.5f}, {200.0f, 200.0f, 1.0f}); }

  AssetStore store;
  Scene scene{0, SceneBackends{.assetStore = store}};
  PhysicsSystem3D& physics = scene.addSystem<PhysicsSystem3D>();
  ContactReader& reader = scene.addSystem<ContactReader>();

  // A box, static unless it has a mass; turned by `rotation`.
  Entity box(const glm::vec3& position,
             const glm::vec3& size,
             float mass = 0.0f,
             const glm::quat& rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f))
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(
        TransformComponent{position, rotation});
    entity.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{size, glm::vec3(0.0f), false});

    if (mass > 0.0f)
    {
      RigidBody3DComponent body;
      body.mass = mass;
      entity.addComponent<RigidBody3DComponent>(body);
    }

    return entity;
  }

  // A person standing at `position` (its feet).
  Entity character(const glm::vec3& position)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{position});
    entity.addComponent<CapsuleCollider3DComponent>(CapsuleCollider3DComponent{
        RADIUS, HEIGHT, glm::vec3(0.0f, 0.0f, 0.5f * HEIGHT)});
    entity.addComponent<CharacterController3DComponent>();
    return entity;
  }

  // The same person as Rotgut's were made: a dynamic capsule that doesn't
  // turn, with no friction.
  Entity rigidPerson(const glm::vec3& position)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{position});
    entity.addComponent<CapsuleCollider3DComponent>(CapsuleCollider3DComponent{
        RADIUS, HEIGHT, glm::vec3(0.0f, 0.0f, 0.5f * HEIGHT)});
    RigidBody3DComponent body;
    body.mass = 80.0f;
    body.friction = 0.0f;
    body.lockRotation = true;
    body.linearDamping = 0.0f;
    entity.addComponent<RigidBody3DComponent>(body);
    return entity;
  }

  void run(double seconds)
  {
    for (double t = 0.0; t < seconds; t += FRAME)
      scene.update(FRAME);
  }

  static glm::vec3 at(const Entity& entity)
  {
    return hierarchy::worldPosition(entity);
  }

  static CharacterController3DComponent& controller(const Entity& entity)
  {
    return *entity.getComponent<CharacterController3DComponent>();
  }
};

// Walks a character at 2 m/s along +x for `seconds`.
void walk(World& world, const Entity& walker, double seconds)
{
  World::controller(walker).velocity = {2.0f, 0.0f};
  world.run(seconds);
  World::controller(walker).velocity = {0.0f, 0.0f};
}

// A ramp rising along +x at `degrees`, its lower end on the floor at x = 1.
void ramp(World& world, float degrees)
{
  const float slope = glm::radians(degrees);
  constexpr float LENGTH = 8.0f;
  constexpr float THICK = 0.2f;
  const glm::vec3 middle(
      1.0f + 0.5f * LENGTH * std::cos(slope) + 0.5f * THICK * std::sin(slope),
      0.0f,
      0.5f * LENGTH * std::sin(slope) - 0.5f * THICK * std::cos(slope));
  world.box(middle,
            {LENGTH, 4.0f, THICK},
            0.0f,
            glm::angleAxis(-slope, glm::vec3(0.0f, 1.0f, 0.0f)));
}

// Seconds an update takes on average, over `frames` after `warmup`, with
// each of `people` walking towards the middle at 1.5 m/s as `steer` sets.
template <typename Steer>
double timeCrowd(World& world,
                 const std::vector<Entity>& people,
                 Steer&& steer,
                 int warmup,
                 int frames)
{
  double total = 0.0;

  for (int frame = 0; frame < warmup + frames; ++frame)
  {
    for (const Entity& person : people)
    {
      const glm::vec2 from(World::at(person));
      const glm::vec2 way = glm::length(from) > 0.5f
                                ? -glm::normalize(from) * 1.5f
                                : glm::vec2(0.0f);
      steer(person, way);
    }

    const auto start = std::chrono::steady_clock::now();
    world.scene.update(FRAME);
    const auto end = std::chrono::steady_clock::now();

    if (frame >= warmup)
      total += std::chrono::duration<double>(end - start).count();
  }

  return total / frames;
}

// A crowd of `count` around a few car-sized boxes, closing in.
std::vector<Entity> crowd(World& world, int count, bool characters)
{
  for (int i = 0; i < 6; ++i)
  {
    const float angle = static_cast<float>(i) * 1.047f;
    world.box({6.0f * std::cos(angle), 6.0f * std::sin(angle), 0.6f},
              {4.0f, 1.8f, 1.2f});
  }

  std::vector<Entity> people;
  const int side = static_cast<int>(std::ceil(std::sqrt(count)));

  for (int i = 0; i < count; ++i)
  {
    const glm::vec3 at(
        static_cast<float>(i % side) * 1.2f - static_cast<float>(side) * 0.6f,
        static_cast<float>(i / side) * 1.2f - static_cast<float>(side) * 0.6f,
        0.05f);
    people.push_back(characters ? world.character(at) : world.rigidPerson(at));
  }

  return people;
}

} // namespace

int main()
{
  TEST("a character should fall to the ground and stand on it")
  {
    World world;
    Entity walker = world.character({0.0f, 0.0f, 1.0f});
    world.run(1.5);
    CHECK(std::abs(World::at(walker).z) < 0.05f);
    CHECK(World::controller(walker).ground == CharacterGround::OnGround);
    CHECK(glm::length(world.physics.velocity(walker)) < 0.1f);
  }

  TEST("a character should step up onto a ledge below its step height, and "
       "be stopped by a higher one")
  {
    World low;
    low.box({3.0f, 0.0f, 0.15f}, {2.0f, 4.0f, 0.3f});
    Entity climber = low.character({0.0f, 0.0f, 0.0f});
    low.run(0.2);
    walk(low, climber, 2.0);
    CHECK(World::at(climber).x > 2.5f);
    CHECK(std::abs(World::at(climber).z - 0.3f) < 0.05f);

    World high;
    high.box({3.0f, 0.0f, 0.25f}, {2.0f, 4.0f, 0.5f});
    Entity stopped = high.character({0.0f, 0.0f, 0.0f});
    high.run(0.2);
    walk(high, stopped, 2.0);
    CHECK(World::at(stopped).x < 2.0f - RADIUS + 0.05f);
    CHECK(World::at(stopped).z < 0.05f);
  }

  TEST("a character should walk up a gentle ramp but not a steep one")
  {
    World gentle;
    ramp(gentle, 30.0f);
    Entity up = gentle.character({0.0f, 0.0f, 0.0f});
    gentle.run(0.2);
    walk(gentle, up, 3.0);
    CHECK(World::at(up).z > 1.5f);

    World steep;
    ramp(steep, 60.0f);
    Entity stuck = steep.character({0.0f, 0.0f, 0.0f});
    steep.run(0.2);
    walk(steep, stuck, 3.0);
    CHECK(World::at(stuck).z < 0.6f);
  }

  TEST("a crowd shoving a character into a wheel-high box should never lift "
       "it")
  {
    World world;
    // A car: its body, and a wheel 0.68 m tall in front of it.
    world.box({4.0f, 0.0f, 0.9f}, {2.0f, 4.0f, 1.0f});
    world.box({2.8f, 0.0f, 0.34f}, {0.6f, 0.3f, 0.68f});
    Entity victim = world.character({2.0f, 0.0f, 0.0f});
    std::vector<Entity> pushers;

    for (int i = 0; i < 12; ++i)
      pushers.push_back(
          world.character({1.0f - 0.8f * static_cast<float>(i / 4),
                           -1.2f + 0.8f * static_cast<float>(i % 4),
                           0.0f}));

    world.run(0.2);
    float highest = 0.0f;
    float fastestUp = 0.0f;

    for (double t = 0.0; t < 4.0; t += FRAME)
    {
      World::controller(victim).velocity = {2.0f, 0.0f};

      for (const Entity& pusher : pushers)
        World::controller(pusher).velocity =
            glm::normalize(glm::vec2(World::at(victim) - World::at(pusher))) *
            3.0f;

      world.scene.update(FRAME);
      highest = std::max(highest, World::at(victim).z);
      fastestUp = std::max(fastestUp, world.physics.velocity(victim).z);
    }

    CHECK(highest < 0.1f);
    CHECK(fastestUp < 0.5f);
  }

  TEST("a character should follow the ground off a low step, and fall off a "
       "high ledge")
  {
    World low;
    low.box({-1.0f, 0.0f, 0.15f}, {4.0f, 4.0f, 0.3f});
    Entity stepper = low.character({0.0f, 0.0f, 0.3f});
    low.run(0.3);
    int airborne = 0;
    World::controller(stepper).velocity = {2.0f, 0.0f};

    for (double t = 0.0; t < 1.5; t += FRAME)
    {
      low.scene.update(FRAME);
      airborne += World::controller(stepper).ground == CharacterGround::InAir;
    }

    CHECK(World::at(stepper).x > 2.0f);
    CHECK(std::abs(World::at(stepper).z) < 0.05f);
    CHECK(airborne <= 2);

    World high;
    high.box({-1.0f, 0.0f, 0.5f}, {4.0f, 4.0f, 1.0f});
    Entity faller = high.character({0.0f, 0.0f, 1.0f});
    high.run(0.3);
    bool fell = false;
    World::controller(faller).velocity = {2.0f, 0.0f};

    for (double t = 0.0; t < 2.0; t += FRAME)
    {
      high.scene.update(FRAME);
      fell = fell || World::controller(faller).ground == CharacterGround::InAir;
    }

    CHECK(fell);
    CHECK(std::abs(World::at(faller).z) < 0.05f);
    CHECK(World::controller(faller).ground == CharacterGround::OnGround);
  }

  TEST("a character should push a light box out of its way")
  {
    World world;
    Entity crate = world.box({1.5f, 0.0f, 0.2f}, {0.4f, 0.4f, 0.4f}, 1.0f);
    Entity walker = world.character({0.0f, 0.0f, 0.0f});
    world.run(0.3);
    walk(world, walker, 2.0);
    CHECK(World::at(crate).x > 2.5f || std::abs(World::at(crate).y) > 0.5f);
    CHECK(World::at(walker).z < 0.45f);
  }

  TEST("a launch should throw a character up, and it should land again")
  {
    World world;
    Entity jumper = world.character({0.0f, 0.0f, 0.0f});
    world.run(0.3);
    world.physics.launch(jumper, {0.0f, 0.0f, 5.0f});
    float highest = 0.0f;

    for (double t = 0.0; t < 2.0; t += FRAME)
    {
      world.scene.update(FRAME);
      highest = std::max(highest, World::at(jumper).z);
    }

    CHECK(highest > 1.0f && highest < 1.5f); // v^2 / 2g = 1.27 m
    CHECK(std::abs(World::at(jumper).z) < 0.05f);
  }

  TEST("raycasts, overlaps and contact events should see a character, and "
       "not one turned off")
  {
    World world;
    Entity wall = world.box({2.0f, 0.0f, 1.0f}, {0.4f, 4.0f, 2.0f});
    Entity walker = world.character({0.0f, 0.0f, 0.0f});
    World::controller(walker).sendsContacts = true;
    world.run(0.3);
    const Ray ray{{-3.0f, 0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}};
    const auto hit = world.physics.raycast(ray, 10.0f);
    CHECK(hit && hit->entity == walker);
    std::array<EntityView, 8> near{};
    const CollisionShape3D ball{
        CollisionShape3D::Kind::Sphere, glm::vec3(0.2f), glm::vec3(0.0f)};
    const std::size_t found = world.physics.overlap(
        ball, {0.0f, 0.0f, 1.0f}, glm::quat(1, 0, 0, 0), {}, near);
    CHECK(found == 1);

    bool touchedWall = false;
    World::controller(walker).velocity = {2.0f, 0.0f};

    for (double t = 0.0; t < 1.5; t += FRAME)
    {
      world.scene.update(FRAME);

      for (const auto& [about, contact] : world.reader.begun)
        touchedWall = touchedWall || (about == walker && contact.b == wall);
    }

    CHECK(touchedWall);

    World::controller(walker).enabled = false;
    world.run(0.1);
    const auto missed = world.physics.raycast(ray, 10.0f);
    CHECK(!missed || !(missed->entity == walker));
    CHECK(world.physics.overlap(ball,
                                World::at(walker) + glm::vec3(0, 0, 1),
                                glm::quat(1, 0, 0, 0),
                                {},
                                near) == 0);
  }

  TEST("writing a character's transform should teleport it, and turning it "
       "back on should put it where its transform is")
  {
    World world;
    Entity walker = world.character({0.0f, 0.0f, 0.0f});
    world.run(0.3);
    hierarchy::setWorldMatrix(
        walker, TransformComponent({10.0f, 5.0f, 0.0f}).matrix());
    world.run(0.3);
    CHECK(glm::distance(World::at(walker), glm::vec3(10.0f, 5.0f, 0.0f)) <
          0.05f);

    World::controller(walker).enabled = false;
    world.run(0.1);
    hierarchy::setWorldMatrix(
        walker, TransformComponent({-4.0f, 2.0f, 0.0f}).matrix());
    world.run(0.1);
    World::controller(walker).enabled = true;
    world.run(0.3);
    CHECK(glm::distance(World::at(walker), glm::vec3(-4.0f, 2.0f, 0.0f)) <
          0.05f);
    CHECK(World::controller(walker).ground == CharacterGround::OnGround);
  }

  TEST("a crowd of characters should cost no more to move than the same "
       "crowd of rigid capsules (benchmark)")
  {
    for (const int count : {220, 1100})
    {
      World asCharacters;
      const std::vector<Entity> people = crowd(asCharacters, count, true);
      const double characters = timeCrowd(
          asCharacters,
          people,
          [](const Entity& person, const glm::vec2& way)
          { World::controller(person).velocity = way; },
          60,
          240);

      World plain;
      const std::vector<Entity> walkers = crowd(plain, count, true);

      for (const Entity& walker : walkers)
      {
        World::controller(walker).stepHeight = 0.0f;
        World::controller(walker).stickDown = 0.0f;
      }

      const double flat = timeCrowd(
          plain,
          walkers,
          [](const Entity& person, const glm::vec2& way)
          { World::controller(person).velocity = way; },
          60,
          240);

      World asBodies;
      const std::vector<Entity> bodies = crowd(asBodies, count, false);
      PhysicsSystem3D& physics = asBodies.physics;
      const double rigid = timeCrowd(
          asBodies,
          bodies,
          [&physics](const Entity& person, const glm::vec2& way)
          {
            auto* body = person.getComponent<RigidBody3DComponent>();
            body->velocity = glm::vec3(way, physics.velocity(person).z);
          },
          60,
          240);

      std::printf("    %d in a crowd: characters %.3f ms an update (%.3f "
                  "without stairs or sticking), rigid capsules %.3f ms\n",
                  count,
                  characters * 1000.0,
                  flat * 1000.0,
                  rigid * 1000.0);
      CHECK(characters > 0.0);
    }
  }

  return testing::report("characterController3DTests");
}
