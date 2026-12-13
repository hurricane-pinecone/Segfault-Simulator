#include "../../testHarness.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/characterJoint3DComponent.h"
#include "engine/core/components/contactReportComponent.h"
#include "engine/core/components/ragdollComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/physicsSystem3D.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_geometric.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>

using namespace sfs;

namespace
{
constexpr double FRAME = 1.0 / 60.0;

// A scene with physics, a floor whose top is at z = 0, and a figure: a
// ragdoll root with a torso bone and an arm bone hung from the torso at its
// shoulder (the arm's origin), both well above the floor.
struct World
{
  AssetStore store;
  Scene scene{0, SceneBackends{.assetStore = store}};
  PhysicsSystem3D& physics = scene.addSystem<PhysicsSystem3D>();
  Entity floor;
  Entity root;
  Entity torso;
  Entity arm;
  // The arm's place under the torso, as built.
  glm::vec3 shoulder{0.35f, 0.0f, 0.25f};

  World()
  {
    floor = solid({0.0f, 0.0f, -0.5f}, {20.0f, 20.0f, 1.0f}, false);
    root = scene.createEntity();
    root.addComponent<TransformComponent>();
    root.addComponent<RagdollComponent>();
    torso = bone({0.0f, 0.0f, 3.0f}, {0.4f, 0.3f, 0.6f}, root);
    arm = bone(shoulder, {0.12f, 0.12f, 0.6f}, torso, {0.0f, 0.0f, -0.3f});
    CharacterJoint3DComponent joint;
    joint.twistAxis = {0.0f, 0.0f, -1.0f};
    arm.addRelation<CharacterJoint3DComponent>(torso, joint);
  }

  // A box (dynamic or static) at `position`, under `parent` if given.
  Entity solid(const glm::vec3& position,
               const glm::vec3& size,
               bool dynamic,
               const Entity& parent = {},
               const glm::vec3& offset = glm::vec3(0.0f))
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{position});
    entity.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{size, offset, false});

    if (dynamic)
      entity.addComponent<RigidBody3DComponent>();

    if (parent)
      hierarchy::setParent(entity, parent);

    return entity;
  }

  Entity bone(const glm::vec3& position,
              const glm::vec3& size,
              const Entity& parent,
              const glm::vec3& offset = glm::vec3(0.0f))
  {
    return solid(position, size, true, parent, offset);
  }

  void run(double seconds)
  {
    for (double t = 0.0; t < seconds; t += FRAME)
      scene.update(FRAME);
  }

  void limp(bool on = true)
  {
    root.getComponent<RagdollComponent>()->simulating = on;
  }

  float z(const Entity& entity) { return hierarchy::worldPosition(entity).z; }

  // How far the arm has come away from its shoulder.
  float dislocation()
  {
    return glm::distance(
        arm.getComponent<TransformComponent>()->position, shoulder);
  }
};

// The angle between two rotations, in degrees.
float degreesApart(const glm::quat& a, const glm::quat& b)
{
  const float d = std::min(std::abs(glm::dot(a, b)), 1.0f);
  return glm::degrees(2.0f * std::acos(d));
}
} // namespace

int main()
{
  TEST("a ragdoll's bones should have no bodies until it simulates, then fall")
  {
    World world;
    world.run(0.5);
    CHECK(!world.physics.hasBody(world.torso));
    CHECK(!world.physics.hasBody(world.arm));
    CHECK(world.physics.hasBody(world.floor));
    CHECK(world.z(world.torso) == 3.0f);

    world.limp();
    world.run(0.1);
    CHECK(world.physics.hasBody(world.torso));
    CHECK(world.physics.hasBody(world.arm));
    world.run(0.4);
    CHECK(world.z(world.torso) < 2.5f);
  }

  TEST("a joint should keep its bone at its pivot as the ragdoll falls and "
       "lands, a parent bone written back before its child")
  {
    World world;
    world.limp();

    for (int i = 0; i < 6; ++i)
    {
      world.run(0.5);
      CHECK(world.dislocation() < 0.05f);
    }

    CHECK(world.z(world.torso) < 0.6f); // down on the floor
  }

  TEST("a joint with every limit at 0 should hold its bone as it was")
  {
    World world;
    CharacterJoint3DComponent& stiff =
        *world.arm.getComponent<CharacterJoint3DComponent>();
    stiff.twistMin = stiff.twistMax = 0.0f;
    stiff.bendLimit = stiff.sideLimit = 0.0f;
    // Thrown sideways, so it would swing about the shoulder if it could.
    world.arm.getComponent<RigidBody3DComponent>()->velocity = {
        0.0f, 6.0f, 0.0f};
    world.limp();
    world.run(1.5);
    CHECK(degreesApart(world.arm.getComponent<TransformComponent>()->rotation,
                       glm::quat(1.0f, 0.0f, 0.0f, 0.0f)) < 6.0f);
    CHECK(world.dislocation() < 0.05f);
  }

  TEST("a bone's own velocity should throw it as the ragdoll goes limp")
  {
    World world;
    world.torso.getComponent<RigidBody3DComponent>()->velocity = {
        5.0f, 0.0f, 0.0f};
    world.limp();
    world.run(0.3);
    CHECK(hierarchy::worldPosition(world.torso).x > 0.6f);
  }

  TEST("bones should start at the speed of the moving body above the ragdoll")
  {
    World world;
    // The figure carried by a sliding body, gone as the figure goes limp.
    Entity carrier = world.scene.createEntity();
    carrier.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(0.0f, 0.0f, 0.0f)});
    carrier.addComponent<BoxCollider3DComponent>(BoxCollider3DComponent{
        glm::vec3(0.2f), glm::vec3(0.0f, 0.0f, 8.0f), false});
    RigidBody3DComponent sliding;
    sliding.gravityScale = 0.0f;
    sliding.velocity = {4.0f, 0.0f, 0.0f};
    carrier.addComponent<RigidBody3DComponent>(sliding);
    hierarchy::setParent(world.root, carrier);
    world.run(0.2);

    world.limp();
    carrier.removeComponent<RigidBody3DComponent>();
    carrier.removeComponent<BoxCollider3DComponent>();
    world.run(FRAME);
    CHECK(testing::approx(world.physics.velocity(world.torso).x, 4.0f, 0.3f));
  }

  TEST("bones of one ragdoll shouldn't collide with each other")
  {
    World world;
    // A second bone overlapping the torso, with no joint between them.
    Entity overlapping =
        world.bone({0.1f, 0.0f, 3.0f}, {0.4f, 0.3f, 0.6f}, world.root);
    world.limp();
    bool touched = false;

    for (double t = 0.0; t < 1.0; t += FRAME)
    {
      world.scene.update(FRAME);

      for (const Contact3D& contact : world.physics.contactsBegun())
        touched = touched ||
                  (contact.a == overlapping && contact.b == world.torso) ||
                  (contact.a == world.torso && contact.b == overlapping);
    }

    CHECK(!touched);
    // Pushed apart they'd have flown; overlapping, they fall side by side.
    CHECK(std::abs(hierarchy::worldPosition(overlapping).x - 0.1f) < 0.05f);
  }

  TEST("turning a ragdoll off should take its bones' bodies away")
  {
    World world;
    world.limp();
    world.run(0.3);
    CHECK(world.physics.hasBody(world.arm));

    world.limp(false);
    world.run(FRAME);
    CHECK(!world.physics.hasBody(world.torso));
    CHECK(!world.physics.hasBody(world.arm));
    CHECK(world.physics.hasBody(world.floor));
  }

  TEST("a bone held to one destroyed should fall free, and a joint should "
       "hold a body to a static one")
  {
    World world;
    // A hand held to the arm: the arm goes, the hand drops.
    Entity hand =
        world.bone({0.35f, 0.0f, 2.3f}, {0.1f, 0.1f, 0.1f}, world.root);
    hand.addRelation<CharacterJoint3DComponent>(world.arm);
    world.limp();
    world.run(0.2);
    world.scene.destroyEntity(world.arm);
    world.run(0.5);
    CHECK(world.physics.hasBody(hand));
    CHECK(world.z(hand) < 1.5f);

    // A lamp hung from a static beam stays where it hangs.
    Entity beam = world.solid({5.0f, 0.0f, 4.0f}, {1.0f, 0.2f, 0.2f}, false);
    Entity lamp = world.solid(
        {5.0f, 0.0f, 3.9f}, {0.2f, 0.2f, 0.4f}, true, {}, {0.0f, 0.0f, -0.3f});
    lamp.addRelation<CharacterJoint3DComponent>(beam);
    world.run(1.0);
    CHECK(testing::approx(world.z(lamp), 3.9f, 0.05f));
  }

  TEST("a bone that had a body before its ragdoll did should lose it until "
       "the ragdoll simulates")
  {
    World world;
    world.root.removeComponent<RagdollComponent>();
    world.run(0.1);
    CHECK(world.physics.hasBody(world.arm));

    world.root.addComponent<RagdollComponent>();
    world.run(0.1);
    CHECK(!world.physics.hasBody(world.torso));
    CHECK(!world.physics.hasBody(world.arm));

    // One moved under a ragdoll from outside it goes dormant too.
    Entity loose = world.bone({3.0f, 0.0f, 3.0f}, {0.2f, 0.2f, 0.2f}, Entity());
    world.run(0.1);
    CHECK(world.physics.hasBody(loose));
    hierarchy::setParent(loose, world.root);
    world.run(0.1);
    CHECK(!world.physics.hasBody(loose));

    world.limp();
    world.run(0.1);
    CHECK(world.physics.hasBody(world.arm));
    CHECK(world.physics.hasBody(loose));
  }

  TEST("a joint's bend limit should hold its bone about the bend axis, and "
       "its side limit about the third axis")
  {
    World world;

    // A stick held level by its end, along +X, to a static post clear of
    // it: gravity swings it down about Y. The droop below level, in
    // degrees, once it has settled.
    const auto droop = [&](const glm::vec3& bendAxis, float x)
    {
      const Entity post =
          world.solid({x - 0.5f, 0.0f, 4.0f}, {0.2f, 0.2f, 0.2f}, false);
      Entity stick = world.solid(
          {x, 0.0f, 4.0f}, {0.8f, 0.1f, 0.1f}, true, {}, {0.5f, 0.0f, 0.0f});
      CharacterJoint3DComponent joint;
      joint.twistAxis = {1.0f, 0.0f, 0.0f};
      joint.bendAxis = bendAxis;
      joint.twistMin = joint.twistMax = 0.0f;
      joint.bendLimit = 30.0f;
      joint.sideLimit = 0.0f;
      stick.addRelation<CharacterJoint3DComponent>(post, joint);
      world.run(2.0);
      const glm::vec3 along =
          stick.getComponent<TransformComponent>()->rotation *
          glm::vec3(1.0f, 0.0f, 0.0f);
      return glm::degrees(std::asin(-along.z));
    };

    CHECK(testing::approx(droop({0.0f, 1.0f, 0.0f}, 10.0f), 30.0f, 4.0f));
    CHECK(testing::approx(droop({0.0f, 0.0f, 1.0f}, 14.0f), 0.0f, 3.0f));
  }

  return testing::report("ragdollTests");
}
