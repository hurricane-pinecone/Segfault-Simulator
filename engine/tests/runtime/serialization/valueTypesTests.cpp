#include "../../testHarness.h"
#include "../rendering/mockRenderer.h"
#include "Banner.h"
#include "Door.h"
#include "EnemyDef.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/reflection/enumSet.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/sceneData/shaderGlobals.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "PropDef.h"
#include "registerValueTypes.h"
#include "rigComponent.h"
#include "Spawner.h"

#include <glm/glm/ext/vector_float3.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

// Enums, sets of their values, structs and lists in reflected fields, as
// sfs-codegen reflects them (from the headers in valueTypes/), saved and
// loaded.
using namespace sfs;
using sfs::testing3d::LogLines;
using sfs::testing3d::MockRenderer;
using json = nlohmann::json;

namespace
{

// A scene, plus prefab files in memory.
struct World
{
  AssetStore store;
  MockRenderer renderer;
  Scene scene{0, SceneBackends{.assetStore = store, .renderer = &renderer}};
  std::map<std::string, json> prefabs;

  SceneSerializer serializer()
  {
    SceneSerializer out(reflect::types(), nullptr);
    out.setPrefabSource(
        [this](std::string_view name) -> std::optional<json>
        {
          const auto it = prefabs.find(std::string(name));
          return it == prefabs.end() ? std::nullopt
                                     : std::optional<json>(it->second);
        });
    return out;
  }

  Entity find(const std::string& name)
  {
    scene.update(0.0);

    for (Entity entity : scene.entities())
      if (const NameComponent* named = entity.getComponent<NameComponent>();
          named && named->name == name)
        return entity;

    return {};
  }

  // Save, clear and load the scene again.
  void reload()
  {
    const json saved = serializer().save(scene);

    for (Entity entity : scene.entities())
      scene.destroyEntity(entity);

    scene.update(0.0);
    serializer().load(saved, scene);
  }
};

// Events, lists and components hold prefab references and arrays of them,
// so they must move without throwing.
static_assert(std::is_nothrow_move_constructible_v<PrefabRef> &&
              std::is_nothrow_move_assignable_v<PrefabRef>);
static_assert(std::is_nothrow_move_constructible_v<tests::Banner> &&
              std::is_nothrow_move_assignable_v<tests::Banner>);
static_assert(std::is_nothrow_move_constructible_v<std::array<PrefabRef, 2>> &&
              std::is_nothrow_move_assignable_v<std::array<PrefabRef, 2>>);

const reflect::TypeInfo& typeOf(std::string_view name)
{
  return *reflect::types().find(name);
}

// An object's reflected fields, as saved.
template <typename T>
json save(std::string_view type, T& object)
{
  return SceneSerializer(reflect::types(), nullptr)
      .saveObject(typeOf(type), &object);
}

// An object's reflected fields loaded from `fields`.
template <typename T>
void load(std::string_view type, T& object, const json& fields)
{
  SceneSerializer(reflect::types(), nullptr)
      .loadObject(typeOf(type), &object, fields);
}

// A scriptable object's fields, as saved (handed round as its base).
json saveAsset(tests::EnemyDef& enemy)
{
  return SceneSerializer(reflect::types(), nullptr)
      .saveObject(
          typeOf("tests::EnemyDef"), static_cast<ScriptableObject*>(&enemy));
}

} // namespace

int main()
{
  tests::registerValueTypes(reflect::types());

  TEST("value structs should be registered under their class-qualified names")
  {
    const reflect::TypeInfo* hinge =
        reflect::types().find("tests::Door::Hinge");
    CHECK(hinge != nullptr);
    CHECK(hinge && hinge->kind == reflect::TypeKind::Struct);
    CHECK(hinge && hinge->displayName == "Hinge");
    CHECK(reflect::types().find("tests::Wave") != nullptr);

    const reflect::FieldInfo& swing = typeOf("tests::Door").fields[0];
    CHECK(swing.kind == reflect::FieldKind::Enum);
    CHECK(swing.enumType && swing.enumType->name == "Swing");
    CHECK(swing.enumType && swing.enumType->values.size() == 4u);
    // Every field holding one enum points at its one description.
    const reflect::FieldInfo& gate = typeOf("tests::Wave").fields[3];
    CHECK(gate.enumType == swing.enumType);
  }

  TEST("an enum should save by name, and load by name, alias or number")
  {
    tests::Door door;
    door.swing = tests::Swing::Sliding;
    door.hinge.side = tests::Door::Side::Right;
    const json saved = save("tests::Door", door);
    CHECK(saved["swing"] == "Sliding");
    CHECK(saved["hinge"]["side"] == "Right");

    tests::Door loaded;
    load("tests::Door", loaded, saved);
    CHECK(loaded.swing == tests::Swing::Sliding);
    CHECK(loaded.hinge.side == tests::Door::Side::Right);

    // An alias loads, and saves as the first name of its value.
    load("tests::Door", loaded, {{"swing", "Open"}});
    CHECK(loaded.swing == tests::Swing::Outward);
    CHECK(save("tests::Door", loaded)["swing"] == "Outward");

    load("tests::Door", loaded, {{"swing", 0}, {"hinge", {{"side", -1}}}});
    CHECK(loaded.swing == tests::Swing::Inward);
    CHECK(loaded.hinge.side == tests::Door::Side::Left);
  }

  TEST("an enum value with no name should save as its number, warned once")
  {
    LogLines log;
    tests::Door door;
    door.swing = static_cast<tests::Swing>(9);
    CHECK(save("tests::Door", door)["swing"] == 9);
    CHECK(save("tests::Door", door)["swing"] == 9);
    CHECK(log.count("Door.swing: 9 is none of Swing's values") == 1u);

    tests::Door loaded;
    load("tests::Door", loaded, {{"swing", 9}});
    CHECK(loaded.swing == static_cast<tests::Swing>(9));
  }

  TEST("a saved number the enum's type can't hold should keep the default, "
       "logged once")
  {
    LogLines log;

    for (int i = 0; i < 2; ++i)
    {
      tests::Door loaded;
      loaded.swing = tests::Swing::Outward;
      load("tests::Door", loaded, {{"swing", 300}, {"hinge", {{"side", -1}}}});
      CHECK(loaded.swing == tests::Swing::Outward); // uint8_t: not 44
      CHECK(loaded.hinge.side == tests::Door::Side::Left);
    }

    CHECK(log.count("Door.swing: 300 doesn't fit in Swing") == 1u);
  }

  TEST("an unknown enum name should keep the default, logged once per type, "
       "field and name")
  {
    LogLines log;

    for (int i = 0; i < 3; ++i)
    {
      tests::Door loaded;
      loaded.swing = tests::Swing::Outward;
      load("tests::Door", loaded, {{"swing", "Revolving"}});
      CHECK(loaded.swing == tests::Swing::Outward);
    }

    CHECK(log.count("Door.swing: Swing has no value named 'Revolving'") == 1u);
    tests::Door other;
    load("tests::Door", other, {{"swing", "Folding"}});
    CHECK(log.count("no value named 'Folding'") == 1u);
    // A value of the wrong shape is the wrong type.
    load("tests::Door", other, {{"swing", true}});
    CHECK(log.count("Door.swing: the saved value has the wrong type") == 1u);
  }

  TEST("a set of an enum's values should save as names in declaration order")
  {
    LogLines log;
    tests::Door door;
    door.allowed = {tests::Swing::Sliding, tests::Swing::Inward};
    CHECK(save("tests::Door", door)["allowed"] == json({"Inward", "Sliding"}));

    door.allowed = {};
    CHECK(save("tests::Door", door)["allowed"] == json::array());

    // A bit with no name is saved as its number.
    door.allowed.bits = (uint64_t{1} << 1) | (uint64_t{1} << 40);
    CHECK(save("tests::Door", door)["allowed"] == json({"Outward", 40}));

    // Names, aliases and numbers load; an unknown name is left out, logged.
    tests::Door loaded;
    load("tests::Door",
         loaded,
         {{"allowed", {"Open", "Revolving", 2, "Revolving"}}});
    CHECK(loaded.allowed.contains(tests::Swing::Outward));
    CHECK(loaded.allowed.contains(tests::Swing::Sliding));
    CHECK(!loaded.allowed.contains(tests::Swing::Inward));
    CHECK(log.count("Door.allowed: Swing has no value named 'Revolving'") ==
          1u);
  }

  TEST("a nested struct should save as an object, and load field by field")
  {
    tests::Door door;
    door.hinge.angle = 120.0f;
    const json saved = save("tests::Door", door);
    CHECK(saved["hinge"] == json({{"angle", 120.0}, {"side", "Left"}}));

    // A missing key keeps its default; an unknown one is ignored.
    tests::Door loaded;
    load("tests::Door",
         loaded,
         {{"hinge", {{"side", "Right"}, {"oiled", true}}}});
    CHECK(loaded.hinge.angle == 90.0f);
    CHECK(loaded.hinge.side == tests::Door::Side::Right);
    CHECK(!save("tests::Door", loaded)["hinge"].contains("oiled"));

    // A wrong shape keeps the defaults.
    LogLines log;
    load("tests::Door", loaded, {{"hinge", 3}});
    CHECK(log.count("Door.hinge: the saved value has the wrong type") == 1u);
  }

  TEST("a list of structs holding lists and enums should round-trip")
  {
    tests::Spawner spawner;
    tests::Wave first;
    first.name = "First";
    first.delay = 2.5f;
    first.points = {{0, 2, 0}, {4, 2, 0}};
    first.exits = {tests::Swing::Sliding};
    tests::Wave second;
    second.name = "Second";
    second.gate = tests::Swing::Inward;
    spawner.waves = {first, second};
    spawner.order = {tests::Swing::Sliding, tests::Swing::Inward};

    const json saved = save("tests::Spawner", spawner);
    CHECK(saved["waves"].size() == 2u);
    CHECK(saved["waves"][0] == json({{"name", "First"},
                                     {"delay", 2.5},
                                     {"points", {{0, 2, 0}, {4, 2, 0}}},
                                     {"gate", "Outward"},
                                     {"exits", {"Sliding"}}}));
    CHECK(saved["order"] == json({"Sliding", "Inward"}));

    tests::Spawner loaded;
    loaded.waves.resize(5);
    load("tests::Spawner", loaded, saved);
    CHECK(loaded.waves.size() == 2u);
    CHECK(loaded.waves.size() == 2u && loaded.waves[0].name == "First" &&
          loaded.waves[0].points.size() == 2u &&
          loaded.waves[0].points[1] == glm::vec3(4, 2, 0) &&
          loaded.waves[0].exits.contains(tests::Swing::Sliding) &&
          loaded.waves[1].gate == tests::Swing::Inward);
    CHECK(loaded.order == spawner.order);
    CHECK(save("tests::Spawner", loaded) == saved);
  }

  TEST("a list item of the wrong shape should load default-made, logged "
       "once")
  {
    LogLines log;
    tests::Spawner loaded;
    load("tests::Spawner",
         loaded,
         {{"waves", {{{"name", "Kept"}}, 7, {{"name", "Also"}}}},
          {"order", {"Inward", false}}});
    CHECK(loaded.waves.size() == 3u);
    CHECK(loaded.waves.size() == 3u && loaded.waves[0].name == "Kept" &&
          loaded.waves[1].name.empty() && loaded.waves[1].delay == 5.0f &&
          loaded.waves[2].name == "Also");
    CHECK(loaded.order.size() == 2u);
    CHECK(log.count("Spawner.waves[1]: the saved item has the wrong type") ==
          1u);
    CHECK(log.count("Spawner.order[1]: the saved item has the wrong type") ==
          1u);

    // Loaded again (a prefab spawned again): not said again.
    tests::Spawner again;
    load("tests::Spawner", again, {{"waves", {7}}});
    CHECK(again.waves.size() == 1u);
    CHECK(log.count("Spawner.waves[") == 1u);

    // Not a list at all keeps the default.
    tests::Spawner kept;
    kept.order = {tests::Swing::Sliding};
    load("tests::Spawner", kept, {{"order", "Sliding"}});
    CHECK(kept.order.size() == 1u);
  }

  TEST("a scriptable object with a list of structs should round-trip")
  {
    tests::EnemyDef enemy;
    enemy.displayName = "Goblin";
    enemy.waves.resize(1);
    enemy.waves[0].name = "Raid";
    enemy.waves[0].exits = {tests::Swing::Inward, tests::Swing::Outward};
    const json saved = saveAsset(enemy);
    CHECK(saved["swing"] == "Sliding");
    CHECK(saved["waves"][0]["exits"] == json({"Inward", "Outward"}));

    tests::EnemyDef loaded;
    SceneSerializer(reflect::types(), nullptr)
        .loadObject(typeOf("tests::EnemyDef"),
                    static_cast<ScriptableObject*>(&loaded),
                    saved);
    CHECK(loaded.displayName == "Goblin");
    CHECK(loaded.waves.size() == 1u && loaded.waves[0].name == "Raid" &&
          loaded.waves[0].exits.contains(tests::Swing::Outward));
  }

  TEST("a component's value types should round-trip through a scene")
  {
    World w;
    Entity entity = w.scene.createEntity();
    entity.addComponent<NameComponent>("Gate");
    entity.addComponent<tests::Door>();
    entity.addComponent<tests::Spawner>();
    tests::Door& door = *entity.getComponent<tests::Door>();
    door.swing = tests::Swing::Outward;
    door.tags = {"north", "iron"};
    door.widths = {0.9f, 0.45f};
    tests::Spawner& spawner = *entity.getComponent<tests::Spawner>();
    spawner.waves.resize(2);
    spawner.waves[1].name = "Late";

    w.reload();
    const Entity gate = w.find("Gate");
    const tests::Door* loaded = gate.getComponent<tests::Door>();
    CHECK(loaded && loaded->swing == tests::Swing::Outward);
    CHECK(loaded && loaded->tags == std::vector<std::string>{"north", "iron"});
    CHECK(loaded && loaded->widths.size() == 2u);
    const tests::Spawner* waves = gate.getComponent<tests::Spawner>();
    CHECK(waves && waves->waves.size() == 2u && waves->waves[1].name == "Late");
  }

  TEST("a prefab instance should override a changed list whole, an unchanged "
       "one not at all, and a nested struct field by field")
  {
    World w;
    json root = {{"sfs::NameComponent", {{"name", "Gate"}}},
                 {"sfs::TransformComponent", json::object()},
                 {"tests::Door",
                  {{"tags", {"a", "b", "c"}},
                   {"hinge", {{"angle", 90}, {"side", "Left"}}}}}};
    w.prefabs["asset:gate"] = {{"formatVersion", 1}, {"root", root}};
    const Entity gate = w.serializer().instantiate("asset:gate", w.scene);
    CHECK(gate.getComponent<tests::Door>() != nullptr);

    json entry = w.serializer().save(w.scene)["entities"][0];
    CHECK(!entry.contains("$overrides"));

    tests::Door& door = *gate.getComponent<tests::Door>();
    door.tags[1] = "changed";
    door.hinge.side = tests::Door::Side::Right;
    entry = w.serializer().save(w.scene)["entities"][0];
    const json& patch = entry["$overrides"][""]["tests::Door"];
    CHECK(patch["tags"] == json({"a", "changed", "c"}));
    CHECK(patch["hinge"] == json({{"side", "Right"}}));
    CHECK(!patch.contains("widths"));

    w.reload();
    const tests::Door* loaded = w.find("Gate").getComponent<tests::Door>();
    CHECK(loaded &&
          loaded->tags == std::vector<std::string>{"a", "changed", "c"});
    CHECK(loaded && loaded->hinge.side == tests::Door::Side::Right &&
          loaded->hinge.angle == 90.0f);
  }

  TEST("string lists and shader parameters should keep their JSON")
  {
    World w;
    ShaderGlobals& globals = w.scene.requireSceneData<ShaderGlobals>();
    setShaderGlobal(globals, "wetness", 0.5f);
    setShaderGlobal(globals, "glow", glm::vec4(1, 2, 3, 4));
    const json saved = w.serializer().save(w.scene);
    const json expected = json::parse(
        R"([{"name": "wetness", "value": [0.5, 0.0, 0.0, 0.0]},
            {"name": "glow", "value": [1.0, 2.0, 3.0, 4.0]}])");
    CHECK(saved["sceneData"]["sfs::ShaderGlobals"]["parameters"] == expected);

    // The list's shape as it's always been saved loads as it did.
    World other;
    json scene = saved;
    other.serializer().load(scene, other.scene);
    const ShaderGlobals& loaded =
        other.scene.requireSceneData<const ShaderGlobals>();
    CHECK(loaded.parameters.size() == 2u &&
          loaded.parameters[1].name == "glow" &&
          loaded.parameters[1].value == glm::vec4(1, 2, 3, 4));

    const std::vector<reflect::FieldInfo>& fields =
        typeOf("sfs::MeshRendererComponent").fields;
    const auto materials = std::find_if(fields.begin(),
                                        fields.end(),
                                        [](const reflect::FieldInfo& field)
                                        { return field.name == "materials"; });
    CHECK(materials != fields.end() && reflect::isStringList(*materials) &&
          materials->attributes.materials);
    tests::Door door;
    door.tags = {"x", "y"};
    CHECK(save("tests::Door", door)["tags"] == json({"x", "y"}));
  }

  TEST("std::array and PrefabRef fields should be reflected as fixed lists "
       "and prefab references")
  {
    const reflect::TypeInfo& banner = typeOf("tests::Banner");
    const auto field = [&](std::string_view name) -> const reflect::FieldInfo*
    {
      for (const reflect::FieldInfo& found : banner.fields)
        if (found.name == name)
          return &found;

      return nullptr;
    };

    const reflect::FieldInfo* colours = field("colours");
    CHECK(colours && colours->kind == reflect::FieldKind::List &&
          colours->list->fixedSize == 3u &&
          colours->element->kind == reflect::FieldKind::Vec3 &&
          colours->element->attributes.color);
    const reflect::FieldInfo* stripes = field("stripes");
    CHECK(stripes && stripes->list->fixedSize == tests::STRIPES &&
          stripes->attributes.color);
    const reflect::FieldInfo* pinned = field("pinned");
    CHECK(pinned && pinned->list->fixedSize == 4u &&
          pinned->element->kind == reflect::FieldKind::Bool);
    const reflect::FieldInfo* hinges = field("hinges");
    CHECK(hinges && hinges->element->kind == reflect::FieldKind::Struct &&
          hinges->element->structType->key == "tests::Door::Hinge");
    CHECK(field("sway") && field("sway")->list->fixedSize == 2u);
    CHECK(field("remains") &&
          field("remains")->kind == reflect::FieldKind::Prefab);
    const reflect::FieldInfo* hangings = field("hangings");
    CHECK(hangings && hangings->kind == reflect::FieldKind::List &&
          hangings->list->fixedSize == 0u &&
          hangings->element->kind == reflect::FieldKind::Prefab);
    CHECK(typeOf("tests::Charm").fields[0].kind == reflect::FieldKind::Prefab);
    CHECK(typeOf("tests::PropDef").fields[0].kind ==
          reflect::FieldKind::Prefab);

    // An array's length never changes through its ListOps.
    tests::Banner made;
    void* list = colours->address(&made);
    colours->list->resize(list, 7);
    colours->list->insert(list, 0);
    colours->list->erase(list, 0);
    colours->list->duplicate(list, 1);
    CHECK(colours->list->size(list) == 3u);
    CHECK(made.colours[0] == glm::vec3(1.0f) &&
          made.colours[1] == glm::vec3(0.5f));
  }

  TEST("a std::array should save as a JSON array of its length and load in "
       "place")
  {
    tests::Banner banner;
    banner.colours[1] = {0.25f, 0.5f, 0.75f};
    banner.pinned = {false, true, true, false};
    banner.hinges[1].side = tests::Door::Side::Right;
    banner.swings = {tests::Swing::Outward, tests::Swing::Inward};
    const json saved = save("tests::Banner", banner);
    CHECK(saved["colours"] ==
          json({{1.0, 1.0, 1.0}, {0.25, 0.5, 0.75}, {0.0, 0.0, 0.0}}));
    CHECK(saved["stripes"].size() == 3u);
    CHECK(saved["pinned"] == json({false, true, true, false}));
    CHECK(saved["hinges"][1] == json({{"angle", 90.0}, {"side", "Right"}}));
    CHECK(saved["swings"] == json({"Outward", "Inward"}));
    CHECK(saved["sway"] == json({0.25, 0.5}));

    tests::Banner loaded;
    load("tests::Banner", loaded, saved);
    CHECK(loaded.colours == banner.colours);
    CHECK(loaded.pinned == banner.pinned);
    CHECK(loaded.hinges[1].side == tests::Door::Side::Right);
    CHECK(loaded.swings == banner.swings);
    CHECK(save("tests::Banner", loaded) == saved);
  }

  TEST("an array saved with the wrong length should keep defaults for the "
       "missing items, ignore extras and log once")
  {
    LogLines log;

    for (int i = 0; i < 2; ++i)
    {
      tests::Banner shorter;
      load("tests::Banner", shorter, {{"colours", {{0.0, 1.0, 0.0}}}});
      CHECK(shorter.colours[0] == glm::vec3(0.0f, 1.0f, 0.0f));
      CHECK(shorter.colours[1] == glm::vec3(0.5f));
      CHECK(shorter.colours[2] == glm::vec3(0.0f));
    }

    CHECK(log.count("Banner.colours: saved with a length of 1, not 3; the rest "
                    "keep their defaults") == 1u);

    tests::Banner longer;
    load("tests::Banner",
         longer,
         {{"pinned", {false, false, false, false, true}}});
    CHECK((longer.pinned == std::array<bool, 4>{false, false, false, false}));
    CHECK(log.count("Banner.pinned: saved with a length of 5, not 4; the "
                    "extra ones are ignored") == 1u);

    // An item of the wrong shape keeps its default; not a list at all keeps
    // the whole array.
    tests::Banner wrong;
    load("tests::Banner",
         wrong,
         {{"swings", {"Outward", 7.5}}, {"sway", "far"}});
    CHECK(wrong.swings[0] == tests::Swing::Outward);
    CHECK(wrong.swings[1] == tests::Swing::Sliding);
    CHECK(log.count("Banner.swings[1]: the saved item has the wrong type") ==
          1u);
    CHECK(log.count("Banner.sway: the saved value has the wrong type") == 1u);
  }

  TEST("a PrefabRef should save as asset:<id>, an unset one as empty, and "
       "load a bad reference unset, logged once")
  {
    const AssetId id = AssetId::generate();
    tests::Banner banner;
    banner.remains.setAsset(id);
    banner.hangings = {PrefabRef(id), PrefabRef()};
    banner.charms.resize(1);
    banner.charms[0].prefab.setAsset(id);
    banner.charms[0].size = {2.0f, 3.0f};
    const json saved = save("tests::Banner", banner);
    CHECK(saved["remains"] == id.reference());
    CHECK(saved["hangings"] == json({id.reference(), ""}));
    CHECK(saved["charms"][0] ==
          json({{"prefab", id.reference()}, {"size", {2.0, 3.0}}}));

    tests::Banner loaded;
    load("tests::Banner", loaded, saved);
    CHECK(loaded.remains.asset() == id && loaded.remains);
    CHECK(loaded.hangings.size() == 2u &&
          loaded.hangings[0] == banner.remains && loaded.hangings[1].empty());
    CHECK(loaded.charms.size() == 1u && loaded.charms[0].prefab.asset() == id &&
          loaded.charms[0].size[1] == 3.0f);
    CHECK(save("tests::Banner", loaded) == saved);

    LogLines log;

    for (int i = 0; i < 2; ++i)
    {
      tests::Banner bad;
      bad.remains.setAsset(id);
      load("tests::Banner", bad, {{"remains", "prefabs/tree.prefab"}});
      CHECK(bad.remains.empty());
    }

    CHECK(log.count("Banner.remains: 'prefabs/tree.prefab' isn't an asset "
                    "reference") == 1u);
    tests::Banner kept;
    kept.remains.setAsset(id);
    load("tests::Banner", kept, {{"remains", 4}});
    CHECK(kept.remains.asset() == id);
    CHECK(log.count("Banner.remains: the saved value has the wrong type") ==
          1u);

    tests::PropDef prop;
    prop.prefab.setAsset(id);
    const json asset = SceneSerializer(reflect::types(), nullptr)
                           .saveObject(typeOf("tests::PropDef"),
                                       static_cast<ScriptableObject*>(&prop));
    CHECK(asset ==
          json({{"prefab", id.reference()}, {"tints", {1.0, 1.0, 1.0}}}));
  }

  TEST("a prefab instance should override a changed array whole, and arrays "
       "and prefab references should round-trip through a scene")
  {
    World w;
    const AssetId id = AssetId::generate();
    json root = {
        {"sfs::NameComponent", {{"name", "Flag"}}},
        {"sfs::TransformComponent", json::object()},
        {"tests::Banner",
         {{"pinned", {true, true, true, true}}, {"remains", id.reference()}}}};
    w.prefabs["asset:flag"] = {{"formatVersion", 1}, {"root", root}};
    const Entity flag = w.serializer().instantiate("asset:flag", w.scene);
    tests::Banner* banner = flag.getComponent<tests::Banner>();
    CHECK(banner && banner->remains.asset() == id);
    CHECK(!w.serializer().save(w.scene)["entities"][0].contains("$overrides"));

    banner->pinned[2] = false;
    const json patch = w.serializer().save(
        w.scene)["entities"][0]["$overrides"][""]["tests::Banner"];
    CHECK(patch["pinned"] == json({true, true, false, true}));
    CHECK(!patch.contains("remains") && !patch.contains("colours"));

    w.reload();
    const tests::Banner* loaded = w.find("Flag").getComponent<tests::Banner>();
    CHECK(loaded &&
          (loaded->pinned == std::array<bool, 4>{true, true, false, true}));
    CHECK(loaded && loaded->remains.asset() == id);
  }

  TEST("a derived component should be saved once, with its base's fields")
  {
    const reflect::TypeInfo& type = typeOf("tests::SlidingDoor");
    CHECK(type.kind == reflect::TypeKind::Component);
    CHECK(type.base == "tests::Door");
    CHECK(type.fields.front().name == typeOf("tests::Door").fields[0].name);
    CHECK(type.fields.back().name == "travel");

    Registry registry;
    const Entity entity = registry.createEntity();
    type.component.add(entity);
    CHECK(type.component.has(entity) && type.component.holds(entity));
    CHECK(!typeOf("tests::Door").component.has(entity));
    CHECK(typeOf("tests::Door").component.holds(entity));
    CHECK(typeOf("tests::Door").component.get(entity) == nullptr);
    CHECK(
        reflect::holdsFamily(entity, typeOf("tests::Door"), reflect::types()));

    entity.getComponent<tests::SlidingDoor>()->travel = 2.5f;
    entity.getComponent<tests::Door>()->swing = tests::Swing::Outward;
    const json saved = SceneSerializer(reflect::types(), nullptr)
                           .saveObject(type, type.component.get(entity));
    CHECK(saved["travel"] == 2.5f && saved["swing"] == "Outward");

    const Entity copy = registry.createEntity();
    type.component.add(copy);
    SceneSerializer(reflect::types(), nullptr)
        .loadObject(type, type.component.get(copy), saved);
    CHECK(copy.getComponent<tests::SlidingDoor>()->travel == 2.5f);
    CHECK(copy.getComponent<tests::Door>()->swing == tests::Swing::Outward);
  }

  return testing::report("valueTypesTests");
}
