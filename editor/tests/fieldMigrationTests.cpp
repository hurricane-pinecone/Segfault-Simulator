#include "../../engine/tests/testHarness.h"
#include "engine/core/reflection/reflection.h"
#include "scripting/fieldMigration.h"

#include <nlohmann/json.hpp>

#include <string>
#include <utility>
#include <vector>

using namespace fieldMigration;
using nlohmann::json;
using sfs::reflect::FieldKind;
using sfs::reflect::TypeKind;

namespace
{
Layout script(const std::string& name, std::vector<Field> fields)
{
  return {name, TypeKind::GameObject, std::move(fields)};
}

Layout component(const std::string& name, std::vector<Field> fields)
{
  return {name, TypeKind::Component, std::move(fields)};
}

Layout sceneData(const std::string& name, std::vector<Field> fields)
{
  return {name, TypeKind::SceneData, std::move(fields)};
}

// A scene with one Spin script on an entity.
json spinScene(json fields)
{
  return {{"entities",
           json::array({{{"sfs::ScriptComponent",
                          {{"script", "Spin"}, {"fields", fields}}}}})}};
}
} // namespace

int main()
{
  TEST("a field renamed in place should be a rename, and its saved values "
       "follow it")
  {
    const Changes changes = diff(
        {script("Spin",
                {{"axis", FieldKind::Vec3},
                 {"degreesPerSecond", FieldKind::Float}})},
        {script(
            "Spin", {{"axis", FieldKind::Vec3}, {"speed", FieldKind::Float}})});
    CHECK(changes.scripts.at("Spin").renamed.at("degreesPerSecond") == "speed");
    CHECK(changes.scripts.at("Spin").removed.empty());
    json scene = spinScene({{"axis", {0, 0, 1}}, {"degreesPerSecond", 40}});
    CHECK(apply(changes, scene));
    const json& fields = scene["entities"][0]["sfs::ScriptComponent"]["fields"];
    CHECK(fields["speed"] == 40);
    CHECK(!fields.contains("degreesPerSecond"));
    CHECK(fields["axis"] == json({0, 0, 1}));
    CHECK(!apply(changes, scene)); // already done
  }

  TEST("prefab overrides, which don't name the script, should follow a rename "
       "too")
  {
    const Changes changes =
        diff({script("Spin", {{"degreesPerSecond", FieldKind::Float}})},
             {script("Spin", {{"speed", FieldKind::Float}})});
    json prefab = {
        {"root",
         {{"children",
           json::array(
               {{{"$prefab", "asset:model"},
                 {"$overrides",
                  {{"3",
                    {{"sfs::ScriptComponent",
                      {{"fields", {{"degreesPerSecond", 40}}}}}}}}}}})}}}};
    CHECK(apply(changes, prefab));
    CHECK(prefab["root"]["children"][0]["$overrides"]["3"]
                ["sfs::ScriptComponent"]["fields"]["speed"] == 40);
  }

  TEST("an added field should change nothing saved")
  {
    const Changes changes = diff(
        {script("Spin", {{"speed", FieldKind::Float}})},
        {script(
            "Spin", {{"speed", FieldKind::Float}, {"axis", FieldKind::Vec3}})});
    CHECK(changes.empty());
  }

  TEST("a removed field should be dropped from saved data")
  {
    const Changes changes =
        diff({script("Spin",
                     {{"speed", FieldKind::Float}, {"axis", FieldKind::Vec3}})},
             {script("Spin", {{"speed", FieldKind::Float}})});
    CHECK(changes.scripts.at("Spin").removed.contains("axis"));
    json scene = spinScene({{"speed", 40}, {"axis", {0, 0, 1}}});
    CHECK(apply(changes, scene));
    CHECK(!scene["entities"][0]["sfs::ScriptComponent"]["fields"].contains(
        "axis"));
    CHECK(scene["entities"][0]["sfs::ScriptComponent"]["fields"]["speed"] ==
          40);
  }

  TEST("a rename alongside a new field should still be found by position")
  {
    const Changes changes =
        diff({script("Spin",
                     {{"axis", FieldKind::Vec3},
                      {"degreesPerSecond", FieldKind::Float}})},
             {script("Spin",
                     {{"axis", FieldKind::Vec3},
                      {"speed", FieldKind::Float},
                      {"wobble", FieldKind::Float}})});
    CHECK(changes.scripts.at("Spin").renamed.size() == 1u);
    CHECK(changes.scripts.at("Spin").renamed.at("degreesPerSecond") == "speed");
  }

  TEST("renames among reordered fields should pair in order when kinds match")
  {
    const Changes changes = diff(
        {script("Mover", {{"a", FieldKind::Float}, {"b", FieldKind::Bool}})},
        {script("Mover",
                {{"flag", FieldKind::Bool}, {"amount", FieldKind::Float}})});
    // Not in place, and the kinds don't line up in order: removals and
    // additions.
    CHECK(changes.scripts.at("Mover").renamed.empty());
    CHECK(changes.scripts.at("Mover").removed.size() == 2u);

    const Changes moved = diff(
        {script("Mover", {{"x", FieldKind::Int}, {"a", FieldKind::Float}})},
        {script(
            "Mover", {{"amount", FieldKind::Float}, {"x", FieldKind::Int}})});
    CHECK(moved.scripts.at("Mover").renamed.at("a") == "amount");
  }

  TEST("a field replaced by one of another kind should be a removal, not a "
       "rename")
  {
    const Changes changes =
        diff({script("Spin", {{"speed", FieldKind::Float}})},
             {script("Spin", {{"direction", FieldKind::Vec3}})});
    CHECK(changes.scripts.at("Spin").renamed.empty());
    CHECK(changes.scripts.at("Spin").removed.contains("speed"));
  }

  TEST("a component's renamed field should follow, in entities and overrides "
       "alike")
  {
    const Changes changes =
        diff({component("HealthComponent", {{"hp", FieldKind::Int}})},
             {component("HealthComponent", {{"health", FieldKind::Int}})});
    json scene = {
        {"entities",
         json::array(
             {{{"HealthComponent", {{"hp", 3}}}},
              {{"$prefab", "asset:x"},
               {"$overrides", {{"", {{"HealthComponent", {{"hp", 5}}}}}}}}})}};
    CHECK(apply(changes, scene));
    CHECK(scene["entities"][0]["HealthComponent"]["health"] == 3);
    CHECK(scene["entities"][1]["$overrides"][""]["HealthComponent"]["health"] ==
          5);
  }

  TEST("an override naming no script should be left alone when the rename is "
       "ambiguous")
  {
    // Both scripts renamed "speed", differently: an unnamed override can't tell
    // which.
    const Changes changes = diff({script("A", {{"speed", FieldKind::Float}}),
                                  script("B", {{"speed", FieldKind::Float}})},
                                 {script("A", {{"pace", FieldKind::Float}}),
                                  script("B", {{"rate", FieldKind::Float}})});
    json patch = {{"sfs::ScriptComponent", {{"fields", {{"speed", 2}}}}}};
    CHECK(!apply(changes, patch));
    // Named, each follows its own.
    json scene = {
        {"entities",
         json::array({{{"sfs::ScriptComponent",
                        {{"script", "B"}, {"fields", {{"speed", 2}}}}}}})}};
    CHECK(apply(changes, scene));
    CHECK(scene["entities"][0]["sfs::ScriptComponent"]["fields"]["rate"] == 2);
  }

  TEST(
      "a renamed script should be followed, by the scenes and prefabs using it")
  {
    const Changes changes = diff(
        {script(
            "Spin", {{"axis", FieldKind::Vec3}, {"speed", FieldKind::Float}})},
        {script("Spinner",
                {{"axis", FieldKind::Vec3}, {"speed", FieldKind::Float}})});
    CHECK(changes.renamedScripts.at("Spin") == "Spinner");
    json scene = spinScene({{"speed", 40}});
    CHECK(apply(changes, scene));
    CHECK(scene["entities"][0]["sfs::ScriptComponent"]["script"] == "Spinner");
    CHECK(scene["entities"][0]["sfs::ScriptComponent"]["fields"]["speed"] ==
          40);
  }

  TEST("a script renamed along with a field should follow both")
  {
    // Different fields now, but the only script gone and the only one new.
    const Changes changes =
        diff({script("Spin", {{"degreesPerSecond", FieldKind::Float}}),
              script("Other", {})},
             {script("Spinner", {{"speed", FieldKind::Float}}),
              script("Other", {})});
    CHECK(changes.renamedScripts.at("Spin") == "Spinner");
    json scene = spinScene({{"degreesPerSecond", 40}});
    CHECK(apply(changes, scene));
    CHECK(scene["entities"][0]["sfs::ScriptComponent"]["script"] == "Spinner");
    CHECK(scene["entities"][0]["sfs::ScriptComponent"]["fields"]["speed"] ==
          40);
  }

  TEST("a renamed component should move its saved data, in overrides too")
  {
    const Changes changes =
        diff({component("HealthComponent", {{"hp", FieldKind::Int}})},
             {component("Health", {{"hp", FieldKind::Int}})});
    CHECK(changes.renamedComponents.at("HealthComponent") == "Health");
    json scene = {
        {"entities",
         json::array(
             {{{"HealthComponent", {{"hp", 3}}}},
              {{"$prefab", "asset:x"},
               {"$overrides", {{"1", {{"HealthComponent", {{"hp", 5}}}}}}}}})}};
    CHECK(apply(changes, scene));
    CHECK(scene["entities"][0]["Health"]["hp"] == 3);
    CHECK(!scene["entities"][0].contains("HealthComponent"));
    CHECK(scene["entities"][1]["$overrides"]["1"]["Health"]["hp"] == 5);
  }

  TEST("scene data's renamed and removed fields should follow in a scene's "
       "sceneData")
  {
    const Changes changes = diff(
        {sceneData(
            "Scoreboard",
            {{"homeGoals", FieldKind::Int}, {"referee", FieldKind::String}})},
        {sceneData("Scoreboard", {{"home", FieldKind::Int}})});
    json scene = {{"entities", json::array()},
                  {"sceneData",
                   {{"Scoreboard", {{"homeGoals", 3}, {"referee", "Lee"}}}}}};
    CHECK(apply(changes, scene));
    CHECK(scene["sceneData"]["Scoreboard"] == json({{"home", 3}}));
    CHECK(!apply(changes, scene));
  }

  TEST("a renamed scene data type should move its saved data")
  {
    const Changes changes =
        diff({sceneData("Scoreboard",
                        {{"home", FieldKind::Int}, {"away", FieldKind::Int}})},
             {sceneData("MatchScore",
                        {{"home", FieldKind::Int}, {"away", FieldKind::Int}})});
    CHECK(changes.renamedComponents.at("Scoreboard") == "MatchScore");
    json scene = {{"entities", json::array()},
                  {"sceneData", {{"Scoreboard", {{"home", 2}, {"away", 1}}}}}};
    CHECK(apply(changes, scene));
    CHECK(!scene["sceneData"].contains("Scoreboard"));
    CHECK(scene["sceneData"]["MatchScore"] == json({{"home", 2}, {"away", 1}}));
  }

  TEST("a renamed system should be renamed in a scene's systems")
  {
    const Changes changes = diff({{"GrowthSystem", TypeKind::System, {}},
                                  {"Weather", TypeKind::System, {}}},
                                 {{"CropGrowth", TypeKind::System, {}},
                                  {"Weather", TypeKind::System, {}}});
    CHECK(changes.renamedSceneScripts.at("GrowthSystem") == "CropGrowth");
    json scene = {
        {"systems", {"GrowthSystem", "Weather"}}, {"entities", json::array()}};
    CHECK(apply(changes, scene));
    CHECK(scene["systems"] == json({"CropGrowth", "Weather"}));
  }

  TEST("a renamed service should be renamed in a scene's services")
  {
    const Changes changes = diff({{"SquadService", TypeKind::Service, {}},
                                  {"LootService", TypeKind::Service, {}}},
                                 {{"PatrolService", TypeKind::Service, {}},
                                  {"LootService", TypeKind::Service, {}}});
    CHECK(changes.renamedSceneScripts.at("SquadService") == "PatrolService");
    json scene = {{"systems", {"PatrolSystem"}},
                  {"services", {"SquadService", "LootService"}},
                  {"entities", json::array()}};
    CHECK(apply(changes, scene));
    CHECK(scene["services"] == json({"PatrolService", "LootService"}));
    CHECK(scene["systems"] == json({"PatrolSystem"}));
  }

  TEST("types that can't be told apart should not be guessed at")
  {
    // Two scripts gone and two new, all alike: which is which is unknown.
    const Changes changes = diff({script("A", {{"x", FieldKind::Float}}),
                                  script("B", {{"x", FieldKind::Float}})},
                                 {script("C", {{"x", FieldKind::Float}}),
                                  script("D", {{"x", FieldKind::Float}})});
    CHECK(changes.renamedScripts.empty());
    // A script gone with no new one: removed, its data kept (as unresolved).
    CHECK(diff({script("Old", {})}, {}).empty());
  }

  TEST("a scriptable object type's renames should carry into its asset files")
  {
    // ItemDef renamed Item, its "cost" renamed "price" and "weight" dropped.
    const Changes changes =
        diff({{"ItemDef",
               TypeKind::ScriptableObject,
               {{"name", FieldKind::String},
                {"cost", FieldKind::Int},
                {"weight", FieldKind::Float}}}},
             {{"Item",
               TypeKind::ScriptableObject,
               {{"name", FieldKind::String}, {"price", FieldKind::Int}}}});
    CHECK(changes.renamedScriptableObjects.at("ItemDef") == "Item");
    json sword = {
        {"formatVersion", 1},
        {"type", "ItemDef"},
        {"fields", {{"name", "Sword"}, {"cost", 25}, {"weight", 3.0}}}};
    CHECK(applyToScriptableObject(changes, sword));
    CHECK(sword["type"] == "Item");
    CHECK(sword["fields"] == json({{"name", "Sword"}, {"price", 25}}));
    // Another type's asset: untouched.
    json other = {{"type", "Spell"}, {"fields", {{"cost", 4}}}};
    CHECK(!applyToScriptableObject(changes, other));
  }

  TEST("other scripts' fields should be untouched")
  {
    const Changes changes =
        diff({script("Spin", {{"speed", FieldKind::Float}})},
             {script("Spin", {{"pace", FieldKind::Float}})});
    json scene = {
        {"entities",
         json::array({{{"sfs::ScriptComponent",
                        {{"script", "Other"}, {"fields", {{"speed", 2}}}}}}})}};
    CHECK(!apply(changes, scene));
  }

  TEST("a value struct's field renamed should follow wherever the struct is "
       "saved: in a list, nested in another, and in an override")
  {
    const Layout spawner = component(
        "Spawner", {{"waves", FieldKind::List, FieldKind::Struct, "Wave"}});
    const Layout round = {
        "Round",
        TypeKind::Struct,
        {{"first", FieldKind::Struct, FieldKind::Bool, "Wave"},
         {"count", FieldKind::Int}}};
    const Layout holder = component(
        "Holder", {{"round", FieldKind::Struct, FieldKind::Bool, "Round"}});
    const Changes changes =
        diff({spawner,
              round,
              holder,
              {"Wave",
               TypeKind::Struct,
               {{"delay", FieldKind::Float}, {"name", FieldKind::String}}}},
             {spawner,
              round,
              holder,
              {"Wave",
               TypeKind::Struct,
               {{"wait", FieldKind::Float}, {"name", FieldKind::String}}}});
    CHECK(changes.structs.at("Wave").renamed.at("delay") == "wait");
    CHECK(!changes.empty());

    json scene = {
        {"entities",
         json::array(
             {{{"Spawner",
                {{"waves",
                  json::array({{{"delay", 1}, {"name", "a"}},
                               {{"delay", 2}, {"name", "b"}}})}}},
               {"Holder",
                {{"round", {{"first", {{"delay", 3}}}, {"count", 2}}}}}},
              {{"$prefab", "asset:rig"},
               {"$overrides",
                {{"",
                  {{"Holder",
                    {{"round", {{"first", {{"delay", 4}}}}}}}}}}}}})}};
    CHECK(apply(changes, scene));
    const json& entity = scene["entities"][0];
    CHECK(entity["Spawner"]["waves"][1] == json({{"wait", 2}, {"name", "b"}}));
    CHECK(entity["Holder"]["round"]["first"] == json({{"wait", 3}}));
    CHECK(entity["Holder"]["round"]["count"] == 2);
    CHECK(scene["entities"][1]["$overrides"][""]["Holder"]["round"]["first"] ==
          json({{"wait", 4}}));
    CHECK(!apply(changes, scene)); // already done
  }

  TEST("an enumerator renamed in place should be renamed in every saved name "
       "of it, sets and lists included")
  {
    const Layout door =
        component("Door",
                  {{"swing", FieldKind::Enum, FieldKind::Bool, "Swing"},
                   {"allowed", FieldKind::EnumSet, FieldKind::Bool, "Swing"},
                   {"history", FieldKind::List, FieldKind::Enum, "Swing"}});
    Layouts before{door};
    before.enums = {{"Swing", {{"Inward", 0}, {"Outward", 1}, {"Sliding", 2}}}};
    Layouts after{door};
    // Outward renamed Open (same value); Sliding renamed Rolling with a new
    // value, but at its place.
    after.enums = {{"Swing", {{"Inward", 0}, {"Open", 1}, {"Rolling", 5}}}};
    const Changes changes = diff(before, after);
    CHECK(changes.enums.at("Swing").at("Outward") == "Open");
    CHECK(changes.enums.at("Swing").at("Sliding") == "Rolling");
    CHECK(changes.describe().find("Swing::Outward -> Open") !=
          std::string::npos);

    json scene = {{"entities",
                   json::array({{{"Door",
                                  {{"swing", "Outward"},
                                   {"allowed", {"Inward", "Sliding"}},
                                   {"history", {"Outward", "Inward"}}}}}})}};
    CHECK(apply(changes, scene));
    const json& saved = scene["entities"][0]["Door"];
    CHECK(saved["swing"] == "Open");
    CHECK(saved["allowed"] == json({"Inward", "Rolling"}));
    CHECK(saved["history"] == json({"Open", "Inward"}));

    // A scriptable object's fields too.
    Layouts beforeAsset{
        {"DoorSpec",
         TypeKind::ScriptableObject,
         {{"swing", FieldKind::Enum, FieldKind::Bool, "Swing"}}}};
    beforeAsset.enums = before.enums;
    Layouts afterAsset = beforeAsset;
    afterAsset.enums = after.enums;
    json asset = {{"type", "DoorSpec"}, {"fields", {{"swing", "Outward"}}}};
    CHECK(applyToScriptableObject(diff(beforeAsset, afterAsset), asset));
    CHECK(asset["fields"]["swing"] == "Open");
  }

  TEST("an enumerator removed while another is inserted should be a removal, "
       "not a rename")
  {
    const Layout door = component(
        "Door", {{"swing", FieldKind::Enum, FieldKind::Bool, "Swing"}});
    Layouts before{door};
    before.enums = {{"Swing", {{"Inward", 0}, {"Outward", 1}, {"Sliding", 2}}}};
    Layouts after{door};
    // Outward's value and place taken by a new one, with another inserted:
    // which, if either, was Outward can't be told.
    after.enums = {
        {"Swing",
         {{"Inward", 0}, {"Open", 1}, {"Folding", 2}, {"Sliding", 3}}}};
    const Changes changes = diff(before, after);
    CHECK(!changes.enums.contains("Swing"));

    json scene = {
        {"entities", json::array({{{"Door", {{"swing", "Outward"}}}}})}};
    CHECK(!apply(changes, scene));
    CHECK(scene["entities"][0]["Door"]["swing"] == "Outward");
  }

  TEST("a value struct's field removed should be dropped wherever it's saved")
  {
    const Layout spawner = component(
        "Spawner", {{"waves", FieldKind::List, FieldKind::Struct, "Wave"}});
    const Changes changes = diff(
        {spawner,
         {"Wave",
          TypeKind::Struct,
          {{"delay", FieldKind::Float}, {"name", FieldKind::String}}}},
        {spawner, {"Wave", TypeKind::Struct, {{"name", FieldKind::String}}}});
    CHECK(changes.structs.at("Wave").removed.contains("delay"));

    json scene = {
        {"entities",
         json::array({{{"Spawner",
                        {{"waves",
                          json::array({{{"delay", 1}, {"name", "a"}},
                                       {{"delay", 2}, {"name", "b"}}})}}}}})}};
    CHECK(apply(changes, scene));
    CHECK(scene["entities"][0]["Spawner"]["waves"] ==
          json::array({{{"name", "a"}}, {{"name", "b"}}}));
  }

  TEST("an enumerator added, or an alias kept for an old name, should change "
       "nothing")
  {
    const Layout door = component(
        "Door", {{"swing", FieldKind::Enum, FieldKind::Bool, "Swing"}});
    Layouts before{door};
    before.enums = {{"Swing", {{"Inward", 0}, {"Open", 1}}}};
    Layouts after{door};
    after.enums = {
        {"Swing",
         {{"Inward", 0}, {"Outward", 1}, {"Open", 1}, {"Sliding", 2}}}};
    CHECK(diff(before, after).empty());
  }

  TEST("a list's field renamed should be a rename only for a list of the same "
       "kind")
  {
    const Changes same = diff(
        {component("Path", {{"points", FieldKind::List, FieldKind::Vec3}})},
        {component("Path", {{"stops", FieldKind::List, FieldKind::Vec3}})});
    CHECK(same.components.at("Path").renamed.at("points") == "stops");
    const Changes other = diff(
        {component("Path", {{"points", FieldKind::List, FieldKind::Vec3}})},
        {component("Path", {{"names", FieldKind::List, FieldKind::String}})});
    CHECK(other.components.at("Path").removed.contains("points"));
  }

  return testing::report("fieldMigrationTests");
}
