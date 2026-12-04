#include "../../engine/tests/testHarness.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"
#include "scene/fieldEdits.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

using fieldEdits::ListEdit;
using fieldEdits::ListOp;
using nlohmann::json;
using sfs::reflect::FieldInfo;
using sfs::reflect::FieldKind;
using sfs::reflect::TypeInfo;

namespace
{
enum class Swing : uint8_t
{
  Inward,
  Outward,
  Sliding,
};

struct Wave
{
  float delay = 5.0f;
  std::string name;
};

struct Spawner
{
  std::vector<Wave> waves;
};

struct Palette
{
  std::array<float, 3> shades{1.0f, 2.0f, 3.0f};
};

const sfs::reflect::EnumInfo& swingInfo()
{
  // Open is Outward's old name, kept as an alias.
  static const sfs::reflect::EnumInfo info =
      sfs::reflect::enumInfo<Swing>("Swing",
                                    {{"Inward", "Inward", Swing::Inward},
                                     {"Outward", "Outward", Swing::Outward},
                                     {"Sliding", "Sliding", Swing::Sliding},
                                     {"Open", "Open", Swing::Outward}});
  return info;
}

const TypeInfo& waveType()
{
  static const TypeInfo type = []
  {
    TypeInfo wave = sfs::reflect::structType<Wave>("Wave", "Wave", "tests");
    FieldInfo delay;
    delay.name = "delay";
    delay.kind = FieldKind::Float;
    delay.address = [](void* object) -> void*
    { return &static_cast<Wave*>(object)->delay; };
    FieldInfo name;
    name.name = "name";
    name.kind = FieldKind::String;
    name.address = [](void* object) -> void*
    { return &static_cast<Wave*>(object)->name; };
    wave.fields = {delay, name};
    return wave;
  }();
  return type;
}

// Spawner::waves, as codegen describes it.
const FieldInfo& wavesField()
{
  static const FieldInfo element = []
  {
    FieldInfo item;
    item.name = "waves";
    item.kind = FieldKind::Struct;
    item.structType = &waveType();
    item.address = [](void* object) { return object; };
    return item;
  }();
  static const FieldInfo field = []
  {
    FieldInfo waves;
    waves.name = "waves";
    waves.kind = FieldKind::List;
    waves.list = &sfs::reflect::listOps<std::vector<Wave>>();
    waves.element = &element;
    waves.address = [](void* object) -> void*
    { return &static_cast<Spawner*>(object)->waves; };
    return waves;
  }();
  return field;
}

// Palette::shades, as codegen describes a std::array.
const FieldInfo& shadesField()
{
  static const FieldInfo element = []
  {
    FieldInfo item;
    item.name = "shades";
    item.kind = FieldKind::Float;
    item.address = [](void* object) { return object; };
    return item;
  }();
  static const FieldInfo field = []
  {
    FieldInfo shades;
    shades.name = "shades";
    shades.kind = FieldKind::List;
    shades.list = &sfs::reflect::listOps<std::array<float, 3>>();
    shades.element = &element;
    shades.address = [](void* object) -> void*
    { return &static_cast<Palette*>(object)->shades; };
    return shades;
  }();
  return field;
}

std::vector<std::string> names(const Spawner& spawner)
{
  std::vector<std::string> out;

  for (const Wave& wave : spawner.waves)
    out.push_back(wave.name);

  return out;
}
} // namespace

int main()
{
  TEST("list edits should add, insert, duplicate, remove and move items of a "
       "vector")
  {
    std::vector<std::string> items = {"a", "b", "c"};
    CHECK(fieldEdits::applyListEdit(items, {ListOp::Add}));
    CHECK(items == std::vector<std::string>({"a", "b", "c", ""}));
    CHECK(fieldEdits::applyListEdit(items, {ListOp::InsertAbove, 1}));
    CHECK(items == std::vector<std::string>({"a", "", "b", "c", ""}));
    CHECK(fieldEdits::applyListEdit(items, {ListOp::Remove, 4}));
    CHECK(fieldEdits::applyListEdit(items, {ListOp::Remove, 1}));
    CHECK(fieldEdits::applyListEdit(items, {ListOp::Duplicate, 0}));
    CHECK(items == std::vector<std::string>({"a", "a", "b", "c"}));
    CHECK(fieldEdits::applyListEdit(items, {ListOp::Move, 3, 0}));
    CHECK(items == std::vector<std::string>({"c", "a", "a", "b"}));
    CHECK(fieldEdits::applyListEdit(items, {ListOp::Move, 0, 3}));
    CHECK(items == std::vector<std::string>({"a", "a", "b", "c"}));
  }

  TEST("a list edit naming an item that isn't there should change nothing")
  {
    std::vector<int> items = {1, 2};
    CHECK(!fieldEdits::applyListEdit(items, {ListOp::Remove, 2}));
    CHECK(!fieldEdits::applyListEdit(items, {ListOp::Duplicate, 5}));
    CHECK(!fieldEdits::applyListEdit(items, {ListOp::InsertAbove, 3}));
    CHECK(!fieldEdits::applyListEdit(items, {ListOp::Move, 0, 2}));
    CHECK(!fieldEdits::applyListEdit(items, {ListOp::Move, 1, 1}));
    CHECK(items == std::vector<int>({1, 2}));
  }

  TEST("list edits should work on a JSON array, as kept references are")
  {
    json kept = json::array({"2", nullptr, "96"});
    CHECK(fieldEdits::applyListEdit(kept, {ListOp::Move, 2, 0}));
    CHECK(kept == json::array({"96", "2", nullptr}));
    CHECK(fieldEdits::applyListEdit(kept, {ListOp::Duplicate, 0}));
    CHECK(kept == json::array({"96", "96", "2", nullptr}));
  }

  TEST("a reflected list field should be edited through its ListOps, and "
       "struct items labelled by their first string")
  {
    Spawner spawner;
    const FieldInfo& waves = wavesField();
    CHECK(fieldEdits::applyListEdit(waves, &spawner, {ListOp::Add}));
    CHECK(fieldEdits::applyListEdit(waves, &spawner, {ListOp::Add}));
    spawner.waves[0].name = "First";
    spawner.waves[1].name = "Second";
    CHECK(fieldEdits::listSize(waves, &spawner) == 2);
    CHECK(fieldEdits::applyListEdit(waves, &spawner, {ListOp::Move, 1, 0}));
    CHECK(names(spawner) == std::vector<std::string>({"Second", "First"}));
    CHECK(fieldEdits::applyListEdit(waves, &spawner, {ListOp::Duplicate, 1}));
    CHECK(fieldEdits::applyListEdit(waves, &spawner, {ListOp::InsertAbove, 0}));
    CHECK(names(spawner) ==
          std::vector<std::string>({"", "Second", "First", "First"}));
    CHECK(fieldEdits::applyListEdit(waves, &spawner, {ListOp::Remove, 2}));
    CHECK(names(spawner) == std::vector<std::string>({"", "Second", "First"}));
    CHECK(!fieldEdits::applyListEdit(waves, &spawner, {ListOp::Remove, 3}));

    const FieldInfo& item = *waves.element;
    const std::string* second = fieldEdits::itemName(item, &spawner.waves[1]);
    CHECK(second && *second == "Second");
    CHECK(fieldEdits::itemName(item, &spawner.waves[0]) == nullptr);
  }

  TEST("a std::array field should take no list edit: its length and slots "
       "are fixed")
  {
    Palette palette;
    const FieldInfo& shades = shadesField();
    CHECK(shades.list->fixedSize == 3u);
    CHECK(fieldEdits::listSize(shades, &palette) == 3u);

    for (const ListEdit& edit : {ListEdit{ListOp::Add},
                                 ListEdit{ListOp::InsertAbove, 0},
                                 ListEdit{ListOp::Duplicate, 1},
                                 ListEdit{ListOp::Remove, 2},
                                 ListEdit{ListOp::Move, 0, 2}})
      CHECK(!fieldEdits::applyListEdit(shades, &palette, edit));

    CHECK((palette.shades == std::array<float, 3>{1.0f, 2.0f, 3.0f}));
  }

  TEST("a prefab picker should offer the prefabs, then the models, each by "
       "name, and preview None, the name or Missing")
  {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "sfs_field_edits_prefabs";
    std::filesystem::remove_all(root);

    for (const char* file : {"prefabs/Wagon.prefab",
                             "prefabs/props/Barrel.prefab",
                             "assets/models/Anvil.glb",
                             "assets/models/Zeppelin.gltf",
                             "assets/textures/Bark.png",
                             "assets/items/Sword.asset"})
    {
      std::filesystem::create_directories((root / file).parent_path());
      std::ofstream(root / file) << "{}";
    }

    const sfs::AssetDatabase assets(root,
                                    sfs::AssetDatabase::Mode::ReadWrite,
                                    sfs::AssetDatabase::projectFolders());
    std::vector<const sfs::AssetRecord*> choices = {nullptr};
    fieldEdits::prefabChoices(assets, choices);
    std::vector<std::string> named;

    for (const sfs::AssetRecord* record : choices)
      named.push_back(record->path.stem().string());

    CHECK(named ==
          std::vector<std::string>({"Barrel", "Wagon", "Anvil", "Zeppelin"}));

    sfs::PrefabRef prefab;
    CHECK(fieldEdits::prefabPreview(prefab, &assets) == "None");
    prefab.setAsset(choices[1]->id);
    CHECK(fieldEdits::prefabPreview(prefab, &assets) == "Wagon");
    CHECK(fieldEdits::prefabPreview(prefab, nullptr) == "Missing");
    prefab.setAsset(
        assets.findByPath(std::filesystem::path("assets/items/Sword.asset"))
            ->id);
    CHECK(fieldEdits::prefabPreview(prefab, &assets) == "Missing");
    prefab.setAsset(sfs::AssetId::generate());
    CHECK(fieldEdits::prefabPreview(prefab, &assets) == "Missing");
    std::filesystem::remove_all(root);
  }

  TEST("a struct of a few one-row fields should be compact")
  {
    CHECK(fieldEdits::compactStruct(waveType()));
    TypeInfo single = waveType();
    single.fields.pop_back();
    CHECK(!fieldEdits::compactStruct(single));
    TypeInfo nested = waveType();
    nested.fields[0].kind = FieldKind::Struct;
    CHECK(!fieldEdits::compactStruct(nested));
    TypeInfo script = waveType();
    script.fields[1].attributes.script = true;
    CHECK(!fieldEdits::compactStruct(script));
  }

  TEST("an enum's dropdown should list each value once, aliases left out")
  {
    const sfs::reflect::EnumInfo& info = swingInfo();
    std::vector<std::string> shown;

    for (const sfs::reflect::EnumValue& value : info.values)
      if (fieldEdits::shown(info, value))
        shown.push_back(value.name);

    CHECK(shown == std::vector<std::string>({"Inward", "Outward", "Sliding"}));
  }

  TEST("an EnumSet's preview should read its names, None or All")
  {
    const sfs::reflect::EnumInfo& info = swingInfo();
    std::string preview = "left over";
    fieldEdits::setPreview(info, 0, preview);
    CHECK(preview == "None");
    fieldEdits::setPreview(info, 0b011, preview);
    CHECK(preview == "Inward, Outward");
    fieldEdits::setPreview(info, 0b111, preview);
    CHECK(preview == "All");
    fieldEdits::setPreview(info, 0b1100, preview);
    CHECK(preview == "Sliding, 3");
  }

  TEST("an override's paths should name nested struct fields, and one path "
       "be erased alone")
  {
    json fields = {{"swing", "Outward"},
                   {"top", {{"angle", 45}, {"pin", {{"size", 2}}}}},
                   {"waves", json::array({{{"delay", 1}}})}};
    std::set<std::string> paths;
    fieldEdits::overridePaths(fields, paths);
    CHECK(
        paths ==
        std::set<std::string>(
            {"swing", "top", "top/angle", "top/pin", "top/pin/size", "waves"}));

    CHECK(fieldEdits::erasePath(fields, "top/pin/size"));
    CHECK(!fields["top"].contains("pin")); // left empty: gone
    CHECK(fields["top"]["angle"] == 45);
    CHECK(!fieldEdits::erasePath(fields, "top/missing"));
    CHECK(fieldEdits::erasePath(fields, "top/angle"));
    CHECK(!fields.contains("top"));
    CHECK(fieldEdits::erasePath(fields, "waves"));
    CHECK(fields == json({{"swing", "Outward"}}));
    CHECK(fieldEdits::fieldPath("", "top") == "top");
    CHECK(fieldEdits::fieldPath("top", "angle") == "top/angle");
  }

  return testing::report("fieldEditsTests");
}
