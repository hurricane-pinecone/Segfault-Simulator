#include "../../testHarness.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/groundComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/components/vehicleComponent.h"
#include "engine/core/components/wheelComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundMaterial.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/ground.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/runtime/systems/groundSystem.h"
#include "engine/runtime/systems/physicsSystem3D.h"
#include "engine/runtime/systems/wheelSystem.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace sfs;
namespace fs = std::filesystem;

namespace
{

constexpr double FRAME = 1.0 / 60.0;

// The project's assets: soil to roll on, and vehicles with and without a
// wheelbase of their own.
struct Assets
{
  Assets()
  {
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    write("Soil", "sfs::GroundMaterial", nlohmann::json::object());
    write("Measured", "sfs::VehicleSpec", {{"wheelbase", 0.0f}});
    write("Given", "sfs::VehicleSpec", {{"wheelbase", 3.3f}});
    catalogue = std::make_unique<AssetDatabase>(
        root, AssetDatabase::Mode::ReadWrite, std::vector<fs::path>{"assets"});
    detail::scriptableObjects().setCatalogue(catalogue.get());
  }

  ~Assets()
  {
    detail::scriptableObjects().setCatalogue(nullptr);
    catalogue.reset();
    fs::remove_all(root);
  }

  AssetId refOf(const std::string& name) const
  {
    return catalogue->findByPath("assets/" + name + ".asset")->id;
  }

  void write(const std::string& name,
             const std::string& type,
             const nlohmann::json& fields) const
  {
    std::ofstream(root / "assets" / (name + ".asset"))
        << ScriptableObjects::fileContents(type, fields).dump(2);
  }

  std::unique_ptr<AssetDatabase> catalogue;
  fs::path root = fs::temp_directory_path() / "sfs_wheel_assets";
};

struct World
{
  Assets assets;
  AssetStore store;
  Scene scene{0, SceneBackends{.assetStore = store}};
  GroundSystem& grounds = scene.addSystem<GroundSystem>();
  WheelSystem& wheels = scene.addSystem<WheelSystem>();
  PhysicsSystem3D& physics = scene.addSystem<PhysicsSystem3D>();

  // Wet soil 60 x 20 m about the origin.
  Entity soil()
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>();
    entity.addComponent<GroundComponent>();
    GroundComponent& ground = *entity.getComponent<GroundComponent>();
    ground.materials.assets.resize(1);
    ground.materials.assets[0].setAsset(assets.refOf("Soil"));
    ground.grid.make({-30.0f, -10.0f}, 0.25f, {240, 80});

    for (std::size_t i = 0; i < ground.grid.wetnesses().size(); ++i)
      ground.grid.setWetness(i, 0.8f);

    return entity;
  }

  // A vehicle with two wheels that steer 2 m ahead and two fixed 0.5 m
  // behind its origin.
  Entity vehicle(const std::string& spec, float load)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(0.0f, 0.0f, 0.5f)});
    VehicleComponent component;
    component.spec.setAsset(assets.refOf(spec));
    entity.addComponent<VehicleComponent>(component);

    for (const float x : {-0.5f, 2.0f})
      for (const float y : {-0.8f, 0.8f})
        wheel(entity, {x, y, 0.0f}, x > 0.0f, load);

    return entity;
  }

  Entity
  wheel(const Entity& vehicle, const glm::vec3& at, bool steered, float load)
  {
    Entity entity = scene.createEntity();
    entity.addComponent<TransformComponent>(TransformComponent{at});
    entity.addComponent<WheelComponent>(WheelComponent{.driven = !steered,
                                                       .load = load,
                                                       .radius = 0.4f,
                                                       .steered = steered,
                                                       .width = 0.3f});
    hierarchy::setParent(entity, vehicle);
    return entity;
  }

  void run(double seconds)
  {
    for (double t = 0.0; t < seconds; t += FRAME)
      scene.update(FRAME);
  }
};

} // namespace

int main()
{
  TEST("a vehicle's wheelbase and fixed axle should be measured from its "
       "wheels, or its spec's where that gives one")
  {
    World world;
    Entity measured = world.vehicle("Measured", 0.0f);
    Entity given = world.vehicle("Given", 0.0f);
    world.run(FRAME);
    const VehicleComponent* first = measured.getComponent<VehicleComponent>();
    CHECK(std::abs(first->wheelbase - 2.5f) < 1.0e-4f);
    CHECK(std::abs(first->fixedAxle + 0.5f) < 1.0e-4f);
    CHECK(given.getComponent<VehicleComponent>()->wheelbase == 3.3f);
    // Where they stand: from its fixed axle to its steered one.
    CHECK(first->wheels && std::abs(first->wheels->back) < 1.0e-4f &&
          std::abs(first->wheels->front - 2.5f) < 1.0e-4f);

    // A third axle further back moves the fixed one.
    world.wheel(measured, {-1.5f, 0.0f, 0.0f}, false, 0.0f);
    world.run(2 * FRAME);
    CHECK(std::abs(measured.getComponent<VehicleComponent>()->fixedAxle +
                   2.5f / 3.0f) < 1.0e-4f);
  }

  TEST("a vehicle with no steered wheels should have no wheelbase")
  {
    World world;
    Entity cart = world.scene.createEntity();
    cart.addComponent<TransformComponent>();
    VehicleComponent component;
    component.spec.setAsset(world.assets.refOf("Measured"));
    cart.addComponent<VehicleComponent>(component);
    world.wheel(cart, {-0.5f, 0.0f, 0.0f}, false, 0.0f);
    world.run(FRAME);
    CHECK(cart.getComponent<VehicleComponent>()->wheelbase == 0.0f);
  }

  TEST("the wheels of something with its own body on a vehicle shouldn't be "
       "taken as the vehicle's")
  {
    World world;
    const Entity vehicle = world.vehicle("Measured", 0.0f);
    const Entity attached = world.scene.createEntity();
    attached.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(-3.0f, 0.0f, 0.0f)});
    attached.addComponent<RigidBody3DComponent>(
        RigidBody3DComponent{.kinematic = true});
    hierarchy::setParent(attached, vehicle);
    world.wheel(attached, {0.0f, 0.0f, 0.0f}, false, 0.0f);
    world.run(FRAME);
    const VehicleComponent& measured =
        *vehicle.getComponent<VehicleComponent>();
    CHECK(std::abs(measured.fixedAxle + 0.5f) < 1.0e-4f);
    CHECK(std::abs(measured.wheelbase - 2.5f) < 1.0e-4f);
  }

  TEST("wheels a game moves should rut and pack the ground by their load, and "
       "find it soft under them")
  {
    float depths[2] = {};
    int run = 0;

    for (const float load : {500.0f, 1500.0f})
    {
      World world;
      Entity ground = world.soil();
      Entity vehicle = world.vehicle("Measured", load);

      for (int i = 0; i < 100; ++i)
      {
        vehicle.getComponent<TransformComponent>()->position.x += 0.1f;
        world.scene.update(FRAME);
      }

      const GroundState track = *world.scene.ground().at({4.0f, 0.8f});
      const GroundState between = *world.scene.ground().at({4.0f, 0.0f});
      CHECK(track.rut > 0.0f && track.density > between.density);
      CHECK(between.rut == 0.0f);
      CHECK(vehicle.getComponent<VehicleComponent>()->mostSink >= track.rut);
      CHECK(ground.getComponent<GroundComponent>()->grid.size().x == 240);

      for (const Entity& wheel : hierarchy::childrenOf(vehicle))
        CHECK(wheel.getComponent<WheelComponent>()->ground.rest > 0.0f);

      depths[run++] = track.rut;
    }

    CHECK(depths[1] > depths[0]);
  }

  TEST("a dynamic vehicle should rest on its wheels, drive off when asked, "
       "steer, and stop on its brakes")
  {
    World world;
    Entity floor = world.scene.createEntity();
    floor.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(0.0f, 0.0f, -0.5f)});
    floor.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{400.0f, 400.0f, 1.0f}, glm::vec3(0.0f)});
    Entity car = world.vehicle("Measured", 0.0f);
    car.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{3.5f, 1.4f, 0.5f}, {0.75f, 0.0f, 0.4f}});
    RigidBody3DComponent body;
    body.mass = 1000.0f;
    car.addComponent<RigidBody3DComponent>(body);
    const auto position = [&]
    { return hierarchy::worldTransform(car).position; };

    world.run(3.0);
    const glm::vec3 rested = position();
    CHECK(rested.z > 0.2f && rested.z < 0.7f);
    float carried = 0.0f;

    for (const Entity& wheel : hierarchy::childrenOf(car))
      carried += wheel.getComponent<WheelComponent>()->load;

    CHECK(std::abs(carried - 1000.0f) < 50.0f);

    car.getComponent<VehicleComponent>()->controls.throttle = 0.5f;
    world.run(3.0);
    const glm::vec3 straight = position();
    CHECK(straight.x - rested.x > 3.0f);
    CHECK(std::abs(straight.y - rested.y) < 0.2f);

    car.getComponent<VehicleComponent>()->controls.steer = 0.6f;
    world.run(1.5);
    CHECK(position().y - straight.y > 0.5f);

    car.getComponent<VehicleComponent>()->controls = {.brake = 1.0f};
    world.run(5.0);
    const glm::vec3 stopped = position();
    world.run(1.0);
    CHECK(glm::length(position() - stopped) < 0.05f);
  }

  return testing::report("wheelSystemTests");
}
