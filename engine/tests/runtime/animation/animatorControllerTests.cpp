#include "../../testHarness.h"
#include "../rendering/mockRenderer.h"
#include "engine/core/animation/animationName.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/animatorComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/ragdollComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/core/events/eventConsumer.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/util/allocationMetrics.h"
#include "engine/runtime/animation/animationMarkerEvent.h"
#include "engine/runtime/animation/animationSystem.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/animation.h"
#include "engine/runtime/rendering/standardScene.h"
#include "engine/runtime/sceneManager/sceneManager.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace sfs;
namespace fs = std::filesystem;

namespace
{

constexpr AnimationName ATTACKING = animationName("attacking");
constexpr AnimationName HIT = animationName("hit");
constexpr AnimationName SPEED = animationName("speed");

std::string base64(const std::vector<uint8_t>& bytes)
{
  static const char* digits =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;

  for (std::size_t i = 0; i < bytes.size(); i += 3)
  {
    const uint32_t n = (bytes[i] << 16) |
                       (i + 1 < bytes.size() ? bytes[i + 1] << 8 : 0) |
                       (i + 2 < bytes.size() ? bytes[i + 2] : 0);
    out += digits[(n >> 18) & 63];
    out += digits[(n >> 12) & 63];
    out += i + 1 < bytes.size() ? digits[(n >> 6) & 63] : '=';
    out += i + 2 < bytes.size() ? digits[n & 63] : '=';
  }

  return out;
}

template <typename T>
void append(std::vector<uint8_t>& out, const std::vector<T>& values)
{
  const auto* bytes = reinterpret_cast<const uint8_t*>(values.data());
  out.insert(out.end(), bytes, bytes + values.size() * sizeof(T));
}

// A .gltf of one triangle, "Box", with two one-second clips sliding it along
// x, "Idle" and "Attack".
void writeModel(const fs::path& file)
{
  std::vector<uint8_t> buffer;
  append(buffer, std::vector<float>{0, 0, 0, 1, 0, 0, 0, 1, 0}); // 36 bytes
  append(buffer, std::vector<uint16_t>{0, 1, 2, 0});             // 8 bytes
  append(buffer, std::vector<float>{0, 1});                      // 8 bytes
  append(buffer, std::vector<float>{0, 0, 0, 1, 0, 0});          // 24 bytes
  std::ofstream(file) << R"({
    "asset": {"version": "2.0"},
    "scene": 0,
    "scenes": [{"nodes": [0]}],
    "nodes": [{"name": "Box", "mesh": 0}],
    "meshes": [{"name": "Box", "primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
    "animations": [
      {"name": "Idle",
       "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}],
       "samplers": [{"input": 2, "output": 3}]},
      {"name": "Attack",
       "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}}],
       "samplers": [{"input": 2, "output": 3}]}],
    "accessors": [
      {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
      {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"},
      {"bufferView": 2, "componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1]},
      {"bufferView": 3, "componentType": 5126, "count": 2, "type": "VEC3"}
    ],
    "bufferViews": [
      {"buffer": 0, "byteOffset": 0, "byteLength": 36},
      {"buffer": 0, "byteOffset": 36, "byteLength": 6},
      {"buffer": 0, "byteOffset": 44, "byteLength": 8},
      {"buffer": 0, "byteOffset": 52, "byteLength": 24}
    ],
    "buffers": [{"byteLength": 76, "uri": "data:application/octet-stream;base64,)" +
                             base64(buffer) + R"("}]
  })";
}

// A project with the model (its Attack clip's "hit" marker at half way, in
// its import settings) and a controller: Idle, and Attack while
// `attacking`, at `speed` times its pace.
struct Project
{
  Project()
  {
    fs::remove_all(root);
    fs::create_directories(root / "assets");
    writeModel(root / "assets" / "box.gltf");
    std::ofstream(root / "assets" / "box.gltf.meta") << R"({
      "formatVersion": 1, "id": "0123456789abcdef0123456789abcd02",
      "settings": {"markers": {"Attack": [{"time": 0.5, "name": "hit"}]}}})";
    const nlohmann::json fields = {
        {"parameters",
         {{{"name", "attacking"}, {"type", "Bool"}, {"initial", 0.0f}},
          {{"name", "speed"}, {"type", "Float"}, {"initial", 1.0f}}}},
        {"states",
         {{{"name", "Idle"}, {"clip", "Idle"}},
          {{"name", "Attack"},
           {"clip", "Attack"},
           {"speedParameter", "speed"}}}},
        {"transitions",
         {{{"from", "Idle"},
           {"to", "Attack"},
           {"fade", 0.0f},
           {"conditions", {{{"parameter", "attacking"}, {"test", "IsTrue"}}}}},
          {{"from", "Attack"},
           {"to", "Idle"},
           {"fade", 0.0f},
           {"conditions",
            {{{"parameter", "attacking"}, {"test", "IsFalse"}}}}}}}};
    std::ofstream(root / "assets" / "Body.asset")
        << ScriptableObjects::fileContents("AnimatorController", fields)
               .dump(2);
    database = std::make_unique<AssetDatabase>(
        root, AssetDatabase::Mode::ReadWrite, std::vector<fs::path>{"assets"});
    detail::scriptableObjects().setCatalogue(database.get());
  }

  ~Project()
  {
    detail::scriptableObjects().setCatalogue(nullptr);
    database.reset();
    fs::remove_all(root);
  }

  /** @return the id of an asset, by its path under assets/ */
  AssetId idOf(const std::string& path) const
  {
    const AssetRecord* record = database->findByPath("assets/" + path);
    return record ? record->id : AssetId{};
  }

  std::unique_ptr<AssetDatabase> database;
  fs::path root = fs::temp_directory_path() / "sfsAnimatorControllerTests";
};

// Reads the marker news, as a game system would.
class MarkerReader : public System
{
public:
  void create() override { markers = consumer<AnimationMarkerEvent>(); }

  void update(double) override
  {
    for (auto [about, news] : markers.read())
      heard.push_back(news.marker);
  }

  std::vector<AnimationName> heard;
  EventConsumer<AnimationMarkerEvent> markers;
};

// A scene playing the project's model under the controller (or not).
struct World
{
  explicit World(Project& project, bool controlled = true)
  {
    store.setDatabase(project.database.get());
    manager.setSceneBackends(&backends);
    scene = manager.createScene<StandardScene>();
    reader = &scene->addSystem<MarkerReader>();
    rig = scene->createEntity();
    rig.addComponent<NameComponent>("Rig");
    rig.addComponent<TransformComponent>();
    AnimatorComponent animator;
    animator.source = "asset:" + project.idOf("box.gltf").toString();

    if (controlled)
      animator.controller.setAsset(project.idOf("Body.asset"));
    else
      animator.clip = "Attack";

    rig.addComponent<AnimatorComponent>(animator);
    Entity box = scene->createEntity();
    box.addComponent<NameComponent>("Box");
    box.addComponent<TransformComponent>();
    hierarchy::setParent(box, rig);
  }

  const AnimatorComponent& animator() const
  {
    return *rig.getComponent<const AnimatorComponent>();
  }

  // Runs `seconds` in 1/60 s frames.
  void run(double seconds)
  {
    for (double t = 0.0; t < seconds - 1e-9; t += 1.0 / 60.0)
      scene->update(1.0 / 60.0);
  }

  std::size_t hits() const
  {
    std::size_t count = 0;

    for (const AnimationName marker : reader->heard)
      count += marker == HIT ? 1 : 0;

    return count;
  }

  AssetStore store;
  testing3d::MockRenderer renderer;
  SceneBackends backends{.assetStore = store, .renderer = &renderer};
  SceneManager manager;
  MarkerReader* reader = nullptr;
  Entity rig;
  StandardScene* scene = nullptr;
};

} // namespace

int main()
{
  TEST("an animator with a controller should start in its first state and "
       "follow its parameters")
  {
    Project project;
    World world(project);
    world.run(0.1);
    facility::Animation animation = world.scene->animation();
    CHECK(animation.inState(world.rig, animationName("Idle")));
    CHECK(world.animator().clip == "Idle");
    CHECK(animation.getFloat(world.rig, SPEED) == 1.0f);
    animation.setBool(world.rig, ATTACKING, true);
    world.run(0.1);
    CHECK(animation.inState(world.rig, animationName("Attack")));
    CHECK(world.animator().clip == "Attack");
    animation.setBool(world.rig, ATTACKING, false);
    world.run(0.1);
    CHECK(animation.inState(world.rig, animationName("Idle")));
  }

  TEST("a previewed animator should follow its controller while editing")
  {
    Project project;
    World world(project);
    AnimationSystem& system = world.scene->getSystem<AnimationSystem>();
    system.setLive(false);
    world.run(0.1);
    system.setPreview(world.rig, true);
    const float before = world.animator().time;
    world.run(0.3);
    CHECK(world.animator().time != before);
    system.setParameter(world.rig, ATTACKING, 1.0f);
    world.run(0.1);
    CHECK(system.inState(world.rig, animationName("Attack")));
  }

  TEST("a parameter set before the model loads should be kept")
  {
    Project project;
    World world(project);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, ATTACKING, true);
    world.run(0.1);
    CHECK(animation.inState(world.rig, animationName("Attack")));
  }

  TEST("a clip's marker should come as news about its animator, once a pass")
  {
    Project project;
    World world(project);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, ATTACKING, true);
    world.run(2.05);
    // Attack starts about a frame in: it passes half way twice in 2 s.
    CHECK(world.hits() == 2u);
  }

  TEST("a faster state should pass its markers more often")
  {
    Project project;
    World world(project);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, ATTACKING, true);
    animation.setFloat(world.rig, SPEED, 2.0f);
    world.run(2.05);
    CHECK(world.hits() == 4u);
  }

  TEST("a held animator, or a seek, should pass no marker")
  {
    Project project;
    World world(project, false);
    world.run(0.1);
    world.rig.getComponent<AnimatorComponent>()->playing = false;
    world.run(1.0);
    CHECK(world.hits() == 0u);
    world.rig.getComponent<AnimatorComponent>()->time = 0.9f;
    world.run(0.05);
    CHECK(world.hits() == 0u);
  }

  TEST("an animator without a controller should pass its clip's markers")
  {
    Project project;
    World world(project, false);
    world.run(1.05);
    CHECK(world.hits() == 1u);
    CHECK(world.animator().clip == "Attack");
  }

  TEST("a limp ragdoll should hold the state machine and its markers")
  {
    Project project;
    World world(project);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, ATTACKING, true);
    world.run(0.1);
    RagdollComponent ragdoll;
    ragdoll.simulating = true;
    world.rig.addComponent<RagdollComponent>(ragdoll);
    world.run(2.0);
    CHECK(world.hits() == 0u);
    world.rig.getComponent<RagdollComponent>()->simulating = false;
    world.run(1.0);
    CHECK(world.hits() == 1u);
  }

  TEST("steady updates of an animator with a controller should allocate "
       "nothing")
  {
    Project project;
    World world(project);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, ATTACKING, true);
    world.run(1.0);

    if (!memoryTrackingAvailable())
      continue;

    MemoryMetrics& metrics = getMemoryMetrics();
    const std::size_t before = metrics.allocationCount.load();
    {
      ScopedMemoryTracking tracking(MemoryTrackingPhase::Update);

      for (int i = 0; i < 30; ++i)
        world.scene->update(1.0 / 60.0);
    }
    CHECK(metrics.allocationCount.load() == before);
  }

  return testing::report("animatorControllerTests");
}
