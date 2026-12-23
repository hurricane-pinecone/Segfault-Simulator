#include "../../engine/tests/runtime/serialization/rigComponent.h"
#include "../../engine/tests/testHarness.h"
#include "build/fillParts.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"
#include "engine/core/util/atomicFile.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/assetStore/modelData.h"
#include "engine/runtime/assetStore/modelImporter.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/prefabComponents.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "partsTestSupport.h"
#include "scene/fieldEdits.h"
#include "scene/parts.h"
#include "scene/references.h"
#include "scene/unusedOverrides.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;
using sfs::Entity;

using namespace partsTests;
using sfs::testing3d::LogLines;

namespace
{
// A scene, with prefab files in memory.
struct World
{
  sfs::AssetStore store;
  sfs::Scene scene{0, sfs::SceneBackends{.assetStore = store}};
  std::map<std::string, json> prefabs;

  sfs::SceneSerializer serializer()
  {
    sfs::SceneSerializer out(sfs::reflect::types(), nullptr);
    out.setPrefabSource(
        [this](std::string_view name) -> std::optional<json>
        {
          const auto it = prefabs.find(std::string(name));
          return it == prefabs.end() ? std::nullopt
                                     : std::optional<json>(it->second);
        });
    return out;
  }

  Entity make(const std::string& name, const Entity& parent = {})
  {
    Entity entity = scene.createEntity();
    entity.addComponent<sfs::NameComponent>(name);

    if (parent.isValid())
      sfs::hierarchy::setParent(entity, parent);

    return entity;
  }
};

// A part field whose component isn't registered: its parts carry a
// "MissingComponent".
struct LooseComponent
{
  Entity part;
};

void registerLoose()
{
  if (sfs::reflect::types().find("LooseComponent"))
    return;

  sfs::reflect::TypeInfo type = sfs::reflect::componentType<LooseComponent>(
      "LooseComponent", "Loose", "tests");
  sfs::reflect::FieldInfo part;
  part.name = "part";
  part.displayName = "Part";
  part.kind = sfs::reflect::FieldKind::Entity;
  part.attributes.partType = "MissingComponent";
  part.address = [](void* object) -> void*
  { return &static_cast<LooseComponent*>(object)->part; };
  type.fields.push_back(std::move(part));
  sfs::reflect::types().add(std::move(type));
}

// A model of two one-triangle meshes (a model of one is a single part, with
// no nodes): Body and, below it, a node named `arm`.
void writeModel(const fs::path& file, const std::string& arm)
{
  // Three float positions (0,0,0), (1,0,0), (0,1,0) and the indices 0, 1, 2
  // (padded), as base64.
  const std::string buffer =
      "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIAAAA=";
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << R"({
    "asset": {"version": "2.0"},
    "scene": 0,
    "scenes": [{"nodes": [0]}],
    "nodes": [{"name": "Body", "mesh": 0, "children": [1]}, {"mesh": 1, "name": ")" +
                                               arm + R"("}],
    "meshes": [
      {"name": "A", "primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]},
      {"name": "B", "primitives": [{"attributes": {"POSITION": 0}, "indices": 1}]}
    ],
    "accessors": [
      {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
      {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}
    ],
    "bufferViews": [
      {"buffer": 0, "byteOffset": 0, "byteLength": 36},
      {"buffer": 0, "byteOffset": 36, "byteLength": 6}
    ],
    "buffers": [{"byteLength": 44, "uri": "data:application/octet-stream;base64,)" +
                                               buffer + R"("}]
  })";
}

} // namespace

int main()
{
  registerParts();
  registerFittings();
  registerLoose();

  TEST("Fill Parts should take the first match for one entity and every match "
       "for a list, in preorder, "
       "past Blender's copy numbers")
  {
    World w;
    Entity machine = w.make("Machine");
    const Entity body = w.make("Body", machine);
    const Entity arm = w.make("Arm.001", body);
    const Entity blade1 = w.make("Blade-1", body);
    const Entity blade2 = w.make("Blade-2", machine);
    const Entity otherArm = w.make("Arm", machine);
    machine.addComponent<PartsComponent>();
    w.scene.flushEntities();

    LogLines log;
    CHECK(parts::fill(machine, partsType(), true).changed == 2u);
    const PartsComponent* filled = machine.getComponent<PartsComponent>();
    CHECK(filled->arm == arm);
    CHECK(filled->blades == std::vector<Entity>({blade1, blade2}));
    CHECK(log.count("2 entities are its part (named \"Arm\")") == 1u);
    CHECK(otherArm.isValid());
    // Already filled: nothing changes.
    CHECK(parts::fill(machine, partsType(), true).changed == 0u);

    // Only what's empty, as a component just added.
    machine.getComponent<PartsComponent>()->arm = body;
    machine.getComponent<PartsComponent>()->blades.clear();
    CHECK(parts::fill(machine, partsType(), true, true).changed == 1u);
    CHECK(machine.getComponent<PartsComponent>()->arm == body);
    CHECK(machine.getComponent<PartsComponent>()->blades.size() == 2u);

    // fillAll: every component below the root too.
    Entity inner = w.make("Inner", machine);
    w.make("Arm", inner);
    inner.addComponent<PartsComponent>();
    w.scene.flushEntities();
    // The root's arm, the inner one's arm, and the inner one's blades: none
    // are below it, so they're the machine's.
    CHECK(parts::fillAll(machine).changed == 3u);
    CHECK(inner.getComponent<PartsComponent>()->arm ==
          childNamed(inner, "Arm"));
    CHECK(inner.getComponent<PartsComponent>()->blades ==
          std::vector<Entity>({blade1, blade2}));
  }

  TEST("opening a prefab should refill part fields whose target was renamed or "
       "didn't resolve, and keep one "
       "whose part is gone")
  {
    World w;
    LogLines log;
    // The saved arm names nothing (its node renamed in the model): kept, empty.
    w.prefabs["asset:rig"] = rigPrefab({{"arm", "99"}, {"blades", {"2", "3"}}});
    Entity rig = w.serializer().instantiate("asset:rig", w.scene);
    w.scene.flushEntities();
    CHECK(!rig.getComponent<PartsComponent>()->arm.isValid());
    CHECK(references::keptValue(
              rig, partsType(), partsType().fields[0], references::NO_ITEM) !=
          nullptr);
    CHECK(*references::keptValue(
              rig, partsType(), partsType().fields[0], references::NO_ITEM) ==
          "99");

    CHECK(parts::heal(rig, "Rig.prefab").changed == 1u);
    CHECK(rig.getComponent<PartsComponent>()->arm == childNamed(rig, "Arm"));
    CHECK(log.count(
              "Rig.prefab: Rig PartsComponent.arm no longer holds its part") ==
          1u);
    // Once set, the kept value is dropped when saved.
    rig.removeComponent<sfs::PrefabInstanceComponent>();
    CHECK(w.serializer().savePrefab(
              rig, true)["root"]["PartsComponent"]["arm"] == "1");

    // A target named otherwise now is refilled; with no part left, kept.
    childNamed(rig, "Arm").getComponent<sfs::NameComponent>()->name = "Elbow";
    CHECK(parts::heal(rig, "Rig.prefab").changed == 0u);
    CHECK(rig.getComponent<PartsComponent>()->arm == childNamed(rig, "Elbow"));
    CHECK(log.count("nothing below Rig is its part (named \"Arm\")") == 1u);

    // An empty field stays empty.
    rig.getComponent<PartsComponent>()->arm = Entity();
    CHECK(parts::heal(rig, "Rig.prefab").changed == 0u);
    CHECK(!rig.getComponent<PartsComponent>()->arm.isValid());

    // A target deleted since it was set is refilled by name, and logged.
    const Entity elbow = childNamed(rig, "Elbow");
    rig.getComponent<PartsComponent>()->arm = elbow;
    w.scene.destroyEntity(elbow);
    const Entity arm = w.make("Arm", rig);
    w.scene.flushEntities();
    const std::size_t logged = log.count(
        "Rig.prefab: Rig PartsComponent.arm no longer holds its part");
    CHECK(parts::heal(rig, "Rig.prefab").changed == 1u);
    CHECK(rig.getComponent<PartsComponent>()->arm == arm);
    CHECK(log.count(
              "Rig.prefab: Rig PartsComponent.arm no longer holds its part") ==
          logged + 1);
  }

  TEST("a reference copied to another selected object should name that "
       "object's own part; one outside its "
       "prefab the same entity; one it has no place for nothing")
  {
    World w;
    w.prefabs["asset:rig"] = rigPrefab({{"arm", "1"}, {"blades", {"2"}}});
    const Entity a = w.serializer().instantiate("asset:rig", w.scene);
    const Entity b = w.serializer().instantiate("asset:rig", w.scene);
    const Entity lamp = w.make("Lamp");
    w.scene.flushEntities();

    const Entity armA = a.getComponent<PartsComponent>()->arm;
    const Entity armB = b.getComponent<PartsComponent>()->arm;
    CHECK(armA != armB);
    const auto& type = partsType();
    const auto& arm = type.fields[0];
    const auto value = [&](const Entity& holder, bool prefabContent = false)
    {
      return references::comparable(
          holder, type, arm, type.component.get(holder), prefabContent);
    };
    // Compared relatively: the same part of each.
    CHECK(value(a) == json("1"));
    CHECK(value(b) == json("1"));
    CHECK(references::comparable(
              a, type, type.fields[1], type.component.get(a), false) ==
          json({"2"}));

    CHECK(references::copied(armA, a, b, false) == std::optional<Entity>(armB));
    CHECK(references::copied(lamp, a, b, false) == std::optional<Entity>(lamp));
    CHECK(references::copied(Entity(), a, b, false) ==
          std::optional<Entity>(Entity()));
    w.scene.destroyBranch(childNamed(b, "Arm"));
    w.scene.flushEntities();
    LogLines log;
    CHECK(!references::copied(armA, a, b, false).has_value());
    CHECK(log.count("has no entity at its place") == 1u);

    // A prefab's content open on its own: named from the top of its branch.
    Entity open = w.make("Open");
    Entity part = w.make("Part", open);
    part.addComponent<sfs::PrefabLinkComponent>(sfs::PrefabLinkComponent{4});
    open.addComponent<PartsComponent>(PartsComponent{part, {}});
    w.scene.flushEntities();
    CHECK(references::contextRoot(part, true) == open);
    CHECK(value(open, true) == json("4"));
    CHECK(references::namePath(part, Entity()) == "Open/Part");
  }

  TEST("a scene's own entities have no context root: a reference to one is "
       "copied as it is")
  {
    World w;
    Entity group1 = w.make("Group 1");
    Entity group2 = w.make("Group 2");
    Entity x = w.make("X", group1);
    Entity y = w.make("Y", group2);
    // Parts of an instance moved out keep their link, so the old fallback to
    // the branch's top would have named the other group.
    x.addComponent<sfs::PrefabLinkComponent>(sfs::PrefabLinkComponent{1});
    y.addComponent<sfs::PrefabLinkComponent>(sfs::PrefabLinkComponent{1});
    x.addComponent<PartsComponent>(PartsComponent{group1, {}});
    y.addComponent<PartsComponent>();
    w.scene.flushEntities();
    const auto& type = partsType();
    CHECK(!references::contextRoot(x, false).isValid());
    CHECK(references::copy(type,
                           type.fields[0],
                           x,
                           type.component.get(x),
                           y,
                           type.component.get(y),
                           false));
    CHECK(y.getComponent<PartsComponent>()->arm == group1);
    // And the two compare as different targets.
    y.getComponent<PartsComponent>()->arm = group2;
    CHECK(references::comparable(
              x, type, type.fields[0], type.component.get(x), false) !=
          references::comparable(
              y, type, type.fields[0], type.component.get(y), false));
  }

  TEST("clearing a Missing reference on several selected objects should clear "
       "each one's kept value, and lists' kept values stay with their items")
  {
    World w;
    w.prefabs["asset:rig"] =
        rigPrefab({{"arm", "99"}, {"blades", {"2", "98", "97"}}});
    const Entity a = w.serializer().instantiate("asset:rig", w.scene);
    const Entity b = w.serializer().instantiate("asset:rig", w.scene);
    w.scene.flushEntities();
    const auto& type = partsType();
    const auto& arm = type.fields[0];
    const auto& blades = type.fields[1];
    const auto value = [&](const Entity& holder, const auto& field)
    {
      return references::comparable(
          holder, type, field, type.component.get(holder), false);
    };
    // Missing isn't None.
    CHECK(value(a, arm) == json({{"missing", "99"}}));
    CHECK(value(a, arm) != json());

    // The first is cleared, and copied to the other, as the Inspector does.
    const json before = value(a, arm);
    references::forgetKept(a, type, arm, references::NO_ITEM);
    CHECK(value(a, arm) != before); // so the copy happens
    CHECK(references::copy(
        type, arm, a, type.component.get(a), b, type.component.get(b), false));
    // A list item taken out of the first, then copied.
    a.getComponent<PartsComponent>()->blades.erase(
        a.getComponent<PartsComponent>()->blades.begin() + 1);
    references::editKeptItems(
        a, type, blades, {fieldEdits::ListOp::Remove, 1}, 3);
    CHECK(references::copy(type,
                           blades,
                           a,
                           type.component.get(a),
                           b,
                           type.component.get(b),
                           false));

    for (const Entity& each : {a, b})
    {
      const json saved = w.serializer().instanceEntry(each);
      CHECK(saved["$overrides"][""]["PartsComponent"] ==
            json({{"arm", nullptr}, {"blades", {"2", "97"}}}));
    }
  }

  TEST("references held outside an instance should name its new entities once "
       "it's rebuilt")
  {
    World w;
    w.prefabs["asset:rig"] =
        rigPrefab({{"arm", "1"}, {"blades", json::array()}});
    const Entity rig = w.serializer().instantiate("asset:rig", w.scene);
    Entity lamp = w.make("Lamp");
    Entity pole = w.make("Pole");
    w.scene.flushEntities();
    lamp.addComponent<PartsComponent>(
        PartsComponent{childNamed(rig, "Arm"), {rig, pole}});
    w.scene.flushEntities();

    const auto rebuild = [&](const Entity& root)
    {
      const std::vector<references::Inbound> inbound =
          references::inboundTo(w.scene, root);
      const json entry = w.serializer().instanceEntry(root);
      w.scene.destroyBranch(root);
      w.scene.flushEntities();
      const Entity made = w.serializer().loadEntity(entry, w.scene);
      w.scene.flushEntities();
      references::restore(inbound, made, w.scene);
      return made;
    };

    // By its path in the instance (no scene ids given yet).
    CHECK(references::inboundTo(w.scene, rig).size() == 2u);
    const Entity again = rebuild(rig);
    CHECK(lamp.getComponent<PartsComponent>()->arm == childNamed(again, "Arm"));
    CHECK(lamp.getComponent<PartsComponent>()->blades[0] == again);
    CHECK(lamp.getComponent<PartsComponent>()->blades[1] == pole);

    // By the scene id a save gave it.
    w.serializer().save(w.scene);
    const std::vector<references::Inbound> inbound =
        references::inboundTo(w.scene, again);
    CHECK(inbound.size() == 2u && inbound[0].sceneId.has_value());
    const Entity third = rebuild(again);
    CHECK(lamp.getComponent<PartsComponent>()->arm == childNamed(third, "Arm"));
    CHECK(lamp.getComponent<PartsComponent>()->blades[0] == third);
  }

  TEST("a kept reference should be forgotten when cleared, and move up with "
       "its list's items")
  {
    World w;
    w.prefabs["asset:rig"] =
        rigPrefab({{"arm", "98"}, {"blades", {"2", "97", "96"}}});
    const Entity rig = w.serializer().instantiate("asset:rig", w.scene);
    w.scene.flushEntities();
    const auto& arm = partsType().fields[0];
    const auto& blades = partsType().fields[1];
    CHECK(*references::keptValue(rig, partsType(), blades, 1) == "97");
    references::editKeptItems(
        rig, partsType(), blades, {fieldEdits::ListOp::Remove, 1}, 3);
    rig.getComponent<PartsComponent>()->blades.erase(
        rig.getComponent<PartsComponent>()->blades.begin() + 1);
    CHECK(*references::keptValue(rig, partsType(), blades, 1) == "96");
    // Moved and duplicated, the kept values go with their items.
    std::vector<Entity>& items = rig.getComponent<PartsComponent>()->blades;
    const fieldEdits::ListEdit up{fieldEdits::ListOp::Move, 1, 0};
    references::editKeptItems(rig, partsType(), blades, up, items.size());
    fieldEdits::applyListEdit(items, up);
    CHECK(*references::keptValue(rig, partsType(), blades, 0) == "96");
    references::editKeptItems(rig, partsType(), blades, up, items.size());
    fieldEdits::applyListEdit(items, up);
    const fieldEdits::ListEdit twice{fieldEdits::ListOp::Duplicate, 1};
    references::editKeptItems(rig, partsType(), blades, twice, items.size());
    fieldEdits::applyListEdit(items, twice);
    CHECK(*references::keptValue(rig, partsType(), blades, 2) == "96");
    const fieldEdits::ListEdit drop{fieldEdits::ListOp::Remove, 2};
    references::editKeptItems(rig, partsType(), blades, drop, items.size());
    fieldEdits::applyListEdit(items, drop);
    references::forgetKept(rig, partsType(), arm, references::NO_ITEM);
    CHECK(references::keptValue(rig, partsType(), arm, references::NO_ITEM) ==
          nullptr);

    const json saved = w.serializer().instanceEntry(rig);
    CHECK(saved["$overrides"][""]["PartsComponent"] ==
          json({{"arm", nullptr}, {"blades", {"2", "96"}}}));
  }

  TEST("unused overrides of a renamed model node should be reattached with the "
       "nodes below it, or removed")
  {
    World w;
    // The model's nodes as its file has them now: "Arm/2" (a "/" in its name,
    // escaped in its path) was OldArm.
    const std::vector<std::string> paths = {
        "Body", "Body/Arm\\/2", "Body/Arm\\/2/Hand", "Body/Leg"};
    const std::vector<std::string> names = {"Body", "Arm/2", "Hand", "Leg"};
    std::vector<sfs::ModelNode> nodes(paths.size());

    for (std::size_t i = 0; i < paths.size(); ++i)
    {
      nodes[i].name = names[i];
      nodes[i].parent = i == 0 ? -1 : (i == 2 ? 1 : 0);
      nodes[i].id = sfs::stableNodeId(paths[i]);
    }

    CHECK(paths[1] == "Body/" + sfs::nodeNameSegment("Arm/2"));
    const auto id = [&](const std::string& path)
    { return std::to_string(sfs::stableNodeId(path)); };
    json body = named("Body", {{"$id", nodes[0].id}});
    json arm = named("Arm/2", {{"$id", nodes[1].id}});
    arm["children"] = json::array({named("Hand", {{"$id", nodes[2].id}})});
    body["children"] = json::array({arm, named("Leg", {{"$id", nodes[3].id}})});
    json model = named("Model");
    model["children"] = json::array({body});
    w.prefabs["asset:model"] = {
        {"formatVersion", 2}, {"model", true}, {"root", model}};

    LogLines log;
    const json entry = {{"$prefab", "asset:model"},
                        {"$overrides",
                         {{id("Body/OldArm"), moved(2)},
                          {id("Body/OldArm/Hand"), moved(3)},
                          {id("Gone"), moved(4)}}},
                        {"$removed", {id("Body/Missing")}}};
    sfs::SceneSerializer serializer = w.serializer();
    Entity root = serializer.loadEntity(entry, w.scene);
    w.scene.flushEntities();
    std::vector<unusedOverrides::Unused> unused = unusedOverrides::of(root);
    CHECK(unused.size() == 4u);

    const Entity armNow = childNamed(childNamed(root, "Body"), "Arm/2");
    const std::map<std::string, std::string> moves =
        unusedOverrides::renamedNodeMoves(root, armNow, "OldArm", nodes, paths);
    CHECK(moves == std::map<std::string, std::string>(
                       {{id("Body/OldArm"), id(paths[1])},
                        {id("Body/OldArm/Hand"), id(paths[2])}}));

    json edited = serializer.instanceEntry(root);
    unusedOverrides::move(edited, moves);
    // One moved onto an override the entry already has merges into it.
    unusedOverrides::move(edited, {{id("Gone"), id("Body/Leg")}});
    unusedOverrides::remove(edited, unused[3]);
    CHECK(!edited.contains("$removed"));
    w.scene.destroyBranch(root);
    w.scene.flushEntities();
    root = serializer.loadEntity(edited, w.scene);
    w.scene.flushEntities();
    CHECK(unusedOverrides::of(root).empty());
    const Entity bodyNow = childNamed(root, "Body");
    CHECK(childNamed(bodyNow, "Arm/2")
              .getComponent<sfs::TransformComponent>()
              ->position.z == 2.0f);
    CHECK(childNamed(childNamed(bodyNow, "Arm/2"), "Hand")
              .getComponent<sfs::TransformComponent>()
              ->position.z == 3.0f);
    CHECK(childNamed(bodyNow, "Leg")
              .getComponent<sfs::TransformComponent>()
              ->position.z == 4.0f);
  }

  TEST("Fill Parts by component should take every node carrying it, nested "
       "ones too; by name and component, only a node with both")
  {
    World w;
    Entity machine = w.make("Machine");
    const Entity body = w.make("Body", machine);
    Entity front = w.make("Socket-Front", body);
    Entity mount = w.make("Mount", front);
    Entity deep = w.make("Socket-Deep", mount);
    w.make("Light", body); // named as the light, but no socket
    Entity light = w.make("Light.001", machine);
    w.make("Plain", machine);
    machine.addComponent<FittingsComponent>();

    front.addComponent<SocketComponent>();
    deep.addComponent<SocketComponent>();
    light.addComponent<SocketComponent>();
    w.scene.flushEntities();
    CHECK(parts::isPart(fittingsType().fields[0]));
    CHECK(parts::hasParts(fittingsType()));

    LogLines log;
    const parts::Filled filled = parts::fill(machine, fittingsType(), true);
    CHECK(filled.changed == 2u);
    CHECK(filled.lost == 0u);
    const FittingsComponent* fittings =
        machine.getComponent<FittingsComponent>();
    CHECK(fittings->sockets == std::vector<Entity>({front, deep, light}));
    CHECK(fittings->light == light);
    CHECK(log.count("Machine FittingsComponent.sockets -> Body/Socket-Front, "
                    "Body/Socket-Front/Mount/Socket-Deep, Light.001") == 1u);
    CHECK(parts::fits(light, fittingsType().fields[1]));
    CHECK(!parts::fits(childNamed(body, "Light"), fittingsType().fields[1]));
    CHECK(!parts::fits(mount, fittingsType().fields[0]));
  }

  TEST("a part field with nothing below its entity should be filled from the "
       "rest of its prefab, and one with parts below it from those alone")
  {
    World w;
    // A prefab's content, as its tab has it: the root is no instance.
    Entity machine = w.make("Machine");
    Entity hitch = w.make("Hitch", machine);
    const Entity body = w.make("Body", machine);
    Entity side = w.make("Socket-Side", body);
    Entity rear = w.make("Light-Rear", machine);
    side.addComponent<SocketComponent>();
    rear.addComponent<SocketComponent>();
    hitch.addComponent<SocketComponent>(); // its own entity is never a part
    hitch.addComponent<FittingsComponent>();
    w.scene.flushEntities();

    // The same entities in a scene are in no instance: nothing to widen to.
    CHECK(parts::fill(hitch, fittingsType(), false).changed == 0u);

    CHECK(parts::fill(hitch, fittingsType(), true).changed == 2u);
    CHECK(hitch.getComponent<FittingsComponent>()->sockets ==
          std::vector<Entity>({side, rear}));
    CHECK(hitch.getComponent<FittingsComponent>()->light == rear);

    // A part below it now: that one, not the prefab's.
    Entity own = w.make("Light-Own", hitch);
    own.addComponent<SocketComponent>();
    w.scene.flushEntities();
    CHECK(parts::fill(hitch, fittingsType(), true).changed == 2u);
    CHECK(hitch.getComponent<FittingsComponent>()->sockets ==
          std::vector<Entity>({own}));
    CHECK(hitch.getComponent<FittingsComponent>()->light == own);

    // In a scene, an instance's part looks through the whole instance.
    w.prefabs["asset:rig"] = rigPrefab({{"arm", "1"}, {"blades", {"2", "3"}}});
    w.prefabs["asset:rig"]["root"]["children"].push_back(
        named("Hook", {{"$id", 4}, {"FittingsComponent", json::object()}}));
    w.prefabs["asset:rig"]["root"]["children"][0]["SocketComponent"] =
        json::object();
    const Entity rig = w.serializer().instantiate("asset:rig", w.scene);
    w.scene.flushEntities();
    const Entity hook = childNamed(rig, "Hook");
    CHECK(parts::fill(hook, fittingsType(), false).changed == 1u);
    CHECK(hook.getComponent<FittingsComponent>()->sockets ==
          std::vector<Entity>({childNamed(rig, "Arm")}));
  }

  TEST("a part field with no part anywhere should keep its value, counted as "
       "lost when it holds what isn't its part; an unregistered component "
       "should fit nothing")
  {
    World w;
    Entity machine = w.make("Machine");
    Entity hitch = w.make("Hitch", machine);
    const Entity plain = w.make("Plain", machine);
    hitch.addComponent<FittingsComponent>();
    w.scene.flushEntities();

    LogLines log;
    parts::Filled filled = parts::fill(hitch, fittingsType(), true);
    CHECK(filled.changed == 0u && filled.lost == 0u);
    CHECK(log.count("Hitch FittingsComponent.light: nothing below Hitch or "
                    "elsewhere in Machine is its part (named \"Light*\" with "
                    "SocketComponent); left as it was") == 1u);

    hitch.getComponent<FittingsComponent>()->light = plain;
    filled = parts::fill(hitch, fittingsType(), true);
    CHECK(filled.changed == 0u && filled.lost == 1u);
    CHECK(hitch.getComponent<FittingsComponent>()->light == plain);
    filled = parts::heal(machine, "Machine.prefab");
    CHECK(filled.changed == 0u && filled.lost == 1u);

    Entity loose = w.make("Loose", machine);
    loose.addComponent<LooseComponent>();
    w.make("Part", loose);
    w.scene.flushEntities();
    const sfs::reflect::TypeInfo& looseType =
        *sfs::reflect::types().find("LooseComponent");
    CHECK(parts::fill(loose, looseType, true).changed == 0u);
    CHECK(!loose.getComponent<LooseComponent>()->part.isValid());
    CHECK(log.count("its part's component MissingComponent isn't a registered "
                    "component") == 1u);
  }

  TEST("healing should keep a target that is still its part and refill one "
       "that lost its component")
  {
    World w;
    Entity machine = w.make("Machine");
    Entity first = w.make("Light-1", machine);
    Entity second = w.make("Light-2", machine);
    first.addComponent<SocketComponent>();
    second.addComponent<SocketComponent>();
    machine.addComponent<FittingsComponent>(
        FittingsComponent{{first, second}, second});
    w.scene.flushEntities();

    CHECK(parts::heal(machine, "Machine.prefab").changed == 0u);
    CHECK(machine.getComponent<FittingsComponent>()->light == second);

    second.removeComponent<SocketComponent>();
    w.scene.flushEntities();
    LogLines log;
    CHECK(parts::heal(machine, "Machine.prefab").changed == 2u);
    CHECK(machine.getComponent<FittingsComponent>()->light == first);
    CHECK(machine.getComponent<FittingsComponent>()->sockets ==
          std::vector<Entity>({first}));
    CHECK(log.count("Machine.prefab: Machine FittingsComponent.light no longer "
                    "holds its part") == 1u);
  }

  TEST("--fill-parts' exit code should fail a dry run with anything to fill "
       "or a part lost, and any run that couldn't read or write")
  {
    FillPartsReport report;
    CHECK(fillPartsExitCode(report, true) == 1);
    report.ok = true;
    CHECK(fillPartsExitCode(report, true) == 0);
    report.lost = 1;
    CHECK(fillPartsExitCode(report, true) == 2);
    CHECK(fillPartsExitCode(report, false) == 0);
    report.lost = 0;
    report.changed.push_back({"prefabs/Rig.prefab", 1});
    CHECK(fillPartsExitCode(report, true) == 2);
    CHECK(fillPartsExitCode(report, false) == 0);
    report.ok = false;
    CHECK(fillPartsExitCode(report, false) == 1);
  }

  TEST("a model file changed should heal the part fields of every prefab "
       "placing it, edited in place")
  {
    constexpr const char* MODEL_ID = "9123456789abcdef0123456789abcdef";
    const fs::path project = fs::temp_directory_path() / "sfs-model-heal-test";
    fs::remove_all(project);
    const fs::path model = project / "assets" / "machine.gltf";
    writeModel(model, "Arm");
    writeMeta(model, MODEL_ID);
    const std::string arm =
        "1/" + std::to_string(sfs::stableNodeId("Body/Arm"));
    const std::string renamed =
        "1/" + std::to_string(sfs::stableNodeId("Body/Arm.001"));

    // Two prefabs placing the model, and one that doesn't.
    const auto placing = [&](const std::string& name)
    {
      json root = named(
          name,
          {{"PartsComponent", {{"arm", arm}, {"blades", json::array()}}}});
      root["children"] = json::array(
          {{{"$id", 1}, {"$prefab", std::string("asset:") + MODEL_ID}}});
      return json{{"formatVersion", 2}, {"root", root}};
    };
    const fs::path crane = project / "prefabs" / "Crane.prefab";
    const fs::path digger = project / "prefabs" / "Digger.prefab";
    const fs::path fence = project / "prefabs" / "Fence.prefab";
    writeFile(crane, placing("Crane"));
    writeMeta(crane, "a123456789abcdef0123456789abcdef");
    writeFile(digger, placing("Digger"));
    writeMeta(digger, "b123456789abcdef0123456789abcdef");
    writeFile(fence, {{"formatVersion", 2}, {"root", named("Fence")}});
    writeMeta(fence, "c123456789abcdef0123456789abcdef");
    const std::string fenceBefore = readText(fence);

    sfs::AssetDatabase database(project,
                                sfs::AssetDatabase::Mode::ReadOnly,
                                sfs::AssetDatabase::projectFolders());
    std::vector<std::string> written;
    const PrefabWriter write =
        [&](const sfs::AssetRecord& prefab, const std::string& text)
    {
      written.push_back(prefab.path.generic_string());
      return sfs::writeFileAtomically(database.absolutePath(prefab), text);
    };
    const std::vector<sfs::AssetId> models = {*sfs::AssetId::parse(MODEL_ID)};

    // As it is, nothing is stale.
    FillPartsReport report = healModelPrefabs(database, models, write);
    CHECK(report.ok && report.prefabs == 2u && report.changed.empty());

    // The arm renamed in the model: its saved id no longer resolves.
    writeModel(model, "Arm.001");
    fs::last_write_time(
        model, fs::last_write_time(model) + std::chrono::seconds(2));
    CHECK(!database.refresh());
    CHECK(database.takeModified() == models);
    CHECK(!database.refresh());
    CHECK(database.takeModified().empty());

    LogLines log;
    report = healModelPrefabs(database, models, write);
    CHECK(report.ok && report.prefabs == 2u);
    CHECK(report.changed.size() == 2u);
    CHECK(written == std::vector<std::string>(
                         {"prefabs/Crane.prefab", "prefabs/Digger.prefab"}));
    CHECK(log.count("prefabs/Crane.prefab: Crane PartsComponent.arm no longer "
                    "holds its part") == 1u);

    for (const fs::path& prefab : {crane, digger})
    {
      const std::optional<json> healed =
          sfs::SceneSerializer::readJsonFile(prefab);
      CHECK(healed &&
            (*healed)["root"]["PartsComponent"]["arm"] == json(renamed));
    }

    CHECK(readText(fence) == fenceBefore);
    fs::remove_all(project);
  }

  TEST("--fill-parts should fill a project's prefabs as Fill Parts does: a dry "
       "run writing nothing")
  {
    const fs::path project = fs::temp_directory_path() / "sfs-fill-parts-test";
    fs::remove_all(project);
    const fs::path rig = project / "prefabs" / "Rig.prefab";
    // Its blades not in the file yet, and a mesh component with only some of
    // its fields: neither may change but for the part values.
    json rigFile = rigPrefab({{"arm", nullptr}});
    const json body =
        named("Body",
              {{"$id", 4},
               {"sfs::MeshRendererComponent", {{"mesh", "builtin:cube"}}}});
    rigFile["root"]["children"].push_back(body);
    writeFile(rig, rigFile);
    writeMeta(rig, "7123456789abcdef0123456789abcdef");
    const fs::path fence = project / "prefabs" / "Fence.prefab";
    writeFile(fence, {{"formatVersion", 2}, {"root", named("Fence")}});
    writeMeta(fence, "8123456789abcdef0123456789abcdef");
    const std::string rigBefore = readText(rig);
    const std::string fenceBefore = readText(fence);

    const FillPartsReport dry = fillProjectParts(project, "all", false);
    CHECK(dry.ok);
    CHECK(fillPartsExitCode(dry, true) == 2);
    CHECK(dry.prefabs == 2u);
    CHECK(dry.changed.size() == 1u &&
          dry.changed[0].path == "prefabs/Rig.prefab" &&
          dry.changed[0].fields == 2u);
    CHECK(readText(rig) == rigBefore);

    const FillPartsReport one =
        fillProjectParts(project, "prefabs/Rig.prefab", true);
    CHECK(one.ok && one.prefabs == 1u && one.changed.size() == 1u);
    CHECK(readText(fence) == fenceBefore);
    // Only the part values' text changed: every other byte is as it was.
    std::string expected = rigBefore;
    const std::string arm = "\"arm\": null";
    const std::size_t at = expected.find(arm);
    CHECK(at != std::string::npos);

    if (at != std::string::npos)
      expected.replace(
          at, arm.size(), "\"arm\": \"1\",\n      \"blades\": [\"2\", \"3\"]");

    CHECK(readText(rig) == expected);
    const std::optional<json> written = sfs::SceneSerializer::readJsonFile(rig);
    CHECK(written && (*written)["root"]["PartsComponent"] ==
                         json({{"arm", "1"}, {"blades", {"2", "3"}}}));
    CHECK(written && (*written)["root"]["children"][3] == body);

    // What it wrote loads as authored references.
    World w;
    w.prefabs["asset:rig"] = *written;
    const Entity loaded = w.serializer().instantiate("asset:rig", w.scene);
    w.scene.flushEntities();
    CHECK(loaded.getComponent<PartsComponent>()->arm ==
          childNamed(loaded, "Arm"));
    CHECK(loaded.getComponent<PartsComponent>()->blades ==
          std::vector<Entity>(
              {childNamed(loaded, "Blade-1"), childNamed(loaded, "Blade-2")}));

    // A hand pick that still fits (a second arm, Blender's copy of it):
    // filling again replaces it with the first, healing keeps it, so a heal
    // dry run passes.
    json picked = *written;
    picked["root"]["children"].push_back(named("Arm.001", {{"$id", 5}}));
    picked["root"]["PartsComponent"]["arm"] = "5";
    writeFile(rig, picked);
    CHECK(fillPartsExitCode(fillProjectParts(project, "all", false), true) ==
          2);
    CHECK(fillPartsExitCode(
              fillProjectParts(project, "all", false, true), true) == 0);
    writeFile(rig, *written);

    // A second run changes nothing; an unknown prefab is reported.
    CHECK(fillProjectParts(project, "all", true).changed.empty());
    CHECK(fillPartsExitCode(fillProjectParts(project, "all", false), true) ==
          0);
    CHECK(!fillProjectParts(project, "prefabs/Nothing.prefab", true).ok);
    fs::remove_all(project);
  }

  TEST("--fill-parts should change no byte of a prefab but its part values: "
       "nested model instances, their overrides and added entities, keys in "
       "any order, defaults left out and old component names all kept")
  {
    constexpr const char* MODEL_ID = "d123456789abcdef0123456789abcdef";
    const fs::path project =
        fs::temp_directory_path() / "sfs-fill-parts-bytes-test";
    fs::remove_all(project);
    const fs::path model = project / "assets" / "machine.gltf";
    writeModel(model, "Arm");
    writeMeta(model, MODEL_ID);
    const std::map<std::string, std::string> names = {
        {"MODEL", MODEL_ID},
        {"BODY", std::to_string(sfs::stableNodeId("Body"))},
        {"ARM", std::to_string(sfs::stableNodeId("Body/Arm"))}};
    const auto spelled = [&](std::string text)
    {
      for (const auto& [from, to] : names)
        for (std::size_t at = text.find(from); at != std::string::npos;
             at = text.find(from, at + to.size()))
          text.replace(at, from.size(), to);

      return text;
    };

    // Written by hand, not as the editor writes. The model's nodes have
    // meshes, which a headless run doesn't load.
    const fs::path crane = project / "prefabs" / "Crane.prefab";
    const std::string craneBefore = spelled(R"({
  "formatVersion": 2,
  "root": {
    "sfs::NameComponent": {
      "name": "Crane"
    },
    "PartsComponent": {
      "arm": null
    },
    "children": [
      {
        "$id": 1,
        "$prefab": "asset:MODEL",
        "$overrides": {
          "ARM": {
            "SocketComponent": {}
          },
          "BODY": {
            "sfs::TransformComponent": {
              "position": [0.0, 0.5, 0.0]
            },
            "PartsComponent": {
              "blades": [],
              "arm": null
            }
          }
        },
        "$added": [
          {
            "$parent": "BODY",
            "sfs::NameComponent": {
              "name": "Lamp"
            },
            "FittingsComponent": {
              "light": null
            }
          }
        ]
      },
      {
        "$id": 2,
        "sfs::NameComponent": {
          "name": "Hook"
        },
        "FittingsComponent": {}
      },
      {
        "$id": 3,
        "sfs::NameComponent": {
          "name": "Cab"
        },
        "sfs::MeshRendererComponent": {
          "mesh": "builtin:cube"
        }
      }
    ]
  }
}
)");
    const std::string craneFilled = spelled(R"({
  "formatVersion": 2,
  "root": {
    "sfs::NameComponent": {
      "name": "Crane"
    },
    "PartsComponent": {
      "arm": "1/ARM"
    },
    "children": [
      {
        "$id": 1,
        "$prefab": "asset:MODEL",
        "$overrides": {
          "ARM": {
            "SocketComponent": {}
          },
          "BODY": {
            "sfs::TransformComponent": {
              "position": [0.0, 0.5, 0.0]
            },
            "PartsComponent": {
              "blades": [],
              "arm": "ARM"
            }
          }
        },
        "$added": [
          {
            "$parent": "BODY",
            "sfs::NameComponent": {
              "name": "Lamp"
            },
            "FittingsComponent": {
              "light": null,
              "sockets": ["ARM"]
            }
          }
        ]
      },
      {
        "$id": 2,
        "sfs::NameComponent": {
          "name": "Hook"
        },
        "FittingsComponent": {
          "sockets": ["1/ARM"]
        }
      },
      {
        "$id": 3,
        "sfs::NameComponent": {
          "name": "Cab"
        },
        "sfs::MeshRendererComponent": {
          "mesh": "builtin:cube"
        }
      }
    ]
  }
}
)");
    // Read under its new name, a component keeps its old one in the file
    // until the editor next saves it. A member the file lacks goes in before
    // the first that sorts after it.
    const fs::path winch = project / "prefabs" / "Winch.prefab";
    const std::string winchBefore = R"({
  "formatVersion": 2,
  "root": {
    "sfs::NameComponent": {
      "name": "Winch"
    },
    "sfs::TransformComponent": {
      "position": [0.0, 0.0, 0.0]
    },
    "FittingsComponent": {
      "sockets": []
    },
    "PartsComponent": {
      "blades": []
    },
    "children": [
      {
        "$id": 1,
        "sfs::NameComponent": {
          "name": "Drum"
        },
        "sfs::TransformComponent": {
          "position": [0.0, 1.0, 0.0]
        },
        "SocketComponent": {}
      },
      {
        "$id": 2,
        "sfs::NameComponent": {
          "name": "Arm"
        }
      }
    ]
  }
}
)";
    const std::string winchFilled = R"({
  "formatVersion": 2,
  "root": {
    "sfs::NameComponent": {
      "name": "Winch"
    },
    "sfs::TransformComponent": {
      "position": [0.0, 0.0, 0.0]
    },
    "FittingsComponent": {
      "sockets": ["1"]
    },
    "PartsComponent": {
      "arm": "2",
      "blades": []
    },
    "children": [
      {
        "$id": 1,
        "sfs::NameComponent": {
          "name": "Drum"
        },
        "sfs::TransformComponent": {
          "position": [0.0, 1.0, 0.0]
        },
        "SocketComponent": {}
      },
      {
        "$id": 2,
        "sfs::NameComponent": {
          "name": "Arm"
        }
      }
    ]
  }
}
)";

    for (const auto& [path, text] :
         {std::pair{crane, craneBefore}, std::pair{winch, winchBefore}})
    {
      fs::create_directories(path.parent_path());
      std::ofstream(path, std::ios::binary) << text;
    }

    writeMeta(crane, "e123456789abcdef0123456789abcdef");
    writeMeta(winch, "f123456789abcdef0123456789abcdef");

    const FillPartsReport dry = fillProjectParts(project, "all", false);
    CHECK(dry.ok && dry.prefabs == 2u && dry.changed.size() == 2u);
    CHECK(readText(crane) == craneBefore);
    CHECK(readText(winch) == winchBefore);

    const FillPartsReport filled = fillProjectParts(project, "all", true);
    CHECK(filled.ok && filled.changed.size() == 2u);
    CHECK(filled.changed.size() == 2u && filled.changed[0].fields == 4u &&
          filled.changed[1].fields == 2u);
    CHECK(readText(crane) == craneFilled);
    CHECK(readText(winch) == winchFilled);

    // What it wrote opens to what was filled: nothing is left to fill.
    const FillPartsReport again = fillProjectParts(project, "all", false);
    CHECK(again.ok && again.changed.empty());
    CHECK(fillPartsExitCode(again, true) == 0);
    fs::remove_all(project);
  }

  return testing::report("referencesTests");
}
