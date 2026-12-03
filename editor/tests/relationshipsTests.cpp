#include "../../engine/tests/runtime/rendering/mockRenderer.h"
#include "../../engine/tests/testHarness.h"
#include "editorContext.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ecs/relations.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/sceneManager/sceneManager.h"
#include "engine/runtime/serialization/sceneSerializer.h"
#include "history/editorHistory.h"
#include "partsTestSupport.h"
#include "scene/deletion.h"
#include "scene/editorScene.h"
#include "scene/entityLabel.h"
#include "scene/prefabs.h"
#include "scene/references.h"
#include "scene/sceneDocument.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// The editor's side of relationships (docs/editor: Relationships): setting,
// retargeting and removing one as undo steps, what a target slot refuses,
// Targeted by, a delete that takes delete-policy sources with it, copies, and
// prefab rebuilds keeping relationships onto an instance.

using namespace partsTests;

namespace
{

// A rider on a mount: one each way.
struct [[sfs::relationship(one_to_one)]] MountedOn
{
};

// A team member and their rank.
struct [[sfs::relationship]] MemberOf
{
  int rank = 0;
};

// What a turret fired goes with it.
struct [[sfs::relationship(on_delete_target = delete)]] FiredBy
{
};

// What a spawner made goes with it.
struct [[sfs::relationship(on_delete_target = delete)]] SpawnedBy
{
};

// A guard's post, with where it stands and the route it walks.
struct [[sfs::relationship]] GuardOf
{
  Entity stand;
  std::vector<Entity> route;
};

constexpr const char* RIG_ID = "c123456789abcdef0123456789abcdef";
const std::string kRig = std::string("asset:") + RIG_ID;

const sfs::reflect::TypeInfo& typeOf(const char* name)
{
  return *sfs::reflect::types().find(name);
}

// The editor's side of one scene: its document, history and context.
struct Editor
{
  explicit Editor(const fs::path& project)
      : database(project,
                 sfs::AssetDatabase::Mode::ReadOnly,
                 sfs::AssetDatabase::projectFolders())
  {
    store.setDatabase(&database);
    manager.setSceneBackends(&backends);
    scene = manager.createScene<EditorScene>();
    document = std::make_unique<SceneDocument>(*scene);
    history = std::make_unique<EditorHistory>(context);
    context.scene = scene;
    context.render = &scene->renderSystem();
    context.document = document.get();
    context.history = history.get();
    document->restore(json{{"formatVersion", 3}, {"entities", json::array()}});
  }

  sfs::AssetDatabase database;
  sfs::AssetStore store;
  sfs::testing3d::MockRenderer renderer;
  sfs::SceneBackends backends{.assetStore = store, .renderer = &renderer};
  sfs::SceneManager manager;
  EditorScene* scene = nullptr;
  std::unique_ptr<SceneDocument> document;
  std::unique_ptr<EditorHistory> history;
  EditorContext context;

  Entity make(const std::string& name, const Entity& parent = {})
  {
    Entity entity = scene->createEmpty(name);

    if (parent.isValid())
      sfs::hierarchy::setParent(entity, parent);

    scene->flushEntities();
    return entity;
  }

  Entity place(const std::string& prefab)
  {
    const Entity root = scene->serializer().instantiate(prefab, *scene, {});
    scene->flushEntities();
    return root;
  }

  // The entity named `name` now (undo remakes the scene's entities).
  Entity find(const std::string& name)
  {
    for (const Entity& entity : scene->entities())
      if (entityLabel(entity) == name)
        return entity;

    return {};
  }

  // The name of `name`'s target of a relationship type, or "" for none.
  std::string targetOf(const std::string& name, const char* type)
  {
    const Entity source = find(name);
    const Entity target =
        source.isValid()
            ? scene->getEntity(typeOf(type).relationOps.target(source))
            : Entity();
    return target.isValid() ? entityLabel(target) : std::string();
  }
};

// Register the relationship types with the process's types, as sfs-codegen
// would.
void registerRelations()
{
  if (sfs::reflect::types().find("MountedOn"))
    return;

  sfs::reflect::types().add(sfs::reflect::componentType<MountedOn>(
      "MountedOn", "Mounted On", "tests"));
  sfs::reflect::types().add(
      sfs::reflect::componentType<FiredBy>("FiredBy", "Fired By", "tests"));
  sfs::reflect::types().add(sfs::reflect::componentType<SpawnedBy>(
      "SpawnedBy", "Spawned By", "tests"));

  sfs::reflect::TypeInfo guard =
      sfs::reflect::componentType<GuardOf>("GuardOf", "Guard Of", "tests");
  sfs::reflect::FieldInfo stand;
  stand.name = "stand";
  stand.displayName = "Stand";
  stand.kind = sfs::reflect::FieldKind::Entity;
  stand.address = [](void* object) -> void*
  { return &static_cast<GuardOf*>(object)->stand; };
  guard.fields.push_back(std::move(stand));
  sfs::reflect::FieldInfo route;
  route.name = "route";
  route.displayName = "Route";
  route.kind = sfs::reflect::FieldKind::EntityList;
  route.address = [](void* object) -> void*
  { return &static_cast<GuardOf*>(object)->route; };
  guard.fields.push_back(std::move(route));
  sfs::reflect::types().add(std::move(guard));

  sfs::reflect::TypeInfo member =
      sfs::reflect::componentType<MemberOf>("MemberOf", "Member Of", "tests");
  sfs::reflect::FieldInfo rank;
  rank.name = "rank";
  rank.displayName = "Rank";
  rank.kind = sfs::reflect::FieldKind::Int;
  rank.address = [](void* object) -> void*
  { return &static_cast<MemberOf*>(object)->rank; };
  member.fields.push_back(std::move(rank));
  sfs::reflect::types().add(std::move(member));
}

fs::path writeProject()
{
  const fs::path project = fs::temp_directory_path() / "sfs-relations-test";
  fs::remove_all(project);
  writeFile(project / "prefabs" / "Rig.prefab",
            rigPrefab({{"arm", "1"}, {"blades", {"2", "3"}}}));
  writeMeta(project / "prefabs" / "Rig.prefab", RIG_ID);
  return project;
}

} // namespace

int main()
{
  registerParts();
  registerRelations();
  const fs::path project = writeProject();
  const sfs::reflect::RelationOps& mounted = typeOf("MountedOn").relationOps;
  const sfs::reflect::RelationOps& member = typeOf("MemberOf").relationOps;
  const sfs::reflect::RelationOps& fired = typeOf("FiredBy").relationOps;

  TEST("relationship types should be listed under Relationships, not as tags "
       "or components to add")
  {
    CHECK(typeOf("MountedOn").relation && !typeOf("MountedOn").tag);
    CHECK(typeOf("MountedOn").component.add == nullptr);
    CHECK(typeOf("MemberOf").relation && typeOf("MemberOf").fields.size() == 1);
    CHECK(typeOf("FiredBy").relationOps.onDeleteTarget ==
          sfs::OnDeleteTarget::Delete);
  }

  TEST("adding, retargeting and removing a relationship should each be one "
       "undo step, its data kept")
  {
    Editor editor(project);
    const Entity rider = editor.make("Rider");
    const Entity red = editor.make("Red");
    const Entity blue = editor.make("Blue");

    editor.history->change([&] { member.relate(rider, red); });
    editor.history->change([&] { rider.getComponent<MemberOf>()->rank = 3; });
    editor.history->change([&] { member.relate(rider, blue); });
    CHECK(editor.targetOf("Rider", "MemberOf") == "Blue");
    CHECK(rider.getComponent<const MemberOf>()->rank == 3);

    editor.history->change([&] { member.unrelate(rider); });
    CHECK(editor.targetOf("Rider", "MemberOf").empty());

    editor.history->undo();
    CHECK(editor.targetOf("Rider", "MemberOf") == "Blue");
    const Entity again = editor.find("Rider");
    CHECK(again.isValid() && again.getComponent<const MemberOf>() &&
          again.getComponent<const MemberOf>()->rank == 3);

    editor.history->undo();
    CHECK(editor.targetOf("Rider", "MemberOf") == "Red");

    editor.history->redo();
    editor.history->redo();
    CHECK(editor.targetOf("Rider", "MemberOf").empty());
  }

  TEST("a target slot should refuse a gone entity, another scene's, itself, "
       "outside a prefab and a one_to_one target another source has")
  {
    Editor editor(project);
    Editor other(project);
    const Entity rider = editor.make("Rider");
    const Entity second = editor.make("Rider 2");
    const Entity mount = editor.make("Mount");
    const Entity elsewhere = other.make("Elsewhere");
    const std::vector<Entity> one{rider};
    const std::vector<Entity> both{rider, second};
    const sfs::reflect::TypeInfo* mountedOn = &typeOf("MountedOn");
    const sfs::reflect::TypeInfo* memberOf = &typeOf("MemberOf");

    CHECK(references::refusal(*editor.scene, one, mount, false, mountedOn)
              .empty());
    CHECK(references::refusal(*editor.scene, one, rider, false, mountedOn) ==
          "An entity can't be its own Mounted On");
    CHECK(references::refusal(*editor.scene, one, rider, false).empty());
    CHECK(references::refusal(*editor.scene, one, elsewhere, false) ==
          "That entity is in another scene");
    CHECK(references::refusal(*editor.scene, one, Entity(), false) ==
          "That entity is gone");
    CHECK(references::refusal(*editor.scene, both, mount, false, mountedOn) ==
          "Mount can have one Mounted On: set it on one entity at a time");
    CHECK(references::refusal(*editor.scene, both, mount, false, memberOf)
              .empty());

    mounted.relate(second, mount);
    CHECK(references::refusal(*editor.scene, one, mount, false, mountedOn) ==
          "Mount already has a Mounted On from Rider 2");
    // Its own source again is no refusal.
    CHECK(
        references::refusal(
            *editor.scene, std::vector<Entity>{second}, mount, false, mountedOn)
            .empty());

    // A prefab's content names only its own entities.
    const Entity stray = editor.make("Stray");
    CHECK(references::refusal(*editor.scene, one, stray, true, mountedOn) ==
          "A prefab can only name its own entities");
  }

  TEST("Targeted by should list each source of each relationship type, in id "
       "order")
  {
    Editor editor(project);
    const Entity team = editor.make("Team");
    const Entity guard3 = editor.make("Guard 3");
    const Entity guard7 = editor.make("Guard 7");
    const Entity rider = editor.make("Rider");
    member.relate(guard7, team);
    member.relate(guard3, team);
    mounted.relate(rider, team);

    std::vector<sfs::EntityView> sources;
    CHECK(member.targeted(team) && mounted.targeted(team) &&
          !fired.targeted(team));
    member.sources(team, sources);
    CHECK(sources == std::vector<sfs::EntityView>({guard3, guard7}));
    mounted.sources(team, sources);
    CHECK(sources == std::vector<sfs::EntityView>({rider}));
  }

  TEST("deleting a target should name the delete-policy sources it takes, and "
       "delete them with it as one undo step")
  {
    Editor editor(project);
    const Entity turret = editor.make("Turret");
    const Entity barrel = editor.make("Barrel", turret);
    const Entity shell1 = editor.make("Shell 1");
    const Entity shell2 = editor.make("Shell 2");
    const Entity spark = editor.make("Spark");
    const Entity inside = editor.make("Inside", turret);
    const Entity team = editor.make("Team");
    fired.relate(shell1, turret);
    fired.relate(shell2, barrel);
    fired.relate(spark, shell1);  // through the first shell
    fired.relate(inside, turret); // in the branch: no extra
    member.relate(turret, team);  // remove policy, and the other way
    // A delete-policy type whose target stays isn't one it goes through.
    sfs::reflect::types().find("SpawnedBy")->relationOps.relate(shell1, team);

    const deletion::Cascade cascade =
        deletion::cascadeOf(*editor.scene, std::vector<Entity>{turret});
    CHECK(cascade.also.size() == 3);
    CHECK(cascade.through == std::vector<std::string>({"Fired By"}));
    CHECK(deletion::confirmation(std::vector<Entity>{turret}, cascade) ==
          "Deleting Turret also deletes 3 entities that depend on it (Fired "
          "By)");
    // Deleting the team takes the shell it spawned, and what that fired.
    const deletion::Cascade teamCascade =
        deletion::cascadeOf(*editor.scene, std::vector<Entity>{team});
    CHECK(teamCascade.also == std::vector<Entity>({shell1, spark}));
    CHECK(teamCascade.through ==
          std::vector<std::string>({"Fired By", "Spawned By"}));

    editor.context.selection = shell1;
    deletion::destroy(editor.context, std::vector<Entity>{turret});
    CHECK(!turret.isValid() && !barrel.isValid() && !shell1.isValid() &&
          !shell2.isValid() && !spark.isValid() && !inside.isValid());
    CHECK(team.isValid() && !member.targeted(team));
    CHECK(!editor.context.selection.isValid());

    editor.history->undo();
    CHECK(editor.find("Turret").isValid() && editor.find("Spark").isValid() &&
          editor.find("Shell 2").isValid());
    CHECK(editor.targetOf("Shell 2", "FiredBy") == "Barrel");
    CHECK(editor.targetOf("Spark", "FiredBy") == "Shell 1");
    CHECK(editor.targetOf("Turret", "MemberOf") == "Team");
  }

  TEST("a copied branch's relationships inside it should point at the copies, "
       "and those out of it at the originals")
  {
    Editor editor(project);
    const Entity rig = editor.make("Rig");
    const Entity rider = editor.make("Rider", rig);
    const Entity seat = editor.make("Seat", rig);
    const Entity team = editor.make("Team");
    mounted.relate(rider, seat);
    member.relate(rig, team);
    rig.getComponent<MemberOf>()->rank = 2;

    const sfs::SceneSerializer serializer = editor.scene->serializer();
    const Entity copy =
        serializer.loadEntity(serializer.saveEntity(rig), *editor.scene, {});
    editor.scene->flushEntities();

    const Entity copiedRider = childNamed(copy, "Rider");
    const Entity copiedSeat = childNamed(copy, "Seat");
    CHECK(copy.isValid() && copiedRider.isValid() && copiedSeat.isValid());
    CHECK(mounted.target(copiedRider) == copiedSeat);
    CHECK(mounted.target(rider) == seat);
    CHECK(member.target(copy) == team);
    CHECK(copy.getComponent<const MemberOf>() &&
          copy.getComponent<const MemberOf>()->rank == 2);
  }

  TEST("rebuilding an instance should keep the relationships other entities "
       "have onto it, with their data, and not delete their sources")
  {
    Editor editor(project);
    const Entity rig = editor.place(kRig);
    const Entity guard = editor.make("Guard");
    const Entity shell = editor.make("Shell");
    member.relate(guard, childNamed(rig, "Arm"));
    guard.getComponent<MemberOf>()->rank = 4;
    fired.relate(shell, childNamed(rig, "Blade-1"));
    rig.getComponent<sfs::NameComponent>()->name = "Renamed";
    editor.scene->flushEntities();

    prefabs::revertField(editor.context, rig, "NameComponent", "name");
    const Entity again = editor.find("Rig");
    CHECK(again.isValid() && again != rig);
    CHECK(shell.isValid());
    CHECK(member.target(guard) == childNamed(again, "Arm"));
    CHECK(guard.getComponent<const MemberOf>() &&
          guard.getComponent<const MemberOf>()->rank == 4);
    CHECK(fired.target(shell) == childNamed(again, "Blade-1"));
  }

  TEST("a prefab instance that's a delete-policy source should go whole with "
       "its target, counted and undone as one step")
  {
    Editor editor(project);
    const Entity turret = editor.make("Turret");
    const Entity rig = editor.place(kRig);
    fired.relate(rig, turret);

    const deletion::Cascade cascade =
        deletion::cascadeOf(*editor.scene, std::vector<Entity>{turret});
    CHECK(cascade.also.size() == 4); // the rig, its arm and two blades
    CHECK(cascade.through == std::vector<std::string>({"Fired By"}));

    deletion::destroy(editor.context, std::vector<Entity>{turret});
    CHECK(!turret.isValid() && !rig.isValid());
    CHECK(!editor.find("Arm").isValid() && !editor.find("Blade-1").isValid());

    editor.history->undo();
    const Entity again = editor.find("Rig");
    CHECK(again.isValid() && childNamed(again, "Arm").isValid() &&
          childNamed(again, "Blade-2").isValid());
    CHECK(editor.targetOf("Rig", "FiredBy") == "Turret");
  }

  TEST("rebuilding an instance should keep the entity fields of a "
       "relationship's data onto it, inside and outside the instance")
  {
    Editor editor(project);
    const Entity rig = editor.place(kRig);
    const Entity guard = editor.make("Guard");
    const Entity lamp = editor.make("Lamp");
    const sfs::reflect::RelationOps& guardOf = typeOf("GuardOf").relationOps;
    guardOf.relate(guard, childNamed(rig, "Arm"));
    auto* post = guard.getComponent<GuardOf>();
    post->stand = lamp;
    post->route = {lamp, childNamed(rig, "Blade-2")};
    rig.getComponent<sfs::NameComponent>()->name = "Renamed";
    editor.scene->flushEntities();

    prefabs::revertField(editor.context, rig, "NameComponent", "name");
    const Entity again = editor.find("Rig");
    const auto* kept = guard.getComponent<const GuardOf>();
    CHECK(again.isValid() && again != rig);
    CHECK(guardOf.target(guard) == childNamed(again, "Arm"));
    CHECK(kept && kept->stand == lamp);
    CHECK(kept && kept->route == std::vector<Entity>(
                                     {lamp, childNamed(again, "Blade-2")}));
  }

  TEST("several selected should take a target relative to each one's own "
       "instance, as an entity field does")
  {
    Editor editor(project);
    const Entity first = editor.place(kRig);
    const Entity second = editor.place(kRig);
    const Entity team = editor.make("Team");
    const Entity arm = childNamed(first, "Arm");

    CHECK(references::copied(arm, first, second, false) ==
          childNamed(second, "Arm"));
    CHECK(references::copied(team, first, second, false) == team);
    CHECK(
        references::comparableTarget(first, arm, false) ==
        references::comparableTarget(second, childNamed(second, "Arm"), false));
    CHECK(references::comparableTarget(first, Entity(), false).is_null());
  }

  fs::remove_all(project);
  return testing::report("relationshipsTests");
}
