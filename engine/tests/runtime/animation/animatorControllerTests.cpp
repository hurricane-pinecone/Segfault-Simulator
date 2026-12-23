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

#include <cmath>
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

// A .gltf of two joints side by side, "Legs" (with a triangle) and "Arms":
// "Walk" slides both up glTF's y (the engine's z) over a second, "Swing"
// both along x (its "hit" marker half way, in its import settings).
void writeLayeredModel(const fs::path& file)
{
  std::vector<uint8_t> buffer;
  append(buffer, std::vector<float>{0, 0, 0, 1, 0, 0, 0, 1, 0}); // 36 bytes
  append(buffer, std::vector<uint16_t>{0, 1, 2, 0});             // 8 bytes
  append(buffer, std::vector<float>{0, 1});                      // 8 bytes
  append(buffer, std::vector<float>{0, 0, 0, 0, 1, 0});          // 24 bytes
  append(buffer, std::vector<float>{0, 0, 0, 1, 0, 0});          // 24 bytes
  std::ofstream(file) << R"({
    "asset": {"version": "2.0"},
    "scene": 0,
    "scenes": [{"nodes": [0, 1]}],
    "nodes": [{"name": "Legs", "mesh": 0}, {"name": "Arms"}],
    "meshes": [{"name": "Legs", "primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}],
    "animations": [
      {"name": "Walk",
       "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}},
                    {"sampler": 0, "target": {"node": 1, "path": "translation"}}],
       "samplers": [{"input": 2, "output": 3}]},
      {"name": "Swing",
       "channels": [{"sampler": 0, "target": {"node": 0, "path": "translation"}},
                    {"sampler": 0, "target": {"node": 1, "path": "translation"}}],
       "samplers": [{"input": 2, "output": 4}]}],
    "accessors": [
      {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
      {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"},
      {"bufferView": 2, "componentType": 5126, "count": 2, "type": "SCALAR", "min": [0], "max": [1]},
      {"bufferView": 3, "componentType": 5126, "count": 2, "type": "VEC3"},
      {"bufferView": 4, "componentType": 5126, "count": 2, "type": "VEC3"}
    ],
    "bufferViews": [
      {"buffer": 0, "byteOffset": 0, "byteLength": 36},
      {"buffer": 0, "byteOffset": 36, "byteLength": 6},
      {"buffer": 0, "byteOffset": 44, "byteLength": 8},
      {"buffer": 0, "byteOffset": 52, "byteLength": 24},
      {"buffer": 0, "byteOffset": 76, "byteLength": 24}
    ],
    "buffers": [{"byteLength": 100, "uri": "data:application/octet-stream;base64,)" +
                             base64(buffer) + R"("}]
  })";
}

// A project with the model (its Attack clip's "hit" marker at half way, in
// its import settings) and a controller: Idle, and Attack while
// `attacking`, at `speed` times its pace.
struct Project
{
  explicit Project(float upperWeight = 1.0f)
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
        << ScriptableObjects::fileContents("sfs::AnimatorController", fields)
               .dump(2);

    // The two-joint model: Walk on the whole body, and an "Upper" layer over
    // the arms (by `upperWeight`) swinging while `attacking`.
    writeLayeredModel(root / "assets" / "layered.gltf");
    std::ofstream(root / "assets" / "layered.gltf.meta") << R"({
      "formatVersion": 1, "id": "0123456789abcdef0123456789abcd03",
      "settings": {"markers": {"Swing": [{"time": 0.5, "name": "hit"}]}}})";
    const nlohmann::json layered = {
        {"parameters",
         {{{"name", "attacking"}, {"type", "Bool"}, {"initial", 0.0f}}}},
        {"states", {{{"name", "Walk"}, {"clip", "Walk"}}}},
        {"layers",
         {{{"name", "Upper"},
           {"joints", {"Arms"}},
           {"weight", upperWeight},
           {"states",
            {{{"name", "None"}}, {{"name", "Swing"}, {"clip", "Swing"}}}},
           {"transitions",
            {{{"from", "None"},
              {"to", "Swing"},
              {"fade", 0.0f},
              {"conditions",
               {{{"parameter", "attacking"}, {"test", "IsTrue"}}}}},
             {{"from", "Swing"},
              {"to", "None"},
              {"fade", 0.0f},
              {"conditions",
               {{{"parameter", "attacking"}, {"test", "IsFalse"}}}}}}}}}}};
    std::ofstream(root / "assets" / "Layered.asset")
        << ScriptableObjects::fileContents("sfs::AnimatorController", layered)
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
  explicit World(Project& project, bool controlled = true, bool layered = false)
  {
    store.setDatabase(project.database.get());
    manager.setSceneBackends(&backends);
    scene = manager.createScene<StandardScene>();
    reader = &scene->addSystem<MarkerReader>();
    rig = scene->createEntity();
    rig.addComponent<NameComponent>("Rig");
    rig.addComponent<TransformComponent>();
    AnimatorComponent animator;
    animator.source =
        "asset:" +
        project.idOf(layered ? "layered.gltf" : "box.gltf").toString();

    if (controlled)
      animator.controller.setAsset(
          project.idOf(layered ? "Layered.asset" : "Body.asset"));
    else
      animator.clip = "Attack";

    rig.addComponent<AnimatorComponent>(animator);

    for (const char* name : layered ? std::vector<const char*>{"Legs", "Arms"}
                                    : std::vector<const char*>{"Box"})
    {
      Entity part = scene->createEntity();
      part.addComponent<NameComponent>(name);
      part.addComponent<TransformComponent>();
      hierarchy::setParent(part, rig);
      parts.push_back(part);
    }
  }

  // Where a part (by its place: Box, or Legs then Arms) is now.
  glm::vec3 at(std::size_t part) const
  {
    return parts[part].getComponent<const TransformComponent>()->position;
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
  std::vector<Entity> parts;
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

  TEST("a layer should move its joints' branches only, over the base")
  {
    Project project;
    World world(project, true, true);
    facility::Animation animation = world.scene->animation();
    world.run(0.25);
    CHECK(world.at(0).z > 0.1f); // walking
    CHECK(world.at(1).z > 0.1f);
    CHECK(std::abs(world.at(1).x) < 1e-4f);
    animation.setBool(world.rig, animationName("attacking"), true);
    world.run(0.25);
    CHECK(animation.inState(world.rig, animationName("Swing")));
    CHECK(animation.inState(world.rig, animationName("Walk")));
    CHECK(world.at(0).z > 0.1f); // the legs still walk
    CHECK(std::abs(world.at(0).x) < 1e-4f);
    CHECK(world.at(1).x > 0.1f); // the arms swing
    CHECK(std::abs(world.at(1).z) < 1e-4f);
    animation.setBool(world.rig, animationName("attacking"), false);
    world.run(0.1);
    CHECK(std::abs(world.at(1).x) < 1e-4f); // None: the base shows through
    CHECK(world.at(1).z > 0.1f);
  }

  TEST("a layer's weight should mix its pose with the base's")
  {
    Project project(0.5f);
    World world(project, true, true);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, animationName("attacking"), true);
    world.run(0.5);
    CHECK(world.at(1).x > 0.1f);
    CHECK(world.at(1).z > 0.1f);
    CHECK(std::abs(world.at(1).x - world.at(1).z) < 0.05f);
  }

  TEST("a layer's markers should come as news, as the base's do")
  {
    Project project;
    World world(project, true, true);
    facility::Animation animation = world.scene->animation();
    animation.setBool(world.rig, animationName("attacking"), true);
    world.run(2.05);
    CHECK(world.hits() == 2u);
  }

  TEST("a layer moving a joint the model hasn't should leave the rest alone")
  {
    Project project;
    World world(project, true, true);
    AnimatorComponent* animator = world.rig.getComponent<AnimatorComponent>();
    world.run(0.1);
    CHECK(animator->layerPlayback.size() == 1u);
    CHECK(animator->binding.layerMasks.size() == 3u); // Rig, Legs, Arms
    CHECK(animator->binding.layerMasks[2] == 1);
    CHECK(animator->binding.layerMasks[1] == 0);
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
