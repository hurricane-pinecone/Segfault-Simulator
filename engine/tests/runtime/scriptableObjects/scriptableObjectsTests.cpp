#include "../../testHarness.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"
#include "engine/core/util/allocationMetrics.h"
#include "engine/runtime/facilities/assets.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <new>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if SFS_TEST_COUNTS_ALLOCATIONS
// The engine counts allocations only when it's linked statically; otherwise
// these count them (Linux resolves operator new to the program's own), per
// thread, so another thread's can't fail a check.
thread_local std::size_t g_allocations = 0;

void* operator new(std::size_t size)
{
  ++g_allocations;

  if (void* memory = std::malloc(size == 0 ? 1 : size))
    return memory;

  throw std::bad_alloc();
}

void operator delete(void* memory) noexcept { std::free(memory); }

void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#endif

using namespace sfs;
namespace fs = std::filesystem;
using nlohmann::json;

namespace
{
// Allocations so far: the engine's count (inside a ScopedMemoryTracking) in a
// static build, else the test's own.
std::size_t allocationCount()
{
#if SFS_TEST_COUNTS_ALLOCATIONS
  return g_allocations;
#else
  return getMemoryMetrics().allocationCount.load();
#endif
}

// A scriptable object type, registered by hand as generated code would.
struct ItemDef : ScriptableObject
{
  std::string displayName;
  int value = 10;
  AssetRef<ItemDef> upgradesTo;
  AssetRefList<ItemDef> parts;

  static inline int alive = 0; // live objects, to see them freed
  ItemDef() { ++alive; }
  ~ItemDef() override { --alive; }
};

struct OtherDef : ScriptableObject
{
};

// A type only ever defaulted (never loaded), for AssetRef::getOrDefault().
struct DefaultedDef : ScriptableObject
{
  int value = 3;
};

// A type derived from another reflected one (as a game's TruckSpec from
// the engine's VehicleSpec), registered as generated code would.
struct MagicItemDef : ItemDef
{
  float charge = 1.5f;
};

// One whose base is never registered.
struct Orphan : ScriptableObject
{
  int own = 3;
};

// One registered only after its assets are first asked for, as a game
// module's types are once it's built.
struct LateDef : ScriptableObject
{
  int value = 0;
};

struct Project
{
  fs::path root = fs::temp_directory_path() / "sfs_data_assets";
  Project()
  {
    fs::remove_all(root);
    fs::create_directories(root / "assets/items");
  }
  ~Project() { fs::remove_all(root); }

  void write(const std::string& name,
             const std::string& type,
             const json& fields,
             const std::string& folder = "assets/items")
  {
    fs::create_directories(root / folder);
    std::ofstream(root / folder / (name + ".asset"))
        << ScriptableObjects::fileContents(type, fields).dump(2);
  }
};

// The lookups AssetRef caches made, through a resolver that counts them.
std::atomic<int> g_lookups{0};

// Counts the warnings logged that contain some text, while it's alive.
struct Warnings
{
  explicit Warnings(std::string text)
      : sink(Logger::addSink(
            [this, text = std::move(text)](Logger::Level level,
                                           const std::string& message)
            {
              if (level == Logger::Level::Warn &&
                  message.find(text) != std::string::npos)
                ++count;
            }))
  {
  }
  Warnings(const Warnings&) = delete;
  Warnings& operator=(const Warnings&) = delete;
  ~Warnings() { Logger::removeSink(sink); }

  int count = 0;
  Logger::SinkId sink;
};

void countLookups()
{
  g_lookups = 0;
  detail::setScriptableObjectResolver(
      [](const AssetId& asset)
      {
        ++g_lookups;
        return detail::scriptableObjects().get(asset);
      });
}

void stopCountingLookups()
{
  detail::setScriptableObjectResolver(
      [](const AssetId& asset)
      { return detail::scriptableObjects().get(asset); });
}

reflect::FieldInfo
fieldOf(const char* name, reflect::FieldKind kind, void* (*address)(void*))
{
  reflect::FieldInfo field;
  field.name = name;
  field.kind = kind;
  field.address = address;
  return field;
}

void registerDerived()
{
  using namespace reflect;
  TypeInfo magic = scriptableObjectType<MagicItemDef>(
      "MagicItemDef", "Magic Item Def", "derived");
  // Registered under short keys here, as its base is.
  magic.base = "ItemDef";
  magic.fields.push_back(fieldOf(
      "charge",
      FieldKind::Float,
      [](void* o) -> void* { return &objectAs<MagicItemDef>(o)->charge; }));
  types().add(magic);
}

void registerTypes()
{
  using namespace reflect;
  TypeInfo item = scriptableObjectType<ItemDef>("ItemDef", "Item Def", "test");
  const auto add =
      [&](const char* name, FieldKind kind, void* (*address)(void*))
  {
    FieldInfo field;
    field.name = name;
    field.kind = kind;
    field.address = address;
    item.fields.push_back(field);
  };
  add("displayName",
      FieldKind::String,
      [](void* o) -> void* { return &objectAs<ItemDef>(o)->displayName; });
  add("value",
      FieldKind::Int,
      [](void* o) -> void* { return &objectAs<ItemDef>(o)->value; });
  add("upgradesTo",
      FieldKind::AssetRef,
      [](void* o) -> void* { return &objectAs<ItemDef>(o)->upgradesTo; });
  item.fields.back().attributes.assetType = "ItemDef";
  add("parts",
      FieldKind::AssetRefList,
      [](void* o) -> void* { return &objectAs<ItemDef>(o)->parts; });
  item.fields.back().attributes.assetType = "ItemDef";
  types().add(item);
  types().add(scriptableObjectType<OtherDef>("OtherDef", "Other Def", "test"));
}

AssetId idOf(const AssetDatabase& catalogue,
             const std::string& name,
             const std::string& folder = "assets/items")
{
  return catalogue.findByPath(folder + "/" + name + ".asset")->id;
}
} // namespace

int main()
{
  registerTypes();

  TEST("a scriptable object should load from its file, shared, with refs to "
       "others, and reload in place when it's forgotten")
  {
    Project project;
    project.write(
        "Sword", "ItemDef", {{"displayName", "Sword"}, {"value", 25}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    const AssetId sword = idOf(catalogue, "Sword");
    project.write(
        "Dagger",
        "ItemDef",
        {{"displayName", "Dagger"}, {"upgradesTo", sword.reference()}});
    catalogue.refresh();

    ScriptableObjects assets;
    assets.setCatalogue(&catalogue);
    CHECK(assets.list("ItemDef").size() == 2u);
    CHECK(assets.list("OtherDef").empty());

    const ItemDef* dagger = assets.get<ItemDef>(idOf(catalogue, "Dagger"));
    CHECK(dagger && dagger->displayName == "Dagger" &&
          dagger->value == 10); // value: its default
    CHECK(dagger->upgradesTo.asset() == sword);
    CHECK(assets.get<ItemDef>(sword) ==
          assets.get<ItemDef>(sword)); // one object, shared
    CHECK(assets.get<ItemDef>(sword.reference()) ==
          assets.get<ItemDef>(sword));             // by "asset:<id>" too
    CHECK(assets.get<OtherDef>(sword) == nullptr); // not that type
    CHECK(assets.get("asset:00000000000000000000000000000001") == nullptr);

    // All of a type, by name.
    const AssetList<ItemDef> all = assets.all<ItemDef>();
    CHECK(all.size() == 2u && all[0].name == "Dagger" &&
          all[1].data->value == 25 && all[1].asset == sword);

    // Forgotten (its file changed), it's read again at the next sync, in
    // place; cleared, all are freed.
    const ItemDef* before = assets.get<ItemDef>(sword);
    project.write(
        "Sword", "ItemDef", {{"displayName", "Sword"}, {"value", 40}});
    assets.forget(sword);
    CHECK(assets.get<ItemDef>(sword)->value == 25);
    assets.sync();
    CHECK(assets.get<ItemDef>(sword) == before && before->value == 40);
    assets.clear();
    CHECK(ItemDef::alive == 0);
  }

  TEST("AssetRef should get its asset through the shared scriptable objects, "
       "looked up once and then read from its cache")
  {
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    detail::scriptableObjects().setCatalogue(&catalogue);
    countLookups();

    AssetRef<ItemDef> ref;
    CHECK(!ref && ref.empty());
    CHECK(g_lookups == 0); // unset: nothing to look up
    ref.setAsset(idOf(catalogue, "Shield"));
    CHECK(ref && ref->value == 7);
    const ItemDef* shield = ref.get();
    int hits = 0;

    for (int i = 0; i < 100; ++i)
      hits += ref.get() == shield ? 1 : 0;

    CHECK(hits == 100 && g_lookups == 1);

    // A copy takes the cache along.
    const AssetRef<ItemDef> copy = ref;
    CHECK(copy.get() == shield && g_lookups == 1);

    // The stamp moved: looked up again, once.
    detail::ScriptableStamp::bump();
    CHECK(ref.get() == shield && ref.get() == shield);
    CHECK(g_lookups == 2);

    // Set again (even to the same asset): looked up again.
    ref.setAsset(idOf(catalogue, "Shield"));
    CHECK(ref.get() == shield && g_lookups == 3);
    ref.setAsset({});
    CHECK(ref.get() == nullptr && ref.empty());

    stopCountingLookups();
    detail::scriptableObjects().setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("a catalogue change should move the stamp at the next sync, and "
       "references and lists should follow it")
  {
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    project.write("Axe", "ItemDef", {{"value", 9}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetId axe = idOf(catalogue, "Axe");
    const AssetRef<ItemDef> axeRef(axe);
    const AssetRef<ItemDef> shieldRef(idOf(catalogue, "Shield"));
    const ItemDef* shield = shieldRef.get();
    CHECK(axeRef && shield && assets.all<ItemDef>().size() == 2u);

    // Nothing changed: no move.
    const uint64_t stamp = detail::ScriptableStamp::current();
    assets.sync();
    CHECK(detail::ScriptableStamp::current() == stamp);

    // One added: listed after the sync; the view from before is as it was.
    const AssetList<ItemDef> before = assets.all<ItemDef>();
    project.write("Bow", "ItemDef", {{"value", 4}});
    catalogue.refresh();
    assets.sync();
    CHECK(detail::ScriptableStamp::current() != stamp);
    CHECK(before.size() == 2u);
    CHECK(assets.all<ItemDef>().size() == 3u);
    CHECK(assets.find<ItemDef>("Bow") &&
          assets.find<ItemDef>("Bow")->value == 4);
    CHECK(shieldRef.get() == shield); // still the same object

    // One renamed: the same object, under its new name.
    CHECK(catalogue.move(axe, "assets/items/Hatchet.asset"));
    assets.sync();
    CHECK(assets.find<ItemDef>("Axe") == nullptr);
    CHECK(assets.find<ItemDef>("Hatchet") == axeRef.get());

    // One removed: gone from the list, and its references give null.
    const int alive = ItemDef::alive;
    CHECK(catalogue.remove(axe));
    assets.sync();
    CHECK(!axeRef && assets.all<ItemDef>().size() == 2u);
    CHECK(ItemDef::alive == alive - 1);
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("an asset edited should reload in place: the same object with the new "
       "values, and no stamp move")
  {
    Project project;
    project.write(
        "Shield", "ItemDef", {{"displayName", "Shield"}, {"value", 7}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetId id = idOf(catalogue, "Shield");
    const AssetRef<ItemDef> ref(id);
    const ItemDef* shield = ref.get();
    const AssetList<ItemDef> view = assets.all<ItemDef>();

    // A field left out of the file goes back to its default.
    project.write("Shield", "ItemDef", {{"value", 12}});
    assets.forget(id);
    const uint64_t stamp = detail::ScriptableStamp::current();
    assets.sync();
    CHECK(detail::ScriptableStamp::current() == stamp);
    CHECK(ref.get() == shield && shield->value == 12 &&
          shield->displayName.empty());
    CHECK(view.size() == 1u && view[0].data == shield);
    CHECK(assets.all<ItemDef>()[0].data == shield);

    // Now of another type: made afresh, with a stamp move.
    project.write("Shield", "OtherDef", json::object());
    assets.forget(id);
    assets.sync();
    CHECK(detail::ScriptableStamp::current() != stamp);
    CHECK(ref.get() == nullptr && assets.all<ItemDef>().empty());
    CHECK(assets.list("OtherDef").size() == 1u);
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("a scriptable object should know its asset's name, kept through a "
       "reload in place and a rename, and kept by assignment")
  {
    Project project;
    project.write("Lantern", "ItemDef", {{"value", 3}});
    project.write("Rope", "ItemDef", {{"value", 1}}, "assets/items/tools");
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetId id = idOf(catalogue, "Lantern");
    const AssetRef<ItemDef> ref(id);
    const ItemDef* lantern = ref.get();
    CHECK(lantern && lantern->assetName() == "Lantern");
    CHECK(assets.find<ItemDef>("Rope") &&
          assets.find<ItemDef>("Rope")->assetName() == "Rope");

    // Reloaded in place (set back to its defaults first): still named.
    project.write("Lantern", "ItemDef", {{"value", 8}});
    assets.forget(id);
    assets.sync();
    CHECK(ref.get() == lantern && lantern->value == 8 &&
          lantern->assetName() == "Lantern");

    // Renamed or moved: the same object, under its new name.
    CHECK(catalogue.move(id, "assets/items/Lamp.asset"));
    assets.sync();
    CHECK(ref.get() == lantern && lantern->assetName() == "Lamp");
    CHECK(assets.find<ItemDef>("Lamp") == lantern);
    CHECK(catalogue.move(id, "assets/items/old/Lamp Old.asset"));
    assets.sync();
    CHECK(lantern->assetName() == "Lamp Old");

    // A copy is of the same asset; assigning to an object keeps its own.
    // (Copied as the base: ItemDef counts only the objects it makes.)
    ScriptableObject copy = *lantern;
    CHECK(copy.assetName() == "Lamp Old");
    const DefaultedDef unnamed;
    CHECK(unnamed.assetName().empty());
    copy = unnamed;
    CHECK(copy.assetName() == "Lamp Old");
    ScriptableObject moved = std::move(copy);
    CHECK(moved.assetName() == "Lamp Old");
    moved = ScriptableObject();
    CHECK(moved.assetName() == "Lamp Old");
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("a reference to an asset that arrives later should find it once the "
       "catalogue has it")
  {
    Project project;
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetId id = AssetId::generate();
    const AssetRef<ItemDef> ref(id);
    CHECK(ref.get() == nullptr); // not there yet: kept as a failure

    // Pulled in with its .meta, as a version control update would bring it.
    project.write("Bow", "ItemDef", {{"value", 4}});
    std::ofstream(project.root / "assets/items/Bow.asset.meta")
        << json{{"formatVersion", 1}, {"id", id.toString()}}.dump();
    CHECK(catalogue.refresh());
    assets.sync();
    CHECK(ref.get() && ref.get()->value == 4);
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("changes held back (the editor's Play) should wait, and all apply at "
       "the first sync after")
  {
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    project.write("Axe", "ItemDef", {{"value", 9}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetId shieldId = idOf(catalogue, "Shield");
    const AssetId axeId = idOf(catalogue, "Axe");
    const AssetRef<ItemDef> shield(shieldId);
    const AssetRef<ItemDef> axe(axeId);
    const ItemDef* held = shield.get();
    CHECK(held && axe && assets.all<ItemDef>().size() == 2u);

    // Play: one edited, one added, one renamed and one removed.
    assets.setHeld(true);
    project.write("Shield", "ItemDef", {{"value", 12}});
    assets.forget(shieldId);
    project.write("Bow", "ItemDef", {{"value", 4}});
    catalogue.refresh();
    CHECK(catalogue.move(shieldId, "assets/items/Buckler.asset"));
    CHECK(catalogue.remove(axeId));
    const uint64_t stamp = detail::ScriptableStamp::current();

    for (int frame = 0; frame < 3; ++frame)
      assets.sync();

    CHECK(detail::ScriptableStamp::current() == stamp);
    CHECK(shield.get() == held && held->value == 7);
    CHECK(axe.get() != nullptr);
    CHECK(assets.all<ItemDef>().size() == 2u);
    CHECK(assets.find<ItemDef>("Bow") == nullptr);

    // Stop: everything at once, the edited one in place.
    assets.setHeld(false);
    assets.sync();
    CHECK(detail::ScriptableStamp::current() != stamp);
    CHECK(shield.get() == held && held->value == 12);
    CHECK(!axe);
    CHECK(assets.find<ItemDef>("Buckler") == held);
    CHECK(assets.find<ItemDef>("Bow") &&
          assets.find<ItemDef>("Bow")->value == 4);
    CHECK(assets.all<ItemDef>().size() == 2u);
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("AssetRef::getOrDefault should give the asset, or one shared default "
       "when it's unset or missing, warning once")
  {
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    detail::scriptableObjects().setCatalogue(&catalogue);

    // The defaults live for the program, so they're a type no other test
    // counts the live objects of.
    const AssetRef<DefaultedDef> unset;
    const AssetRef<DefaultedDef> missing(AssetId{1, 2});
    const AssetRef<ItemDef> found(idOf(catalogue, "Shield"));

    const Warnings warnings("DefaultedDef's defaults");
    CHECK(found.getOrDefault().value == 7);
    CHECK(unset.getOrDefault().value == 3);
    CHECK(&unset.getOrDefault() == &missing.getOrDefault());
    CHECK(warnings.count == 1);
    detail::scriptableObjects().setCatalogue(nullptr);
    CHECK(ItemDef::alive == 0);
  }

  TEST("AssetRef::get<U> and getOrDefault<U> should give the asset as a "
       "derived type, or U's defaults, warning once")
  {
    registerDerived();
    Project project;
    project.write("Wand", "MagicItemDef", {{"value", 30}, {"charge", 4.0}});
    project.write("Stick", "ItemDef", {{"value", 2}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    detail::scriptableObjects().setCatalogue(&catalogue);
    const AssetRef<ItemDef> wand(idOf(catalogue, "Wand"));
    const AssetRef<ItemDef> stick(idOf(catalogue, "Stick"));

    const MagicItemDef* magic = wand.get<MagicItemDef>();
    CHECK(magic && magic == wand.get() && magic->charge == 4.0f);
    CHECK(wand.getOrDefault<MagicItemDef>().charge == 4.0f);
    CHECK(stick.get() && stick.get<MagicItemDef>() == nullptr);

    const Warnings warnings("::MagicItemDef's defaults");
    const MagicItemDef& defaults = stick.getOrDefault<MagicItemDef>();
    CHECK(defaults.charge == 1.5f && defaults.value == 10);
    CHECK(&stick.getOrDefault<MagicItemDef>() == &defaults);
    CHECK(warnings.count == 1);
    detail::scriptableObjects().setCatalogue(nullptr);
    CHECK(ItemDef::alive == 1); // the shared default MagicItemDef
  }

  TEST("AssetRefList should load, save and get its assets in order, give "
       "them as a range, and know what it contains")
  {
    const int defaults = ItemDef::alive;
    Project project;
    project.write("Blade", "ItemDef", {{"value", 3}});
    project.write("Hilt", "ItemDef", {{"value", 1}});
    project.write("Gem", "ItemDef", {{"value", 8}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    const std::string blade = idOf(catalogue, "Blade").reference();
    const std::string hilt = idOf(catalogue, "Hilt").reference();
    const std::string gone = "asset:00000000000000000000000000000001";
    project.write(
        "Sword", "ItemDef", {{"parts", json::array({hilt, "", gone, blade})}});
    catalogue.refresh();
    detail::scriptableObjects().setCatalogue(&catalogue);

    const auto* sword =
        detail::scriptableObjects().get<ItemDef>(idOf(catalogue, "Sword"));
    CHECK(sword && sword->parts.size() == 4u);
    CHECK(sword->parts.get(0) && sword->parts.get(0)->value == 1);
    CHECK(sword->parts.get(1) == nullptr); // unset
    CHECK(sword->parts.get(2) == nullptr); // missing
    CHECK(sword->parts.get(9) == nullptr); // past the end

    // all(): the ones there, in order, read in place.
    std::vector<const ItemDef*> all;

    for (const ItemDef* part : sword->parts.all())
      all.push_back(part);

    CHECK(all.size() == 2u && all[0]->value == 1 && all[1]->value == 3);
    CHECK(!sword->parts.all().empty() && AssetRefList<ItemDef>().all().empty());

    // contains(): by the object.
    const ItemDef* gem =
        detail::scriptableObjects().get<ItemDef>(idOf(catalogue, "Gem"));
    CHECK(sword->parts.contains(all[1]) && !sword->parts.contains(gem));
    CHECK(!sword->parts.contains(nullptr));

    // Saved as an array of its assets, unset and missing ones kept; loaded
    // back, the same.
    const reflect::TypeInfo& type = *reflect::types().find("ItemDef");
    const SceneSerializer serializer(reflect::types(), nullptr);
    const json saved = serializer.saveObject(type, const_cast<ItemDef*>(sword));
    CHECK(saved["parts"] == json::array({hilt, "", gone, blade}));
    ItemDef copy;
    serializer.loadObject(type, &copy, saved);
    CHECK(copy.parts == sword->parts);

    // Not an array of strings: left as it was.
    ItemDef bad;
    bad.parts.assets = {AssetRefBase(idOf(catalogue, "Blade"))};
    serializer.loadObject(type, &bad, {{"parts", 3}});
    serializer.loadObject(type, &bad, {{"parts", json::array({blade, 3})}});
    CHECK(bad.parts.size() == 1u && bad.parts.get(0)->value == 3);
    detail::scriptableObjects().setCatalogue(nullptr);
    CHECK(ItemDef::alive == defaults + 2); // copy and bad
  }

  TEST("an asset reference should save exactly the JSON it was loaded from, "
       "and one that isn't a reference should load unset, warned once")
  {
    const json fields = {
        {"displayName", "Spear"},
        {"value", 4},
        {"upgradesTo", "asset:63caefd5affab3338cca8085cf7c5d24"},
        {"parts",
         json::array({"asset:00000000000000000000000000000001",
                      "",
                      "asset:ffffffffffffffffffffffffffffffff"})}};
    const reflect::TypeInfo& type = *reflect::types().find("ItemDef");
    const SceneSerializer serializer(reflect::types(), nullptr);
    ItemDef spear;
    serializer.loadObject(type, &spear, fields);
    CHECK(spear.upgradesTo.asset() ==
          AssetId{0x63caefd5affab333, 0x8cca8085cf7c5d24});
    CHECK(serializer.saveObject(type, &spear).dump(2) == fields.dump(2));

    ItemDef unset;
    CHECK(serializer.saveObject(type, &unset)["upgradesTo"] == "");

    const Warnings warnings("isn't an asset reference");
    ItemDef odd;

    for (int i = 0; i < 2; ++i)
      serializer.loadObject(
          type,
          &odd,
          {{"upgradesTo", "Sword"}, {"parts", json::array({"x", "asset:1"})}});

    CHECK(odd.upgradesTo.empty() && odd.parts.size() == 2u &&
          odd.parts.assets[0].empty() && odd.parts.assets[1].empty());
    CHECK(warnings.count == 3);
    CHECK(serializer.saveObject(type, &odd)["parts"] == json::array({"", ""}));

    // Upper-case digits read too.
    CHECK(AssetId::parseReference("asset:63CAEFD5AFFAB3338CCA8085CF7C5D24") ==
          spear.upgradesTo.asset());
    CHECK(!AssetId::parseReference("63caefd5affab3338cca8085cf7c5d24"));
    CHECK(AssetId{}.reference().empty());
  }

  TEST("all<T>() should be a cached view: the same list until something "
       "changes, with derived types, and find by name")
  {
    registerDerived();
    const int defaults = ItemDef::alive;
    Project project;
    project.write("Wand", "MagicItemDef", {{"value", 30}});
    project.write("Sword", "ItemDef", {{"value", 25}});
    project.write("Sword", "ItemDef", {{"value", 5}}, "assets/items/old");
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);

    const Warnings warnings("Two ItemDef assets are named 'Sword'");
    const AssetList<ItemDef> items = assets.all<ItemDef>();
    CHECK(warnings.count == 1);
    CHECK(items.size() == 3u && items[0].name == "Sword" &&
          items[1].name == "Sword" && items[2].name == "Wand");
    CHECK(items[0].data->value == 25); // the first by path
    CHECK(items[2].asset == idOf(catalogue, "Wand"));
    std::size_t seen = 0;

    for (const auto item : items)
      seen += item.data ? 1 : 0;

    CHECK(seen == 3u);

    // The same list, read in place, however often it's asked for, with no
    // allocation.
    const std::size_t allocations = allocationCount();
    int same = 0;
    {
      ScopedMemoryTracking tracking(MemoryTrackingPhase::Update);

      for (int i = 0; i < 1000; ++i)
        same += &assets.all<ItemDef>()[0].name == &items[0].name ? 1 : 0;
    }
    CHECK(same == 1000);
    CHECK(allocationCount() == allocations);
    CHECK(warnings.count == 1);

    // Derived types: in their own list and their bases'.
    const AssetList<MagicItemDef> magic = assets.all<MagicItemDef>();
    CHECK(magic.size() == 1u && magic[0].data->value == 30 &&
          magic[0].data == items[2].data);
    CHECK(assets.all<OtherDef>().empty());

    // By name.
    CHECK(assets.find<ItemDef>("Sword") == items[0].data);
    CHECK(assets.find<ItemDef>("Wand") == magic[0].data);
    CHECK(items.find("Wand") == magic[0].data);
    CHECK(assets.find<ItemDef>("Shield") == nullptr);
    CHECK(assets.find<MagicItemDef>("Sword") == nullptr);
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == defaults);
  }

  TEST("clearModule should destroy a module's assets and drop the lists, and "
       "a type registered later should find its assets")
  {
    const int defaults = ItemDef::alive;
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    project.write("Late", "LateDef", {{"value", 6}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetRef<ItemDef> shield(idOf(catalogue, "Shield"));
    CHECK(shield && assets.all<ItemDef>().size() == 1u);

    const uint64_t stamp = detail::ScriptableStamp::current();
    assets.clearModule("test");
    CHECK(detail::ScriptableStamp::current() != stamp);
    CHECK(ItemDef::alive == defaults);
    CHECK(shield && shield->value == 7); // loaded afresh
    CHECK(ItemDef::alive == defaults + 1);

    // Its type not registered yet: none, until a module registers it.
    const AssetRef<LateDef> late(idOf(catalogue, "Late"));
    CHECK(!late && assets.all<LateDef>().empty());
    reflect::types().add(
        reflect::scriptableObjectType<LateDef>("LateDef", "Late Def", "late"));
    assets.typesChanged();
    CHECK(late && late->value == 0 && assets.all<LateDef>().size() == 1u);
    assets.clearModule("late");
    reflect::types().removeModule("late");
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == defaults);
  }

  TEST("the assets facility should give the catalogue's lists and lookups, "
       "even with no scene")
  {
    const int defaults = ItemDef::alive;
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    project.write("Axe", "ItemDef", {{"value", 9}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    detail::scriptableObjects().setCatalogue(&catalogue);

    const facility::Assets assets = facility::Assets::in(nullptr);
    const AssetList<ItemDef> items = assets.all<ItemDef>();
    CHECK(!assets.available()); // no scene: no model loading
    CHECK(items.size() == 2u && items[0].name == "Axe");
    CHECK(assets.find<ItemDef>("Shield") &&
          assets.find<ItemDef>("Shield")->value == 7);
    CHECK(&assets.all<ItemDef>()[0].name == &items[0].name);
    detail::scriptableObjects().setCatalogue(nullptr);
    CHECK(ItemDef::alive == defaults);
  }

  TEST("references and lists should be read from several threads at once")
  {
    const int defaults = ItemDef::alive;
    Project project;
    project.write("Shield", "ItemDef", {{"value", 7}});
    project.write("Axe", "ItemDef", {{"value", 9}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    ScriptableObjects& assets = detail::scriptableObjects();
    assets.setCatalogue(&catalogue);
    const AssetRef<ItemDef> shield(idOf(catalogue, "Shield"));
    const std::vector<AssetRef<ItemDef>> axes(
        64, AssetRef<ItemDef>(idOf(catalogue, "Axe")));
    std::atomic<int> wrong{0};
    // As a game's jobs read them: on a worker pool's threads.
    WorkerPool pool(4);

    for (int t = 0; t < 4; ++t)
      pool.submit(
          [&]
          {
            for (std::size_t i = 0; i < 2000; ++i)
            {
              const ItemDef* found = shield.get();
              const ItemDef* axe = axes[i % axes.size()].get();
              const AssetList<ItemDef> items = assets.all<ItemDef>();

              if (!found || found->value != 7 || !axe || axe->value != 9 ||
                  items.size() != 2u || items.find("Axe") != axe)
                ++wrong;
            }
          });

    while (pool.pending() > 0)
      std::this_thread::yield();

    CHECK(wrong == 0);
    assets.setCatalogue(nullptr);
    CHECK(ItemDef::alive == defaults);
  }

  TEST("a derived type should have its bases' fields first, then its own, "
       "and know what it is")
  {
    registerDerived();
    const reflect::TypeInfo* magic = reflect::types().find("MagicItemDef");
    CHECK(magic && magic->kind == reflect::TypeKind::ScriptableObject);
    CHECK(magic && magic->fields.size() == 5u);
    CHECK(magic && magic->fields[0].name == "displayName" &&
          magic->fields[0].owner == "ItemDef");
    CHECK(magic && magic->fields[4].name == "charge" &&
          magic->fields[4].owner == "MagicItemDef");
    CHECK(reflect::types().isA("MagicItemDef", "ItemDef"));
    CHECK(reflect::types().isA("MagicItemDef", "MagicItemDef"));
    CHECK(!reflect::types().isA("ItemDef", "MagicItemDef"));
    CHECK(reflect::types().chain("MagicItemDef") ==
          std::vector<std::string>({"MagicItemDef", "ItemDef"}));
    // The base's own list is untouched.
    CHECK(reflect::types().find("ItemDef")->fields.size() == 4u);
  }

  TEST("a derived asset should load and save every level's fields, and an "
       "AssetRef to its base should take it")
  {
    registerDerived();
    Project project;
    project.write("Wand",
                  "MagicItemDef",
                  {{"displayName", "Wand"}, {"value", 30}, {"charge", 4.0}});
    project.write("Stick", "ItemDef", {{"value", 2}});
    AssetDatabase catalogue(
        project.root, AssetDatabase::Mode::ReadWrite, {"assets"});
    detail::scriptableObjects().setCatalogue(&catalogue);
    const AssetId wand = idOf(catalogue, "Wand");

    const auto* magic = detail::scriptableObjects().get<MagicItemDef>(wand);
    CHECK(magic && magic->displayName == "Wand" && magic->value == 30 &&
          magic->charge == 4.0f);
    const AssetRef<ItemDef> ref(wand);
    CHECK(ref && ref->value == 30 && ref.get() == magic);

    // Round trip: saved, every level's fields; loaded back, the same.
    const reflect::TypeInfo& type = *reflect::types().find("MagicItemDef");
    const SceneSerializer serializer(reflect::types(), nullptr);
    const json saved =
        serializer.saveObject(type, const_cast<MagicItemDef*>(magic));
    CHECK(saved.value("value", 0) == 30 &&
          saved.value("charge", 0.0f) == 4.0f &&
          saved.value("displayName", std::string()) == "Wand");
    std::unique_ptr<void, void (*)(void*)> copy(
        type.scriptable.create(), type.scriptable.destroy);
    serializer.loadObject(type, copy.get(), saved);
    const auto* back = dynamic_cast<const MagicItemDef*>(
        static_cast<ScriptableObject*>(copy.get()));
    CHECK(back && back->value == 30 && back->charge == 4.0f &&
          back->displayName == "Wand");

    // The picker's list for the base has both; the derived one's, its own.
    const auto bases = detail::scriptableObjects().list("ItemDef");
    CHECK(bases.size() == 2u);
    const auto derived = detail::scriptableObjects().list("MagicItemDef");
    CHECK(derived.size() == 1u && derived[0].asset == wand);
    CHECK(detail::scriptableObjects().get<MagicItemDef>(
              idOf(catalogue, "Stick")) == nullptr);
    detail::scriptableObjects().setCatalogue(nullptr);
  }

  TEST("a type whose base is unknown or removed should keep its own fields, "
       "and get the base's when it comes")
  {
    using namespace reflect;
    TypeInfo orphan =
        scriptableObjectType<Orphan>("Orphan", "Orphan", "orphans");
    orphan.base = "LaterBase";
    orphan.fields.push_back(fieldOf("own",
                                    FieldKind::Int,
                                    [](void* o) -> void*
                                    { return &objectAs<Orphan>(o)->own; }));
    types().add(orphan);
    CHECK(types().find("Orphan")->fields.size() == 1u);
    CHECK(!types().isA("Orphan", "LaterBase"));

    // (Shaped like one: a base with one field, from another module.)
    TypeInfo base =
        scriptableObjectType<OtherDef>("LaterBase", "Later Base", "bases");
    base.fields.push_back(
        fieldOf("extra", FieldKind::Int, [](void* o) -> void* { return o; }));
    types().add(base);
    CHECK(types().find("Orphan")->fields.size() == 2u);
    CHECK(types().find("Orphan")->fields[0].name == "extra");
    CHECK(types().isA("Orphan", "LaterBase"));

    types().removeModule("bases");
    CHECK(types().find("Orphan")->fields.size() == 1u);
    CHECK(types().find("Orphan")->fields[0].name == "own");
    types().removeModule("orphans");
  }

  return testing::report("scriptableObjectsTests");
}
