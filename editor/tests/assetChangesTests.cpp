#include "../../engine/tests/testHarness.h"
#include "assets/assetChanges.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/assets/assetId.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace
{
// A project with one file of each kind the editor takes changes to, and one
// it doesn't, catalogued; removed when done.
struct Project
{
  fs::path root = fs::temp_directory_path() / "sfs-asset-changes-test";

  Project()
  {
    fs::remove_all(root);

    for (const char* file : {"assets/models/door.glb",
                             "assets/items/Key.asset",
                             "prefabs/Gate.prefab",
                             "assets/textures/wood.png"})
    {
      fs::create_directories((root / file).parent_path());
      std::ofstream(root / file) << "x";
    }
  }

  ~Project() { fs::remove_all(root); }

  // The file changed by another program: its time a minute on.
  void touch(const char* file) const
  {
    fs::last_write_time(
        root / file,
        fs::last_write_time(root / file) + std::chrono::minutes(1));
  }
};

// What the handlers were handed.
struct Heard
{
  std::vector<std::vector<sfs::AssetId>> models;
  std::vector<sfs::AssetId> scriptableObjects;
  std::vector<sfs::AssetId> prefabs;

  AssetChangeHandlers handlers()
  {
    return {[this](const std::vector<sfs::AssetId>& changed)
            { models.push_back(changed); },
            [this](const sfs::AssetId& asset)
            { scriptableObjects.push_back(asset); },
            [this](const sfs::AssetId& prefab) { prefabs.push_back(prefab); }};
  }
};
} // namespace

int main()
{
  TEST("files touched outside the editor should reach their kind's handler")
  {
    const Project project;
    sfs::AssetDatabase database(project.root,
                                sfs::AssetDatabase::Mode::ReadWrite,
                                sfs::AssetDatabase::projectFolders());
    const sfs::AssetId door = database.findByPath("assets/models/door.glb")->id;
    const sfs::AssetId key = database.findByPath("assets/items/Key.asset")->id;
    const sfs::AssetId gate = database.findByPath("prefabs/Gate.prefab")->id;

    project.touch("assets/models/door.glb");
    project.touch("assets/items/Key.asset");
    project.touch("prefabs/Gate.prefab");
    project.touch("assets/textures/wood.png");
    CHECK(!database.refresh());

    AssetChanges changes;
    changes.add(database.takeModified());
    Heard heard;
    changes.takeIn(database, false, false, heard.handlers());

    CHECK(heard.models == std::vector<std::vector<sfs::AssetId>>{{door}});
    CHECK(heard.scriptableObjects == std::vector<sfs::AssetId>{key});
    CHECK(heard.prefabs == std::vector<sfs::AssetId>{gate});
    CHECK(changes.empty()); // the texture has no handler: dropped
  }

  TEST("nothing should be taken in during Play, and all of it after Stop")
  {
    const Project project;
    sfs::AssetDatabase database(project.root,
                                sfs::AssetDatabase::Mode::ReadWrite,
                                sfs::AssetDatabase::projectFolders());
    AssetChanges changes;
    Heard heard;

    project.touch("assets/models/door.glb");
    project.touch("prefabs/Gate.prefab");
    CHECK(!database.refresh());
    changes.add(database.takeModified());
    changes.takeIn(database, true, false, heard.handlers());
    CHECK(heard.models.empty() && heard.prefabs.empty());
    CHECK(!changes.empty());

    // Changed again while playing: still once each.
    project.touch("prefabs/Gate.prefab");
    CHECK(!database.refresh());
    changes.add(database.takeModified());
    changes.takeIn(database, true, false, heard.handlers());
    CHECK(heard.prefabs.empty());

    changes.takeIn(database, false, false, heard.handlers());
    CHECK(heard.models.size() == 1u);
    CHECK(heard.prefabs.size() == 1u);
    CHECK(changes.empty());
  }

  TEST("models should wait for the game module; the rest shouldn't")
  {
    const Project project;
    sfs::AssetDatabase database(project.root,
                                sfs::AssetDatabase::Mode::ReadWrite,
                                sfs::AssetDatabase::projectFolders());
    AssetChanges changes;
    Heard heard;

    project.touch("assets/models/door.glb");
    project.touch("assets/items/Key.asset");
    CHECK(!database.refresh());
    changes.add(database.takeModified());
    changes.takeIn(database, false, true, heard.handlers());
    CHECK(heard.models.empty());
    CHECK(heard.scriptableObjects.size() == 1u);
    CHECK(!changes.empty());

    changes.takeIn(database, false, false, heard.handlers());
    CHECK(heard.models.size() == 1u);
    CHECK(heard.scriptableObjects.size() == 1u);
    CHECK(changes.empty());
  }

  TEST("a file changed, then deleted before it's taken in, should be dropped")
  {
    const Project project;
    sfs::AssetDatabase database(project.root,
                                sfs::AssetDatabase::Mode::ReadWrite,
                                sfs::AssetDatabase::projectFolders());
    AssetChanges changes;
    Heard heard;

    project.touch("prefabs/Gate.prefab");
    CHECK(!database.refresh());
    changes.add(database.takeModified());
    fs::remove(project.root / "prefabs/Gate.prefab");
    CHECK(database.refresh());
    changes.takeIn(database, false, false, heard.handlers());
    CHECK(heard.prefabs.empty());
    CHECK(changes.empty());
  }

  return testing::report("assetChangesTests");
}
