#include "../../testHarness.h"
#include "../rendering/mockRenderer.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/sceneIdComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/serialization/prefabComponents.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "engine/runtime/serialization/unresolvedComponents.h"
#include "rigComponent.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Relationships in scene and prefab files (docs/runtime/serialization): saved
// on the source with a "$target" reference, related when a load's references
// resolve, kept when they can't be.

using namespace sfs;
using sfs::testing3d::LogLines;
using sfs::testing3d::MockRenderer;
using json = nlohmann::json;

namespace
{

// A rider on a mount: one each way.
struct [[sfs::relationship(one_to_one)]] MountedOn
{
};

// A team member, their rank, and who recruited them.
struct [[sfs::relationship]] MemberOf
{
  int rank = 0;
  Entity recruiter;
};

// What an entity is looking at right now: runtime only.
struct [[sfs::relationship(hidden)]] Watching
{
};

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

  Entity named(const std::string& name, const Entity& parent = {})
  {
    Entity entity = scene.createEntity();
    entity.addComponent<NameComponent>(name);

    if (parent.isValid())
      hierarchy::setParent(entity, parent);

    return entity;
  }

  // The first entity (in id order) with that name.
  Entity find(const std::string& name)
  {
    scene.update(0.0); // new entities are listed once the scene updates

    // Entities made this frame too, which queries list only once flushed.
    // sfs-ignore-next-line(filter-in-loop)
    for (Entity entity : scene.entities())
      if (const NameComponent* named =
              entity.getComponent<const NameComponent>();
          named && named->name == name)
        return entity;

    return {};
  }

  // The prefab instances' roots, in id order.
  std::vector<Entity> instances()
  {
    scene.update(0.0);
    std::vector<Entity> roots;

    // Entities made this frame too, which queries list only once flushed.
    // sfs-ignore-next-line(filter-in-loop)
    for (Entity entity : scene.entities())
      if (entity.hasComponent<PrefabInstanceComponent>())
        roots.push_back(entity);

    std::sort(roots.begin(), roots.end());
    return roots;
  }

  // Save, clear and load the scene again, as an undo step does.
  json reload()
  {
    const json saved = serializer().save(scene);

    for (Entity entity : scene.entities())
      scene.destroyEntity(entity);

    scene.update(0.0);
    serializer().load(saved, scene);
    scene.update(0.0);
    return saved;
  }
};

// Register the relationships with the process's types, as sfs-codegen would.
void registerRelations()
{
  if (reflect::types().find("MemberOf"))
    return;

  reflect::types().add(
      reflect::componentType<MountedOn>("MountedOn", "Mounted On", "tests"));
  reflect::types().add(
      reflect::componentType<Watching>("Watching", "Watching", "tests"));

  reflect::TypeInfo memberOf =
      reflect::componentType<MemberOf>("MemberOf", "Member Of", "tests");
  reflect::FieldInfo rank;
  rank.name = "rank";
  rank.displayName = "Rank";
  rank.kind = reflect::FieldKind::Int;
  rank.address = [](void* object) -> void*
  { return &static_cast<MemberOf*>(object)->rank; };
  memberOf.fields.push_back(std::move(rank));
  reflect::FieldInfo recruiter;
  recruiter.name = "recruiter";
  recruiter.displayName = "Recruiter";
  recruiter.kind = reflect::FieldKind::Entity;
  recruiter.address = [](void* object) -> void*
  { return &static_cast<MemberOf*>(object)->recruiter; };
  memberOf.fields.push_back(std::move(recruiter));
  reflect::types().add(std::move(memberOf));
}

// A troop: a rider ($id 1) on its horse ($id 2), a member of the troop.
json troopPrefab()
{
  json rider = {{"$id", 1},
                {"sfs::NameComponent", {{"name", "Rider"}}},
                {"MountedOn", {{"$target", "2"}}},
                {"MemberOf", {{"$target", ""}, {"rank", 1}}}};
  json horse = {{"$id", 2}, {"sfs::NameComponent", {{"name", "Horse"}}}};
  json root = {{"sfs::NameComponent", {{"name", "Troop"}}},
               {"children", json::array({rider, horse})}};
  return {{"formatVersion", 2}, {"root", root}};
}

// A scene entry's component, by the entry's name.
const json* savedComponent(const json& saved,
                           const std::string& name,
                           const std::string& type)
{
  for (const json& entry : saved["entities"])
    if (entry.contains("sfs::NameComponent") &&
        entry["sfs::NameComponent"]["name"] == name)
      return entry.contains(type) ? &entry[type] : nullptr;

  return nullptr;
}

// A scene entry's "$sceneId" as a reference names it.
std::string sceneRef(const json& saved, const std::string& name)
{
  for (const json& entry : saved["entities"])
    if (entry.contains("sfs::NameComponent") &&
        entry["sfs::NameComponent"]["name"] == name &&
        entry.contains("$sceneId"))
      return "/" + std::to_string(entry["$sceneId"].get<uint32_t>());

  return "";
}

} // namespace

int main()
{
  registerRelations();

  TEST("a relationship should be saved on its source and load back")
  {
    World source;
    Entity team = source.named("Team");
    Entity captain = source.named("Captain");
    Entity guard = source.named("Guard");
    Entity horse = source.named("Horse");
    Entity rider = source.named("Rider");
    CHECK(guard.addRelation<MemberOf>(team, MemberOf{2, captain}));
    CHECK(rider.addRelation<MountedOn>(horse));

    const json saved = source.serializer().save(source.scene);

    // The source holds the target and its data; tags hold only the target.
    const std::string teamRef = sceneRef(saved, "Team");
    CHECK(!teamRef.empty());
    const json* memberOf = savedComponent(saved, "Guard", "MemberOf");
    CHECK(memberOf != nullptr);
    CHECK(*memberOf == json({{"$target", teamRef},
                             {"rank", 2},
                             {"recruiter", sceneRef(saved, "Captain")}}));
    CHECK(*savedComponent(saved, "Rider", "MountedOn") ==
          json({{"$target", sceneRef(saved, "Horse")}}));
    // Nothing of it on the target's side, and no scene id where none's named.
    CHECK(savedComponent(saved, "Team", "MemberOf") == nullptr);
    CHECK(sceneRef(saved, "Guard").empty());

    World target;
    CHECK(target.serializer().load(saved, target.scene));
    const Entity loadedGuard = target.find("Guard");
    CHECK(loadedGuard.target<MemberOf>() == EntityView(target.find("Team")));
    CHECK(loadedGuard.getComponent<const MemberOf>()->rank == 2);
    CHECK(loadedGuard.getComponent<const MemberOf>()->recruiter ==
          target.find("Captain"));
    CHECK(target.find("Rider").target<MountedOn>() ==
          EntityView(target.find("Horse")));
    CHECK(target.find("Horse").hasRelation<MountedOn>());
  }

  TEST("a hidden relationship should never be saved")
  {
    World w;
    Entity watcher = w.named("Watcher");
    Entity door = w.named("Door");
    CHECK(watcher.addRelation<Watching>(door));

    const json saved = w.serializer().save(w.scene);

    CHECK(savedComponent(saved, "Watcher", "Watching") == nullptr);
    CHECK(sceneRef(saved, "Door").empty()); // nothing saved names it

    // One in a file (from before it was hidden) is skipped, logged.
    LogLines log;
    World loaded;
    const json file = {
        {"formatVersion", 3},
        {"entities",
         json::array(
             {{{"$sceneId", 4}, {"sfs::NameComponent", {{"name", "Door"}}}},
              {{"sfs::NameComponent", {{"name", "Watcher"}}},
               {"Watching", {{"$target", "/4"}}}}})}};
    CHECK(loaded.serializer().load(file, loaded.scene));
    CHECK(!loaded.find("Watcher").getComponent<const Watching>());
    CHECK(!loaded.find("Watcher").hasComponent<UnresolvedComponents>());
    CHECK(log.count("runtime-only relationship") == 1u);
  }

  TEST("a relationship whose target is missing should be kept and saved back")
  {
    LogLines log;
    World w;
    const json entry = {{"sfs::NameComponent", {{"name", "Guard"}}},
                        {"MemberOf", {{"$target", "/99"}, {"rank", 3}}}};
    const json file = {
        {"formatVersion", 3}, {"entities", json::array({entry, entry})}};
    CHECK(w.serializer().load(file, w.scene));

    const Entity guard = w.find("Guard");
    CHECK(!guard.getComponent<const MemberOf>());
    const auto* unresolved = guard.getComponent<const UnresolvedComponents>();
    CHECK(unresolved != nullptr && unresolved->components.contains("MemberOf"));
    CHECK(log.count("no entity at '/99'") == 1u); // once, for both

    // Saved back as read, its fields filled in as a save writes them.
    const json saved = w.serializer().save(w.scene);
    CHECK(saved["entities"][0]["MemberOf"] ==
          json({{"$target", "/99"}, {"rank", 3}, {"recruiter", nullptr}}));

    // Set again, the kept one is dropped.
    Entity team = w.named("Team");
    CHECK(Entity(guard).addRelation<MemberOf>(team));
    const json resaved = w.serializer().save(w.scene);
    CHECK(resaved["entities"][0]["MemberOf"]["$target"] ==
          sceneRef(resaved, "Team"));
    CHECK(!guard.hasComponent<UnresolvedComponents>());
  }

  TEST("a one_to_one refusal at load should be logged and kept")
  {
    LogLines log;
    World w;
    const json file = {
        {"formatVersion", 3},
        {"entities",
         json::array(
             {{{"$sceneId", 5}, {"sfs::NameComponent", {{"name", "Horse"}}}},
              {{"sfs::NameComponent", {{"name", "First"}}},
               {"MountedOn", {{"$target", "/5"}}}},
              {{"sfs::NameComponent", {{"name", "Second"}}},
               {"MountedOn", {{"$target", "/5"}}}}})}};
    CHECK(w.serializer().load(file, w.scene));

    CHECK(w.find("First").target<MountedOn>() == EntityView(w.find("Horse")));
    CHECK(!w.find("Second").getComponent<const MountedOn>());
    CHECK(log.count("was refused") == 1u);

    const json saved = w.serializer().save(w.scene);
    CHECK(*savedComponent(saved, "Second", "MountedOn") ==
          json({{"$target", "/5"}}));
  }

  TEST("a prefab's relationships should relate each instance's own parts")
  {
    World w;
    w.prefabs["asset:troop"] = troopPrefab();
    const Entity first = w.serializer().instantiate("asset:troop", w.scene);
    const Entity second = w.serializer().instantiate("asset:troop", w.scene);

    for (const Entity& root : {first, second})
    {
      const Entity rider = SceneSerializer::entityAtPath(root, "1");
      CHECK(rider.target<MountedOn>() ==
            EntityView(SceneSerializer::entityAtPath(root, "2")));
      CHECK(rider.target<MemberOf>() == EntityView(root));
      CHECK(rider.getComponent<const MemberOf>()->rank == 1);
    }

    // Unchanged instances save as their prefab alone.
    const json saved = w.reload();
    CHECK(saved["entities"][0] == json({{"$prefab", "asset:troop"}}));
    CHECK(saved["entities"][1] == json({{"$prefab", "asset:troop"}}));

    for (const Entity& root : w.instances())
      CHECK(SceneSerializer::entityAtPath(root, "1").target<MountedOn>() ==
            EntityView(SceneSerializer::entityAtPath(root, "2")));
  }

  TEST("an instance's changed relationship should be saved as an override")
  {
    World w;
    w.prefabs["asset:troop"] = troopPrefab();
    const Entity first = w.serializer().instantiate("asset:troop", w.scene);
    const Entity second = w.serializer().instantiate("asset:troop", w.scene);
    Entity stable = w.named("Stable");

    // The first's rider joins its horse, with a new rank; the second's
    // dismounts, and its horse joins the stable outside the instance.
    Entity firstRider = SceneSerializer::entityAtPath(first, "1");
    CHECK(firstRider.addRelation<MemberOf>(
        SceneSerializer::entityAtPath(first, "2")));
    firstRider.getComponent<MemberOf>()->rank = 5;
    SceneSerializer::entityAtPath(second, "1").removeRelation<MountedOn>();
    CHECK(SceneSerializer::entityAtPath(second, "2")
              .addRelation<MemberOf>(stable));

    const json saved = w.reload();

    CHECK(saved["entities"][0]["$overrides"] ==
          json({{"1", {{"MemberOf", {{"$target", "2"}, {"rank", 5}}}}}}));
    const std::string stableRef = sceneRef(saved, "Stable");
    CHECK(!stableRef.empty());
    CHECK(saved["entities"][1]["$overrides"] ==
          json({{"1", {{"MountedOn", nullptr}}},
                {"2",
                 {{"MemberOf",
                   {{"$target", stableRef},
                    {"rank", 0},
                    {"recruiter", nullptr}}}}}}));

    const std::vector<Entity> roots = w.instances();
    CHECK(roots.size() == 2u);
    const Entity rider = SceneSerializer::entityAtPath(roots[0], "1");
    CHECK(rider.target<MemberOf>() ==
          EntityView(SceneSerializer::entityAtPath(roots[0], "2")));
    CHECK(rider.getComponent<const MemberOf>()->rank == 5);
    CHECK(rider.target<MountedOn>() ==
          EntityView(SceneSerializer::entityAtPath(roots[0], "2")));
    CHECK(!SceneSerializer::entityAtPath(roots[1], "1")
               .getComponent<const MountedOn>());
    CHECK(SceneSerializer::entityAtPath(roots[1], "2").target<MemberOf>() ==
          EntityView(w.find("Stable")));
  }

  TEST("a prefab should save its relationships as paths, none outside it")
  {
    LogLines log;
    World w;
    Entity troop = w.named("Troop");
    Entity rider = w.named("Rider", troop);
    Entity horse = w.named("Horse", troop);
    Entity camp = w.named("Camp");
    CHECK(rider.addRelation<MountedOn>(horse));
    CHECK(horse.addRelation<MemberOf>(camp));

    const json saved = w.serializer().savePrefab(troop);
    const json& children = saved["root"]["children"];
    const std::string horseId = std::to_string(children[1]["$id"].get<int>());
    CHECK(children[0]["MountedOn"] == json({{"$target", horseId}}));
    CHECK(children[1]["MemberOf"]["$target"].is_null());
    CHECK(log.count("outside the prefab") == 1u);

    // Its instances relate their own parts; the null one is kept.
    w.prefabs["asset:saved"] = saved;
    const Entity root = w.serializer().instantiate("asset:saved", w.scene);
    const Entity copyRider = SceneSerializer::entityAtPath(
        root, std::to_string(children[0]["$id"].get<int>()));
    const Entity copyHorse = SceneSerializer::entityAtPath(root, horseId);
    CHECK(copyRider.target<MountedOn>() == EntityView(copyHorse));
    CHECK(!copyHorse.getComponent<const MemberOf>());
    CHECK(log.count("has no target") == 1u);
    CHECK(!w.serializer().instanceEntry(root).contains("$overrides"));
  }

  TEST("a copy's relationships should name the copies inside it")
  {
    LogLines log;
    World w;
    Entity team = w.named("Team");
    Entity troop = w.named("Troop");
    Entity rider = w.named("Rider", troop);
    Entity horse = w.named("Horse", troop);
    CHECK(rider.addRelation<MountedOn>(horse));
    CHECK(rider.addRelation<MemberOf>(team, MemberOf{4, horse}));

    const json copied = w.serializer().saveEntity(troop);
    CHECK(copied["children"][0]["MountedOn"] == json({{"$target", "#2"}}));
    CHECK(copied["children"][0]["MemberOf"]["recruiter"] == "#2");
    CHECK(!copied["children"][0]["MemberOf"]["$target"]
               .get<std::string>()
               .starts_with('#'));

    const Entity copy = w.serializer().loadEntity(copied, w.scene);
    std::vector<Entity> parts;

    for (const Entity& part : hierarchy::childrenOf(copy))
      parts.push_back(part);

    CHECK(parts.size() == 2u);
    CHECK(parts[0].target<MountedOn>() == EntityView(parts[1]));
    CHECK(parts[0].target<MemberOf>() == EntityView(team)); // the original
    CHECK(parts[0].getComponent<const MemberOf>()->recruiter == parts[1]);
    CHECK(rider.target<MountedOn>() == EntityView(horse)); // unchanged

    // A copied rider alone would share the original's horse: refused, and
    // dropped rather than kept.
    const Entity alone =
        w.serializer().loadEntity(w.serializer().saveEntity(rider), w.scene);
    CHECK(!alone.getComponent<const MountedOn>());
    CHECK(alone.target<MemberOf>() == EntityView(team));
    CHECK(!alone.hasComponent<UnresolvedComponents>());
    CHECK(log.count("the copy has none") == 1u);
  }

  TEST("a duplicated one_to_one source should leave the original's target")
  {
    World w;
    Entity horse = w.named("Horse");
    Entity rider = w.named("Rider");
    CHECK(rider.addRelation<MountedOn>(horse));

    const Entity copy =
        w.serializer().loadEntity(w.serializer().saveEntity(rider), w.scene);
    CHECK(!copy.getComponent<const MountedOn>());

    // Saved and loaded again, only the original rides the horse.
    const json saved = w.reload();
    std::size_t mounted = 0;

    for (const json& entry : saved["entities"])
      mounted += entry.contains("MountedOn") ? 1u : 0u;

    CHECK(mounted == 1u);
    const Entity original = w.find("Rider"); // the first, as saved
    CHECK(original.target<MountedOn>() == EntityView(w.find("Horse")));
    CHECK(w.find("Horse").relation<MountedOn>() == EntityView(original));
  }

  TEST("a nested prefab's relationships should be rebased to its instance")
  {
    World w;
    w.prefabs["asset:troop"] = troopPrefab();
    // An army: a troop ($id 3) whose rider joins the army's banner ($id 4),
    // and the banner a member of the troop's horse.
    json troop = {
        {"$id", 3},
        {"$prefab", "asset:troop"},
        {"$overrides", {{"1", {{"MemberOf", {{"$target", "../4"}}}}}}}};
    json banner = {{"$id", 4},
                   {"sfs::NameComponent", {{"name", "Banner"}}},
                   {"MemberOf", {{"$target", "3/2"}, {"rank", 7}}}};
    w.prefabs["asset:army"] = {{"formatVersion", 2},
                               {"root",
                                {{"sfs::NameComponent", {{"name", "Army"}}},
                                 {"children", json::array({troop, banner})}}}};

    w.serializer().instantiate("asset:army", w.scene);
    w.serializer().instantiate("asset:army", w.scene);
    const json saved = w.reload();
    CHECK(saved["entities"][0] == json({{"$prefab", "asset:army"}}));

    for (const Entity& root : w.instances())
    {
      if (root.getComponent<const PrefabInstanceComponent>()->prefab !=
          "asset:army")
        continue;

      const Entity rider = SceneSerializer::entityAtPath(root, "3/1");
      const Entity horse = SceneSerializer::entityAtPath(root, "3/2");
      const Entity flag = SceneSerializer::entityAtPath(root, "4");
      CHECK(rider.target<MountedOn>() == EntityView(horse));
      CHECK(rider.target<MemberOf>() == EntityView(flag));
      CHECK(rider.getComponent<const MemberOf>()->rank == 1);
      CHECK(flag.target<MemberOf>() == EntityView(horse));
      CHECK(flag.getComponent<const MemberOf>()->rank == 7);
    }

    // Saved as a prefab, the nested entry names the outer one's from its own
    // root, and the outer content the nested one's from the prefab's.
    const json prefab = w.serializer().savePrefab(w.instances()[0]);
    const json& children = prefab["root"]["children"];
    CHECK(children.size() == 2u);
    CHECK(children[0]["$overrides"]["1"]["MemberOf"]["$target"] == "../4");
    CHECK(children[1]["MemberOf"]["$target"] == "3/2");
  }

  TEST("a snapshot should restore relationships exactly")
  {
    World w;
    w.prefabs["asset:troop"] = troopPrefab();
    Entity team = w.named("Team");
    Entity guard = w.named("Guard");
    const Entity troop = w.serializer().instantiate("asset:troop", w.scene);
    CHECK(guard.addRelation<MemberOf>(team, MemberOf{1, guard}));
    CHECK(
        SceneSerializer::entityAtPath(troop, "2").addRelation<MemberOf>(guard));

    const json snapshot = w.reload();
    const json again = w.serializer().save(w.scene);
    CHECK(again == snapshot);

    const Entity loadedGuard = w.find("Guard");
    CHECK(loadedGuard.target<MemberOf>() == EntityView(w.find("Team")));
    CHECK(loadedGuard.getComponent<const MemberOf>()->recruiter == loadedGuard);
    CHECK(SceneSerializer::entityAtPath(w.instances()[0], "2")
              .target<MemberOf>() == EntityView(loadedGuard));
  }

  return testing::report("relationSerializationTests");
}
