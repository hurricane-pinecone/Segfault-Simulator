#include "../../testHarness.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/components/vehicleComponent.h"
#include "engine/core/components/wheelComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/events/eventConsumer.h"
#include "engine/core/events/eventRules.h"
#include "engine/core/events/eventTraits.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"
#include "engine/core/sceneData/gravity.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/navigation.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentId.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/obstacleState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/trafficState.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSpec.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/runtime/scripting/scriptRegistry.h"
#include "engine/runtime/systems/navigationSystem.h"
#include "engine/runtime/systems/wheelSystem.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/quaternion.hpp>
#include <glm/glm/trigonometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <any>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs;

// The engine's own event types get their traits from its build's scan.
static_assert(detail::kKind<nav::AgentEvent> == detail::EventKind::EntityNews);

namespace
{
namespace fs = std::filesystem;
constexpr double FRAME = 1.0 / 30.0;

// News about an agent as a test keeps it.
struct Heard
{
  /** The agent it's about. */
  Entity agent;
  /** How many blockers it named. */
  std::size_t blockers = 0;
  /** What happened. */
  nav::AgentEvent::Kind kind = nav::AgentEvent::Kind::Arrived;
};

// A system after the navigation in the update order: what it heard in its
// last update.
class AgentListener : public System
{
public:
  /** What it heard in its last update. */
  std::vector<Heard> heard;

protected:
  void create() override { m_news = consumer<nav::AgentEvent>(); }

  void update(double) override
  {
    heard.clear();

    for (auto [agent, news] : m_news.read())
      heard.push_back({.agent = agent,
                       .blockers = news.blockers.size(),
                       .kind = news.kind});
  }

private:
  EventConsumer<nav::AgentEvent> m_news;
};

// A game's extension of the spec, such as a game's TruckSpec, registered as
// its generated code would.
struct TestTruckSpec : VehicleSpec
{
  float hitchHeight = 0.5f;
};

// The project's vehicle specs, a VehicleSpec car and a TestTruckSpec truck,
// as .asset files the process-wide assets read.
struct Specs
{
  Specs()
  {
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    write("Car",
          "sfs::VehicleSpec",
          {{"wheelbase", 2.7f},
           {"maxSteerAngle", 28.4f},
           {"topSpeed", 6.0f},
           {"roadSpeed", 6.0f},
           {"mass", 1400.0f},
           {"power", 60.0f}});
    write("Truck", "TestTruckSpec", truckFields());
    catalogue = std::make_unique<AssetDatabase>(
        root, AssetDatabase::Mode::ReadWrite, std::vector<fs::path>{"assets"});
    detail::scriptableObjects().setCatalogue(catalogue.get());
    car = refOf("Car");
    truck = refOf("Truck");
  }

  ~Specs()
  {
    detail::scriptableObjects().setCatalogue(nullptr);
    catalogue.reset();
    fs::remove_all(root);
  }

  /**
   * A spec's asset id.
   * @param name Its file's name.
   * @return Its id.
   */
  AssetId refOf(const std::string& name) const
  {
    return catalogue->findByPath("assets/" + name + ".asset")->id;
  }

  /**
   * The truck's fields, as its file has them.
   * @return The fields.
   */
  static nlohmann::json truckFields()
  {
    return {{"wheelbase", 2.7f},
            {"maxSteerAngle", 28.4f},
            {"topSpeed", 6.0f},
            {"roadSpeed", 6.0f},
            {"mass", 6000.0f},
            {"power", 90.0f},
            {"hitchHeight", 0.8f}};
  }

  /**
   * Writes a spec's file.
   * @param name Its file's name.
   * @param type Its type's name.
   * @param fields Its fields.
   */
  void write(const std::string& name,
             const std::string& type,
             const nlohmann::json& fields)
  {
    std::ofstream(root / "assets" / (name + ".asset"))
        << ScriptableObjects::fileContents(type, fields).dump(2);
  }

  /** The car's spec. */
  AssetId car;
  /** The project's assets. */
  std::unique_ptr<AssetDatabase> catalogue;
  /** The project's folder. */
  fs::path root = fs::temp_directory_path() / "sfs_nav_specs";
  /** The truck's spec. */
  AssetId truck;
};

/**
 * An agent's navigation state, as its fleet keeps it on its entity.
 * @param agent the agent
 * @return its state; null when it isn't an agent
 */
const NavAgentState* agentState(const Entity& agent)
{
  return agent.getComponent<const NavAgentState>();
}

/**
 * What an agent is doing.
 * @param agent the agent
 * @return its status; Idle when it isn't an agent
 */
nav::AgentStatus statusOf(const Entity& agent)
{
  const NavAgentState* state = agentState(agent);
  return state ? state->status : nav::AgentStatus::Idle;
}

/**
 * A scene with the navigation and no physics: what's solid is the costmap the
 * navigation builds from the collider components itself.
 */
struct World
{
  World() = default;

  /**
   * A scene whose jobs run in lockstep on a pool of the test's.
   * @param pool The pool.
   */
  explicit World(WorkerPool& pool) : lockstep(true), workers(&pool) {}

  /**
   * A car-sized agent, its rear axle at its origin.
   * @param at Where it stands.
   * @param yaw Radians it faces.
   * @param spec Its vehicle spec; with an invalid one it has no
   *   VehicleComponent.
   * @return Its entity.
   */
  Entity car(const glm::vec2& at, float yaw, const AssetId& spec)
  {
    Entity e = scene.createEntity();
    TransformComponent t{glm::vec3(at, 0.0f)};
    t.setYaw(yaw);
    e.addComponent<TransformComponent>(t);
    e.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{4.6f, 1.9f, 1.6f}, {1.3f, 0.0f, 0.8f}});
    RigidBody3DComponent body;
    body.kinematic = true;
    e.addComponent<RigidBody3DComponent>(body);
    e.addComponent<NavAgentComponent>(NavAgentComponent{});

    if (spec.valid())
    {
      VehicleComponent vehicle;
      vehicle.spec.setAsset(spec);
      e.addComponent<VehicleComponent>(vehicle);
    }

    return e;
  }

  /**
   * Runs till an agent arrives or is blocked, or `seconds` pass.
   * @param agent The agent.
   * @param seconds The most seconds it runs.
   * @return What every agent heard meanwhile.
   */
  std::vector<Heard> run(const Entity& agent, double seconds)
  {
    std::vector<Heard> events;

    for (double t = 0.0; t < seconds; t += FRAME)
    {
      step();

      for (auto [about, news] : agentNews.read())
        events.push_back({.agent = about,
                          .blockers = news.blockers.size(),
                          .kind = news.kind});

      const nav::AgentStatus st = statusOf(agent);

      if (st == nav::AgentStatus::Arrived || st == nav::AgentStatus::Blocked)
        break;
    }

    return events;
  }

  /**
   * A static box collider.
   * @param position Its middle.
   * @param size Its size.
   * @return Its entity.
   */
  Entity solid(const glm::vec3& position, const glm::vec3& size)
  {
    Entity e = scene.createEntity();
    e.addComponent<TransformComponent>(TransformComponent{position});
    e.addComponent<BoxCollider3DComponent>(BoxCollider3DComponent{size});
    return e;
  }

  /**
   * One frame, then waits till the planning it asked for is done, so a plan
   * takes the same frames however fast the machine runs it.
   */
  void step()
  {
    scene.update(FRAME);

    // In lockstep the frame boundary delivers it.
    if (lockstep)
      return;

    while (navigation.scheduler().pending() > 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }

  // The members are in the order they're made, each from those before it.

  /** Whether the scene's jobs run in lockstep. */
  bool lockstep = false;
  /** The pool its jobs run on; null: its own. */
  WorkerPool* workers = nullptr;
  /** The assets the scene loads from. */
  AssetStore store;
  /** The scene. */
  Scene scene{
      0,
      SceneBackends{.assetStore = store,
                    .lockstep = lockstep
                                    ? std::optional(JobSystem::LockstepTiming{})
                                    : std::nullopt,
                    .workers = workers}};
  /** Its navigation. */
  /** Works out the vehicles' geometry. */
  WheelSystem& wheels = scene.addSystem<WheelSystem>();
  NavigationSystem& navigation = scene.addSystem<NavigationSystem>();
  /** What the navigation's agents heard, read after each frame. */
  EventConsumer<nav::AgentEvent> agentNews =
      scene.events().consumer<nav::AgentEvent>();
};

/**
 * The spec an agent is planned and driven by.
 * @param world its world
 * @param id its entity's id
 * @return its spec; null when it isn't an agent
 */
const nav::AgentSpec* specOf(World& world, nav::AgentId id)
{
  const NavAgentState* state = agentState(world.scene.getEntity(id));
  return state ? &state->spec : nullptr;
}

/**
 * Whether an entity's shapes are in a costmap anywhere near a point.
 * @param map the costmap
 * @param entity the entity
 * @param at where to look
 * @return true when one of its shapes meets 2 m round the point
 */
bool holds(const nav::CostmapSnapshot* map, const Entity& entity, glm::vec2 at)
{
  if (!map)
    return false;

  std::vector<nav::Shape> near;
  map->shapesIn({at - 2.0f, at + 2.0f}, near);
  return std::ranges::any_of(near,
                             [&](const nav::Shape& shape)
                             { return shape.entity == entity.getId(); });
}

/**
 * Whether a small box standing at a point touches anything in a world, by
 * THE check.
 * @param world the world
 * @param box the box
 * @param at where it stands, facing +X
 * @return true when it touches its costmap or its overlay
 */
bool touchesIn(const nav::World& world, const nav::Box3& box, glm::vec2 at)
{
  if (!world.map)
    return false;

  const nav::CheckBody body =
      nav::checkBodyOf(std::span<const nav::Box3>(&box, 1), 0.0f);
  return nav::hitAt(body,
                    {at, 0.0f},
                    world.map->ground(),
                    glm::vec2(0.0f),
                    {.map = world.map.get(), .overlay = world.overlay.get()})
      .has_value();
}

/**
 * Steps a world till its costmap is another than one it had, at most 600
 * frames.
 * @param world the world
 * @param than the costmap it had
 * @return the one it has after
 */
std::shared_ptr<const nav::CostmapSnapshot>
nextMap(World& world, const std::shared_ptr<const nav::CostmapSnapshot>& than)
{
  for (int frame = 0; frame < 600 && world.navigation.world().map == than;
       ++frame)
    world.step();

  return world.navigation.world().map;
}

/**
 * A straight path a game made along x, profiled by the agent's own spec.
 * @param agent The agent's spec.
 * @param x0 Where it starts along x.
 * @param x1 Where it ends.
 * @param y Its line.
 * @return The path.
 */
std::shared_ptr<const nav::AgentPath>
straightPath(const nav::AgentSpec& agent, float x0, float x1, float y)
{
  nav::vehicle::VehiclePath p;

  for (float x = x0; x <= x1 + 1.0e-4f; x += 0.1f)
  {
    nav::vehicle::PathPoint q;
    q.s = x - x0;
    q.pose = {{x, y}, 0.0f};
    p.points.push_back(q);
  }

  p.start = p.points.front().pose;
  nav::vehicle::profile(p, nav::vehicle::modelOf(agent));
  return std::make_shared<nav::vehicle::VehicleAgentPath>(std::move(p));
}

/** Registers TestTruckSpec as a game's generated code would. */
void registerTruckSpec()
{
  using namespace reflect;
  TypeInfo type = derivedType<TestTruckSpec, VehicleSpec>(
      "TestTruckSpec", "Test Truck Spec", "navTests");
  FieldInfo field;
  field.name = "hitchHeight";
  field.kind = FieldKind::Float;
  field.address = [](void* o) -> void*
  { return &objectAs<TestTruckSpec>(o)->hitchHeight; };
  type.fields.push_back(field);
  types().add(type);
}
} // namespace

int main()
{
  registerTruckSpec();

  TEST("VehicleSpec should be reflected as the engine's, and a game's spec "
       "derived from it should have its fields first")
  {
    const reflect::TypeInfo* spec = reflect::types().find("sfs::VehicleSpec");
    CHECK(spec && spec->kind == reflect::TypeKind::ScriptableObject &&
          spec->module == "engine");
    const reflect::TypeInfo* truck = reflect::types().find("TestTruckSpec");
    CHECK(truck && spec && truck->fields.size() == spec->fields.size() + 1);
    CHECK(truck && truck->fields.front().name == "wheelbase" &&
          truck->fields.back().name == "hitchHeight");
    CHECK(reflect::types().isA("TestTruckSpec", "sfs::VehicleSpec"));
  }

  TEST("a scene should be able to list NavigationSystem by name")
  {
    const ScriptType* type = scripts().find("sfs::NavigationSystem");
    CHECK(type != nullptr);
    CHECK(type && type->kind == ScriptType::Kind::System);
  }

  TEST("a game's shared hold on the planning scheduler should be the system's "
       "own scheduler, and a job on it should run there")
  {
    World world;
    std::shared_ptr<nav::PlanScheduler> shared =
        world.navigation.sharedScheduler();
    CHECK(shared.get() == &world.navigation.scheduler());
    const nav::PlanScheduler::JobId job = shared->submitOne(
        7,
        "test",
        nav::PlanScheduler::Clock::now(),
        [](const std::atomic<bool>&) { return std::any(42); });
    nav::PlanScheduler::Collected in;
    std::vector<std::any> legs;

    for (;;)
    {
      in = shared->collect(job);
      legs.insert(legs.end(), in.legs.begin(), in.legs.end());

      if (in.state == nav::PlanScheduler::State::Done)
        break;

      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    CHECK(in.state == nav::PlanScheduler::State::Done);
    CHECK(legs.size() == 1 && std::any_cast<int>(legs.front()) == 42);
  }

  TEST("in a scene with no physics, an agent sent past a wall of collider "
       "components should drive round it and arrive, its transform moved by "
       "the system")
  {
    Specs specs;
    World world;
    Entity wall = world.solid({12.0f, 0.0f, 1.0f}, {1.0f, 8.0f, 2.0f});
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    // The first costmap is built at the first update: the wall in it, the
    // agent's own collider not.
    world.scene.update(FRAME);
    const nav::CostmapSnapshot* map = world.navigation.world().map.get();
    CHECK(holds(map, wall, {12.0f, 0.0f}));
    CHECK(!holds(map, car, {0.0f, 0.0f}));
    world.navigation.requestGoal(car, {.pose = {{24.0f, 0.0f}, 0.0f}});
    const auto events = world.run(car, 90.0);
    CHECK(statusOf(car) == nav::AgentStatus::Arrived);
    const glm::vec3 at = hierarchy::worldPosition(car);
    CHECK(glm::length(glm::vec2(at) - glm::vec2(24.0f, 0.0f)) < 0.1f);
    bool arrived = false;

    for (const Heard& e : events)
      arrived = arrived ||
                (e.agent == car && e.kind == nav::AgentEvent::Kind::Arrived);

    CHECK(arrived);
  }

  TEST("in lockstep an agent sent past a wall should arrive at the same "
       "frame and place on 1 and 8 real threads, the costmap there from the "
       "first frame")
  {
    struct Drive
    {
      int frames = 0;
      glm::vec3 at{0.0f};
      bool mapAtFirstFrame = false;
    };

    const auto drive = [](unsigned threads)
    {
      Specs specs;
      WorkerPool pool(threads);
      World world(pool);
      world.solid({12.0f, 0.0f, 1.0f}, {1.0f, 8.0f, 2.0f});
      Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
      Drive out;
      world.scene.update(FRAME);
      out.mapAtFirstFrame = world.navigation.world().map != nullptr;
      world.navigation.requestGoal(car, {.pose = {{24.0f, 0.0f}, 0.0f}});

      for (; out.frames < 90 * 60; ++out.frames)
      {
        world.step();

        if (statusOf(car) == nav::AgentStatus::Arrived)
          break;
      }

      out.at = hierarchy::worldPosition(car);
      return out;
    };
    const Drive one = drive(1);
    const Drive eight = drive(8);
    CHECK(glm::length(glm::vec2(one.at) - glm::vec2(24.0f, 0.0f)) < 0.1f);
    CHECK(one.frames == eight.frames);
    CHECK(one.at == eight.at);
    CHECK(one.mapAtFirstFrame && eight.mapAtFirstFrame);
  }

  TEST("an agent's news should be sent as nav::AgentEvent about its entity, "
       "and a system after the navigation should hear it in the same update")
  {
    Specs specs;
    World world;
    AgentListener& listener = world.scene.addSystem<AgentListener>();
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);
    world.navigation.requestGoal(car, {.pose = {{10.0f, 0.0f}, 0.0f}});
    bool heardOnArrival = false;
    int arrivals = 0;

    for (double t = 0.0; t < 60.0; t += FRAME)
    {
      const bool before = statusOf(car) == nav::AgentStatus::Arrived;
      world.step();

      for (const Heard& e : listener.heard)
        if (e.agent == car && e.kind == nav::AgentEvent::Kind::Arrived)
        {
          ++arrivals;
          heardOnArrival =
              !before && statusOf(car) == nav::AgentStatus::Arrived;
        }

      if (arrivals > 0)
        break;
    }

    CHECK(arrivals == 1);
    CHECK(heardOnArrival);
    // Each event is heard once: not again at the next update.
    world.scene.update(FRAME);
    bool again = false;

    for (const Heard& e : listener.heard)
      again = again || e.kind == nav::AgentEvent::Kind::Arrived;

    CHECK(!again);
  }

  TEST("an agent sent into a solid should be proven blocked, its AgentEvent "
       "about the agent bringing what stands on its goal")
  {
    Specs specs;
    World world;
    world.solid({12.0f, 0.0f, 1.0f}, {6.0f, 6.0f, 2.0f});
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);
    world.navigation.requestGoal(car, {.pose = {{12.0f, 0.0f}, 0.0f}});
    const std::vector<Heard> events = world.run(car, 30.0);
    CHECK(statusOf(car) == nav::AgentStatus::Blocked);
    int blocked = 0;
    std::size_t blockers = 0;

    for (const Heard& e : events)
      if (e.agent == car && e.kind == nav::AgentEvent::Kind::Blocked)
      {
        ++blocked;
        blockers = e.blockers;
      }

    CHECK(blocked == 1);
    CHECK(blockers > 0u);
  }

  TEST("only obstacles added, moved or removed should be taken as changed, "
       "however many stand")
  {
    World world;

    for (int i = 0; i < 3000; ++i)
      world.solid({4.0f * static_cast<float>(i % 60),
                   20.0f + 5.0f * static_cast<float>(i / 60),
                   1.0f},
                  {0.6f, 0.6f, 2.0f});

    // Frames as a game runs them: its update, then its render phase, whose
    // transform pass makes the world caches the scan compares.
    const auto frames = [&world](int count)
    {
      for (int i = 0; i < count; ++i)
      {
        world.step();
        world.scene.render();
      }
    };
    // How many obstacles the profiler has been told changed in all.
    const std::filesystem::path report =
        std::filesystem::temp_directory_path() / "sfs-obstacles-changed.json";
    const auto changed = [&report]
    {
      profiling::endFrame();
      profiling::finish();
      std::ifstream in(report);
      const nlohmann::json counters = nlohmann::json::parse(in, nullptr, false)
                                          .value("counters", nlohmann::json());

      for (const nlohmann::json& row : counters)
        if (row.value("name", "") == "navigation/obstacles changed")
          return row.value("total", uint64_t{0});

      return uint64_t{0};
    };
    profiling::configure({.report = report});
    frames(2);
    const uint64_t built = changed();
    CHECK(built >= 3000u);
    frames(60);
    CHECK(changed() == built);

    Entity wall = world.solid({12.0f, 0.0f, 1.0f}, {1.0f, 8.0f, 2.0f});
    frames(2);
    const uint64_t added = changed();
    CHECK(added > built);
    wall.getComponent<TransformComponent>()->position = {16.0f, 0.0f, 1.0f};
    frames(2);
    const uint64_t moved = changed();
    CHECK(moved > added);
    world.scene.destroyEntity(wall);
    frames(2);
    CHECK(changed() > moved);
    profiling::configure({});
    std::filesystem::remove(report);
  }

  TEST("the costmap should change only when what's solid does: an agent's "
       "own collider or a dynamic body leaves it as it was, a parked "
       "kinematic body is built in, and plans keep the old costmap till the "
       "new one is in")
  {
    Specs specs;
    World world;
    world.solid({12.0f, 0.0f, 1.0f}, {1.0f, 8.0f, 2.0f});
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    world.step();
    const std::shared_ptr<const nav::CostmapSnapshot> before =
        world.navigation.world().map;
    CHECK(before != nullptr);

    // The agent's own collider grows and a dynamic box comes: neither is an
    // obstacle, so the costmap stays the one it was.
    car.getComponent<BoxCollider3DComponent>()->size.z = 2.0f;
    Entity crate = world.solid({-6.0f, -6.0f, 3.0f}, {1.0f, 1.0f, 1.0f});
    crate.addComponent<RigidBody3DComponent>();

    for (int frame = 0; frame < 30; ++frame)
      world.step();

    CHECK(world.navigation.world().map == before);

    // A kinematic box is parked, an obstacle to plan round: it's built in,
    // the old costmap planned with meanwhile.
    Entity parked = world.solid({6.0f, -6.0f, 0.5f}, {1.0f, 1.0f, 1.0f});
    RigidBody3DComponent body;
    body.kinematic = true;
    parked.addComponent<RigidBody3DComponent>(body);
    std::shared_ptr<const nav::CostmapSnapshot> map = before;
    bool keptMeanwhile = true;

    for (int frame = 0; frame < 600 && map == before; ++frame)
    {
      world.step();
      map = world.navigation.world().map;
      keptMeanwhile = keptMeanwhile && map != nullptr;
    }

    CHECK(keptMeanwhile);
    CHECK(map != nullptr && map != before);
    CHECK(holds(map.get(), parked, {6.0f, -6.0f}));
    CHECK(!holds(map.get(), crate, {-6.0f, -6.0f}));
    CHECK(!holds(before.get(), parked, {6.0f, -6.0f}));
  }

  TEST("a kinematic door that moves should be built into the next costmap "
       "where it went, its change met only near it, the tiles far from it "
       "shared with the costmap before")
  {
    World world;
    Entity door = world.solid({6.0f, 0.0f, 1.0f}, {0.2f, 3.0f, 2.0f});
    RigidBody3DComponent body;
    body.kinematic = true;
    door.addComponent<RigidBody3DComponent>(body);
    // A post far off, so the costmap has tiles there to share.
    world.solid({60.0f, 40.0f, 1.0f}, {0.3f, 0.3f, 2.0f});
    world.step();
    const std::shared_ptr<const nav::CostmapSnapshot> before =
        world.navigation.world().map;
    CHECK(holds(before.get(), door, {6.0f, 0.0f}));

    // It swings open: moved 3 m along its own line.
    door.getComponent<TransformComponent>()->position = {6.0f, 3.0f, 1.0f};
    const std::shared_ptr<const nav::CostmapSnapshot> after =
        nextMap(world, before);
    CHECK(after != nullptr && after != before);

    if (!before || !after || after == before)
      break;

    CHECK(after->revision() > before->revision());
    CHECK(holds(after.get(), door, {6.0f, 3.0f}));
    CHECK(
        after->changedSince(before->revision(), {{5.0f, -1.0f}, {7.0f, 1.0f}}));
    CHECK(!after->changedSince(
        before->revision(), {{59.0f, 39.0f}, {61.0f, 41.0f}}));
    CHECK(after->sharesTile(*before, {60.0f, 40.0f}));
    CHECK(
        !after->changedSince(after->revision(), {{5.0f, -1.0f}, {7.0f, 1.0f}}));
  }

  TEST("a parked trailer should be solid to plans till it's hitched, then "
       "the agent's own part, and solid again once it's unhitched")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity trailer = world.solid({-6.0f, 0.0f, 0.5f}, {4.0f, 2.0f, 1.0f});
    world.step();
    const glm::vec2 at{-6.0f, 0.0f};
    CHECK(holds(world.navigation.world().map.get(), trailer, at));

    NavHitch towed;
    towed.towed = trailer;
    car.getComponent<NavAgentComponent>()->hitch = towed;
    std::shared_ptr<const nav::CostmapSnapshot> map =
        nextMap(world, world.navigation.world().map);
    CHECK(!holds(map.get(), trailer, at));

    car.getComponent<NavAgentComponent>()->hitch.reset();
    map = nextMap(world, map);
    CHECK(holds(map.get(), trailer, at));
  }

  TEST("an agent sent off as it hitches a trailer should plan with the trailer "
       "its own, never as a solid behind it")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity trailer = world.solid({-4.0f, 0.0f, 0.5f}, {4.0f, 2.0f, 1.0f});
    world.step();
    world.step();

    NavHitch towed;
    towed.towed = trailer;
    towed.hitchBehind = 1.0f;
    towed.drawbar = 3.0f;
    car.getComponent<NavAgentComponent>()->hitch = towed;
    world.navigation.requestGoal(car, {.pose = {{30.0f, 0.0f}, 0.0f}});
    const std::vector<Heard> heard = world.run(car, 60.0);
    CHECK(std::ranges::any_of(heard,
                              [&](const Heard& e) {
                                return e.agent == car &&
                                       e.kind == nav::AgentEvent::Kind::Arrived;
                              }));
  }

  TEST("a new ground should go for what's planned and checked after it, over "
       "the same colliders, and a costmap held from before should keep the "
       "ground it had")
  {
    World world;
    world.solid({12.0f, 0.0f, 1.0f}, {1.0f, 8.0f, 2.0f});
    world.step();
    const nav::World before = world.navigation.world();
    CHECK(before.map != nullptr);

    // A box from 0.3 m to 1.5 m up meets the 2 m wall on level ground, and
    // clears it on ground 5 m up, where the wall's top is below its bottom.
    const nav::Box3 box{.back = -1.0f,
                        .bottom = 0.3f,
                        .front = 1.0f,
                        .half = 1.0f,
                        .top = 1.5f};
    const glm::vec2 atWall{12.0f, 0.0f};
    CHECK(touchesIn(before, box, atWall));

    world.navigation.setGround(std::make_shared<nav::LevelGround>(5.0f));
    const std::shared_ptr<const nav::CostmapSnapshot> map =
        nextMap(world, before.map);
    CHECK(map != nullptr && map != before.map);
    CHECK(!touchesIn(world.navigation.world(), box, atWall));
    CHECK(touchesIn(before, box, atWall));
  }

  TEST("an agent's weight should come from the scene's Gravity: on a scene "
       "pulling with half of it, it corners at half the sideways "
       "acceleration")
  {
    const auto cornering = [](float pull)
    {
      Specs specs;
      World world;

      if (pull != STANDARD_GRAVITY)
        world.scene.requireSceneData<Gravity>().acceleration = {
            0.0f, 0.0f, -pull};

      Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
      world.scene.update(FRAME);
      const nav::AgentSpec* spec =
          specOf(world, static_cast<nav::AgentId>(car.getId()));
      return spec ? spec->lateralAccel : 0.0f;
    };
    const float standard = cornering(STANDARD_GRAVITY);
    const float half = cornering(0.5f * STANDARD_GRAVITY);
    CHECK(standard > 0.0f);
    CHECK(std::abs(half - 0.5f * standard) < 1.0e-3f * standard);
  }

  TEST("a player at the wheel should drive the agent from where it was put, "
       "the system writing its transform, and hand it back where it stands")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);
    // Put somewhere by the game since the last update: driven from there.
    TransformComponent* t = car.getComponent<TransformComponent>();
    t->position = {5.0f, 3.0f, 0.0f};
    CHECK(world.navigation.takeWheel(car));
    CHECK(agentState(car)->handDriven());
    nav::Controls c;
    c.throttle = 1.0f;
    world.navigation.setControls(car, c);

    for (int i = 0; i < 60; ++i)
      world.scene.update(FRAME);

    const glm::vec3 at = hierarchy::worldPosition(car);
    CHECK(at.x > 5.5f && std::abs(at.y - 3.0f) < 1.0e-3f);
    world.navigation.handBack(car);

    for (int i = 0; i < 30; ++i)
      world.scene.update(FRAME);

    CHECK(!agentState(car)->handDriven());
    CHECK(glm::length(glm::vec2(hierarchy::worldPosition(car) - at)) < 0.5f);
  }

  TEST("a vehicle agent should drive by a derived spec (a game's "
       "TruckSpec) through its VehicleComponent, and one without a "
       "VehicleComponent should be left out")
  {
    Specs specs;
    World world;
    Entity truck = world.car({0.0f, 0.0f}, 0.0f, specs.truck);
    Entity bare = world.car({0.0f, 10.0f}, 0.0f, {});
    world.scene.update(FRAME);
    AssetRef<VehicleSpec> ref(specs.truck);
    CHECK(ref.get<TestTruckSpec>() != nullptr);
    CHECK(detail::scriptableObjects().list("sfs::VehicleSpec").size() == 2u);
    world.navigation.requestGoal(truck, {.pose = {{15.0f, 0.0f}, 0.0f}});
    world.navigation.requestGoal(bare, {.pose = {{15.0f, 10.0f}, 0.0f}});
    world.run(truck, 60.0);
    CHECK(statusOf(truck) == nav::AgentStatus::Arrived);
    CHECK(statusOf(bare) != nav::AgentStatus::Arrived);
    const glm::vec3 at = hierarchy::worldPosition(bare);
    CHECK(glm::length(glm::vec2(at) - glm::vec2(0.0f, 10.0f)) < 1.0e-3f);
  }

  TEST("towing and loading should slow its acceleration and braking, the "
       "grip its cornering: derived, never stored")
  {
    VehicleSpec spec;
    spec.mass = 5000.0f;
    spec.power = 75.0f;
    spec.brakeForce = 25.0f;
    nav::AgentSpec alone;
    nav::AgentSpec towing;
    nav::AgentSpec slippery;
    nav::vehicle::Rig rig;
    rig.effort = 1.0f;
    nav::vehicle::applySpec(
        alone, spec, {.wheelbase = 2.6f}, rig, STANDARD_GRAVITY);
    rig.extraMass = 5000.0f;
    nav::vehicle::applySpec(
        towing, spec, {.wheelbase = 2.6f}, rig, STANDARD_GRAVITY);
    rig.extraMass = 0.0f;
    rig.grip = 0.2f;
    nav::vehicle::applySpec(
        slippery, spec, {.wheelbase = 2.6f}, rig, STANDARD_GRAVITY);
    CHECK(alone.accel > 0.0f && towing.accel < alone.accel * 0.6f);
    CHECK(towing.brake < alone.brake * 0.6f);
    CHECK(slippery.lateralAccel < alone.lateralAccel * 0.5f);
    CHECK(std::abs(alone.minRadius - 2.6f / std::tan(glm::radians(27.5f))) <
          1.0e-3f);
  }

  TEST("one AgentSpec: the agent's spec should be applySpec of its "
       "VehicleSpec and the rig the game's provider gives (the game's planners "
       "call the same)")
  {
    Specs specs;
    World world;
    Entity truck = world.car({0.0f, 0.0f}, 0.0f, specs.truck);
    nav::vehicle::Rig given;
    given.extraMass = 1234.5f;
    given.grip = 0.437f;
    // Not the provider's effort counts, but the component's.
    given.effort = 0.9f;
    world.navigation.setRigProvider([&](const Entity&) { return given; });
    world.scene.update(FRAME);
    const nav::AgentSpec* driven = specOf(world, truck.getId());
    CHECK(driven != nullptr);
    const AssetRef<VehicleSpec> ref(specs.truck);
    nav::vehicle::Rig rig = given;
    rig.effort = NavAgentComponent{}.effort;
    nav::AgentSpec planned;
    nav::vehicle::applySpec(planned,
                            *ref.get(),
                            {.wheelbase = ref.get()->wheelbase},
                            rig,
                            STANDARD_GRAVITY);

    if (driven)
    {
      CHECK(driven->accel == planned.accel && driven->brake == planned.brake);
      CHECK(driven->lateralAccel == planned.lateralAccel);
      CHECK(driven->minRadius == planned.minRadius);
      // The spec's wheelbase wins.
      CHECK(driven->wheelbase == ref.get()->wheelbase);
    }

    // A load changed: re-derived, unrounded.
    given.extraMass = 1300.25f;
    world.scene.update(FRAME);
    rig.extraMass = given.extraMass;
    nav::vehicle::applySpec(planned,
                            *ref.get(),
                            {.wheelbase = ref.get()->wheelbase},
                            rig,
                            STANDARD_GRAVITY);
    CHECK(specOf(world, truck.getId())->accel == planned.accel);
    // Its spec edited as the editor edits it, saved and read again in place:
    // the stand at a change of direction is re-derived too.
    nlohmann::json edited = Specs::truckFields();
    edited["shuttleSeconds"] = 1.75f;
    specs.write("Truck", "TestTruckSpec", edited);
    detail::scriptableObjects().forget(specs.truck);
    detail::scriptableObjects().sync();
    CHECK(ref.get()->shuttleSeconds == 1.75f);
    world.scene.update(FRAME);
    CHECK(specOf(world, truck.getId())->shuttleSeconds == 1.75f);
  }

  TEST("a vehicle's fixed axle should be the agent's reference point: its "
       "pose is the axle's, the entity's origin stays where it is")
  {
    Specs specs;
    World world;
    Entity truck = world.car({4.0f, 2.0f}, 0.5f * nav::PI, specs.truck);
    // A wheel that doesn't steer, behind its origin.
    Entity wheel = world.scene.createEntity();
    wheel.addComponent<TransformComponent>(
        TransformComponent{glm::vec3(-1.5f, 0.0f, 0.4f)});
    wheel.addComponent<WheelComponent>();
    hierarchy::setParent(wheel, truck);
    world.scene.update(FRAME);
    const nav::Pose2 pose = agentState(truck)->where();
    CHECK(glm::length(pose.position - glm::vec2(4.0f, 0.5f)) < 1.0e-3f);
    CHECK(std::abs(pose.heading - 0.5f * nav::PI) < 1.0e-3f);
    world.scene.update(FRAME);
    CHECK(glm::length(glm::vec2(hierarchy::worldTransform(truck).position) -
                      glm::vec2(4.0f, 2.0f)) < 1.0e-3f);
  }

  TEST("its debug toggles should be offered as settings")
  {
    World world;
    bool paths = false;

    for (const ModuleSetting& s : world.navigation.settings())
      paths = paths || s.label == "Draw paths";

    CHECK(paths);
  }

  TEST("a part held on an agent (its child) should join its boxes; one "
       "left out (active false) should leave the fleet till it's back")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity tool = world.solid({-2.0f, 0.0f, 0.5f}, {1.0f, 3.0f, 1.0f});
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    const std::size_t alone = specOf(world, id)->boxes.size();
    hierarchy::setParentKeepWorld(tool, car);
    world.navigation.refresh(car);
    world.scene.update(FRAME);
    const nav::AgentSpec* spec = specOf(world, id);
    CHECK(spec->boxes.size() == alone + 1);
    CHECK(!spec->trailer);
    car.getComponent<NavAgentComponent>()->active = false;
    world.scene.update(FRAME);
    CHECK(!world.navigation.fleet().has(id));
    car.getComponent<NavAgentComponent>()->active = true;
    world.scene.update(FRAME);
    CHECK(world.navigation.fleet().has(id));
  }

  TEST("an agent's plans should count backing up at its own live price where "
       "it has one, never under 1, and at its vehicle's again without")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    const float own = specOf(world, id)->reversePenalty;
    car.getComponent<NavAgentComponent>()->reversePenalty = own + 3.0f;
    world.scene.update(FRAME);
    CHECK(specOf(world, id)->reversePenalty == own + 3.0f);
    car.getComponent<NavAgentComponent>()->reversePenalty = 0.5f;
    world.scene.update(FRAME);
    CHECK(specOf(world, id)->reversePenalty == 1.0f);
    car.getComponent<NavAgentComponent>()->reversePenalty.reset();
    world.scene.update(FRAME);
    CHECK(specOf(world, id)->reversePenalty == own);
  }

  TEST("a destroyed agent's hitch, speed cap and leave-out should go with it: "
       "a new agent on its reused id starts clean, in the fleet")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity tool = world.solid({-2.0f, 0.0f, 0.5f}, {1.0f, 3.0f, 1.0f});
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    const std::size_t alone = specOf(world, id)->boxes.size();
    NavHitch towing;
    towing.towed = tool;
    car.getComponent<NavAgentComponent>()->hitch = towing;
    car.getComponent<NavAgentComponent>()->speedCap = 0.0f;
    car.getComponent<NavAgentComponent>()->active = false;
    world.scene.update(FRAME);
    CHECK(!world.navigation.fleet().has(id));
    world.scene.destroyEntity(car);
    world.scene.flushEntities();
    Entity next = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    CHECK(static_cast<nav::AgentId>(next.getId()) == id);
    world.scene.update(FRAME);
    CHECK(world.navigation.fleet().has(id));
    CHECK(specOf(world, id)->boxes.size() == alone);
    const NavAgentComponent* fresh =
        next.getComponent<const NavAgentComponent>();
    CHECK(!fresh->hitch && fresh->active && std::isinf(fresh->speedCap));
  }

  TEST("a part held on an agent should be measured at its true size where "
       "it's held in the agent's own frame, never with the body's pitch baked "
       "in, and again on refresh() once it's moved")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    // A 3 m x 4 m x 1 m blade on the car, 5 m ahead of its origin, the car's
    // body pitched 5 degrees nose down on the ground.
    Entity blade = world.solid({5.0f, 0.0f, 1.0f}, {3.0f, 4.0f, 1.0f});
    CHECK(hierarchy::setParent(blade, car));
    car.getComponent<TransformComponent>()->rotation =
        glm::angleAxis(glm::radians(5.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    const nav::AgentSpec* spec = specOf(world, id);
    CHECK(spec && spec->boxes.size() == 2u && !spec->trailer);

    if (spec && spec->boxes.size() == 2u)
    {
      const nav::Box3 b = spec->boxes.back();
      CHECK(std::abs(b.back - 3.5f) < 1.0e-3f);
      CHECK(std::abs(b.front - 6.5f) < 1.0e-3f);
      CHECK(std::abs(b.half - 2.0f) < 1.0e-3f);
      CHECK(std::abs(b.bottom - 0.5f) < 1.0e-3f);
      CHECK(std::abs(b.top - 1.5f) < 1.0e-3f);
    }

    // Raised half a metre and pitched 14 degrees up by its lift.
    auto* held = blade.getComponent<TransformComponent>();
    held->position.z = 1.5f;
    held->rotation =
        glm::angleAxis(glm::radians(-14.0f), glm::vec3(0.0f, 1.0f, 0.0f));
    world.navigation.refresh(car);
    spec = specOf(world, id);
    CHECK(spec && spec->boxes.size() == 2u);

    if (spec && spec->boxes.size() == 2u)
    {
      const nav::Box3 b = spec->boxes.back();
      const float c = std::cos(glm::radians(14.0f));
      const float sn = std::sin(glm::radians(14.0f));
      CHECK(std::abs(b.front - (5.0f + 1.5f * c + 0.5f * sn)) < 1.0e-3f);
      CHECK(std::abs(b.back - (5.0f - 1.5f * c - 0.5f * sn)) < 1.0e-3f);
      CHECK(std::abs(b.top - (1.5f + 1.5f * sn + 0.5f * c)) < 1.0e-3f);
    }
  }

  TEST("a part put on an agent should leave the obstacles, and be one again "
       "taken off, without moving")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity part = world.solid({-2.0f, 0.0f, 0.5f}, {1.0f, 3.0f, 1.0f});
    const auto solid = [&]
    {
      const auto* obstacle = part.getComponent<const NavObstacleState>();
      return obstacle && !obstacle->shapes.empty();
    };
    world.step();
    world.step();
    CHECK(solid());
    CHECK(hierarchy::setParentKeepWorld(part, car));
    world.step();
    world.step();
    CHECK(!solid());
    CHECK(hierarchy::setParentKeepWorld(part, {}));
    world.step();
    world.step();
    CHECK(solid());
  }

  TEST("a towed trailer: its box measured from its axle (NavHitch::axle off "
       "its origin), its drawbar to that axle, and the angle it was left at "
       "taken while nothing moves the agent")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    // A 4 m x 2 m trailer, its axle 0.5 m behind its middle, swung 0.2 rad.
    Entity trailer = world.solid({-6.0f, 0.0f, 0.5f}, {4.0f, 2.0f, 1.0f});
    trailer.getComponent<TransformComponent>()->rotation =
        glm::angleAxis(0.2f, glm::vec3(0.0f, 0.0f, 1.0f));
    NavHitch towed;
    towed.towed = trailer;
    towed.hitchBehind = 1.0f;
    towed.drawbar = 4.0f;
    towed.axle = -0.5f;
    car.getComponent<NavAgentComponent>()->hitch = towed;
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    const nav::AgentSpec* spec = specOf(world, id);
    CHECK(spec && spec->trailer.has_value());

    if (spec && spec->trailer)
    {
      CHECK(std::abs(spec->trailer->drawbar - 4.0f) < 1.0e-4f);
      CHECK(std::abs(spec->trailer->boxes.front().back - -1.5f) < 1.0e-3f);
      CHECK(std::abs(spec->trailer->boxes.front().front - 2.5f) < 1.0e-3f);
    }

    CHECK(std::abs(agentState(car)->hitchNow() - -0.2f) < 1.0e-3f);
  }

  TEST("solid() should go by a speed cap written in the same step")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    // Across its way just ahead of it, about to move: its game is planning
    // its way, so it's never a static obstacle, and the car stands for its
    // body.
    Entity other = world.car({5.0f, -2.0f}, 0.5f * nav::PI, specs.car);
    world.scene.update(FRAME);
    world.navigation.setPlanning(other, true);
    const auto id = static_cast<nav::AgentId>(car.getId());
    NavAgentComponent* agent = car.getComponent<NavAgentComponent>();
    const nav::AgentSpec* spec = specOf(world, id);
    CHECK(spec != nullptr);
    const nav::AgentSpec planned = spec ? *spec : nav::AgentSpec{};
    world.navigation.setPath(car, straightPath(planned, 0.0f, 30.0f, 0.0f));
    // Stood for traffic past parkedAfter, and not yet twice that, when the
    // deadlock breaker would make the other a static obstacle.
    const double stood = 1.25 * world.navigation.fleet().settings().parkedAfter;

    for (double t = 0.0;
         t < 10.0 && agentState(car)->standingFor < static_cast<float>(stood);
         t += FRAME)
      world.step();

    CHECK(world.navigation.fleet().traffic().scheduleOf(id).why ==
          nav::TrafficSchedule::Why::Body);
    // Written with no update since: solid() judges by the cap as it is now.
    // Having stood that long for traffic, a cap of 0 makes it parked, a
    // static obstacle, as its game holds it; a cap it may drive by doesn't.
    agent->speedCap = 0.0f;
    const bool held = world.scene.navigation().solid(car);
    agent->speedCap = 4.0f;
    const bool driving = world.scene.navigation().solid(car);
    CHECK(held);
    CHECK(!driving);
  }

  TEST("a speed cap written on NavAgentComponent should hold the agent, read "
       "live by every order that plans and at its update")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    NavAgentComponent* agent = car.getComponent<NavAgentComponent>();
    const nav::AgentSpec* spec = specOf(world, id);
    CHECK(spec != nullptr);
    const nav::AgentSpec planned = spec ? *spec : nav::AgentSpec{};

    agent->speedCap = 0.0f;
    world.navigation.setPath(car, straightPath(planned, 0.0f, 30.0f, 0.0f));

    for (int frame = 0; frame < 90; ++frame)
      world.step();

    CHECK(agentState(car)->along() < 0.2f);
    agent->speedCap = 2.0f;
    world.navigation.planAhead(car, {});
    agent->speedCap = 1.5f;
    (void)world.navigation.planNow(car, {});
    agent->speedCap = 1.0f;
    world.navigation.requestGoal(car, {.pose = {{30.0f, 0.0f}, 0.0f}});
    agent->speedCap = 0.5f;
    world.step();
    CHECK(std::abs(agentState(car)->speed()) <= 0.5f + 1.0e-4f);
    agent->speedCap = std::numeric_limits<float>::infinity();
    float fastest = 0.0f;

    for (int frame = 0; frame < 150; ++frame)
    {
      world.step();
      fastest = std::max(fastest, agentState(car)->speed());
    }

    CHECK(fastest > 2.0f);
  }

  TEST("an agent's news should name the other agent it's about by its "
       "entity (AgentEvent::other)")
  {
    Specs specs;
    World world;
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity parked = world.car({20.0f, 0.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);
    const auto id = static_cast<nav::AgentId>(car.getId());
    const nav::AgentSpec* spec = specOf(world, id);
    CHECK(spec != nullptr);
    const nav::AgentSpec planned = spec ? *spec : nav::AgentSpec{};

    world.navigation.setPath(car, straightPath(planned, 0.0f, 40.0f, 0.0f));
    bool named = false;
    bool none = true;

    for (int frame = 0; frame < 30 * 10 && !named; ++frame)
    {
      world.step();

      for (auto [about, news] : world.agentNews.read())
      {
        if (news.kind == nav::AgentEvent::Kind::NeedsPlan && about == car)
          named = news.other == parked;

        none = none && news.other != about;
      }
    }

    CHECK(named);
    CHECK(none);
  }

  TEST("worldFor() should be the world an agent's plans see: the scene's "
       "colliders, the others standing about when asked for, and what it "
       "leaves out left out")
  {
    Specs specs;
    World world;
    Entity wall = world.solid({10.0f, 0.0f, 1.0f}, {1.0f, 4.0f, 2.0f});
    Entity car = world.car({0.0f, 0.0f}, 0.0f, specs.car);
    Entity other = world.car({0.0f, 10.0f}, 0.0f, specs.car);
    world.scene.update(FRAME);

    // Stood past parkedAfter, the other stands in the car's way.
    const double stood = 1.25 * world.navigation.fleet().settings().parkedAfter;

    for (double t = 0.0; t < stood; t += FRAME)
      world.step();

    const facility::Navigation agents = world.scene.navigation();
    CHECK(agents.solid(other));
    const nav::Box3 probe{.back = -0.5f,
                          .bottom = 0.0f,
                          .front = 0.5f,
                          .half = 0.5f,
                          .shift = 0.0f,
                          .top = 1.0f};
    const auto touches = [&](const nav::World& w, glm::vec2 at)
    { return touchesIn(w, probe, at); };
    const glm::vec2 atWall{10.0f, 0.0f};
    const glm::vec2 atOther{0.0f, 10.0f};

    // The scene's world has the wall and no agent; the car's has the other.
    CHECK(touches(agents.world(), atWall));
    CHECK(!touches(agents.world(), atOther));
    CHECK(touches(agents.worldFor(car), atWall));
    CHECK(touches(agents.worldFor(car), atOther));
    CHECK(!touches(agents.worldFor(car, {.others = false}), atOther));
    // Its own footprint is never in its own world.
    CHECK(!touches(agents.worldFor(car), {0.0f, 0.0f}));
    // What it leaves out, an agent or a collider, is left out.
    const auto otherId = static_cast<uint64_t>(other.getId());
    const auto wallId = static_cast<uint64_t>(wall.getId());
    CHECK(!touches(agents.worldFor(car, {.ignore = {otherId}}), atOther));
    CHECK(touches(agents.worldFor(car, {.ignore = {otherId}}), atWall));
    CHECK(!touches(agents.worldFor(car, {.ignore = {wallId}}), atWall));
    CHECK(touches(agents.worldFor(car, {.ignore = {wallId}}), atOther));
  }

  return testing::report("navigationSystemTests");
}
