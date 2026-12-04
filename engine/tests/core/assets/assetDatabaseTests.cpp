#include "../../testHarness.h"
#include "engine/core/assets/assetDatabase.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

using namespace sfs;
namespace fs = std::filesystem;

namespace
{
// A fresh, empty folder that removes itself.
struct TempFolder
{
  fs::path path;
  explicit TempFolder(const char* name) : path(fs::temp_directory_path() / name)
  {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempFolder() { fs::remove_all(path); }
};

void touch(const fs::path& file, const char* text = "x")
{
  fs::create_directories(file.parent_path());
  std::ofstream(file) << text;
}
} // namespace

int main()
{
  TEST("ids should round-trip through text and be random")
  {
    const AssetId id = AssetId::generate();
    CHECK(id.valid());
    CHECK(id.toString().size() == 32u);
    CHECK(AssetId::parse(id.toString()) == id);
    CHECK(AssetId::generate() != id);
    CHECK(!AssetId::parse("not an id").has_value());
    CHECK(!AssetId::parse("0123456789abcdef0123456789abcdeg").has_value());
  }

  TEST("kinds should come from extensions, ignoring case")
  {
    CHECK(assetKindOf("a/tree.PNG") == AssetKind::Texture);
    CHECK(assetKindOf("door.glb") == AssetKind::Model);
    CHECK(assetKindOf("ui.ttf") == AssetKind::Font);
    CHECK(assetKindOf("hit.wav") == AssetKind::Audio);
    CHECK(assetKindOf("atlas.json") == AssetKind::Data);
    CHECK(assetKindOf("Realistic.style") == AssetKind::VisualStyle);
    CHECK(std::string(assetKindName(AssetKind::VisualStyle)) == "Visual Style");
    CHECK(assetKindOf("notes.xyz") == AssetKind::Other);
  }

  TEST("a scan should give every file a .meta with an id that lasts")
  {
    TempFolder root("sfs_assets_scan");
    touch(root.path / "tree.png");
    touch(root.path / "models/door.glb");
    touch(root.path / ".hidden/skip.png");

    AssetDatabase database(root.path);
    CHECK(database.records().size() == 2u);
    CHECK(fs::exists(root.path / "tree.png.meta"));
    const AssetRecord* door = database.findByPath("models/door.glb");
    CHECK(door && door->kind == AssetKind::Model);
    CHECK(database.folders() == std::vector<fs::path>{"models"});
    const AssetId doorId = door->id;

    AssetDatabase reopened(root.path);
    CHECK(reopened.findByPath("models/door.glb")->id == doorId);
    CHECK(reopened.find(doorId)->path == fs::path("models/door.glb"));
    CHECK(!reopened.refresh()); // nothing changed
  }

  TEST("a project catalogue should cover only its assets/ and prefabs/ folders")
  {
    TempFolder root("sfs_assets_project");
    touch(root.path / "assets/models/door.glb");
    touch(root.path / "prefabs/Fence.prefab");
    touch(root.path / "scripts/Spin.cpp");
    touch(root.path / "scenes/level1.scene");

    AssetDatabase database(root.path,
                           AssetDatabase::Mode::ReadWrite,
                           AssetDatabase::projectFolders());
    CHECK(database.records().size() == 2u);
    CHECK(database.findByPath("assets/models/door.glb") != nullptr);
    const AssetRecord* fence = database.findByPath("prefabs/Fence.prefab");
    CHECK(fence && fence->kind == AssetKind::Prefab);
    CHECK(!fs::exists(root.path / "scripts/Spin.cpp.meta")); // not catalogued
    CHECK(database.folders() ==
          (std::vector<fs::path>{"assets", "assets/models", "prefabs"}));

    // A missing folder is skipped; a shipped game reads it the same way.
    fs::remove_all(root.path / "prefabs");
    AssetDatabase shipped(root.path,
                          AssetDatabase::Mode::ReadOnly,
                          AssetDatabase::projectFolders());
    CHECK(shipped.records().size() == 1u);
    CHECK(shipped.folders() ==
          (std::vector<fs::path>{"assets", "assets/models"}));
  }

  TEST("edits should leave the catalogue just as a fresh scan finds it")
  {
    TempFolder root("sfs_assets_inplace");
    TempFolder outside("sfs_assets_inplace_outside");
    touch(outside.path / "rock.png");
    touch(root.path / "assets/props/crate.png");
    touch(root.path / "assets/props/barrel.png");
    touch(root.path / "assets/old/junk.png");
    touch(root.path / "prefabs/Fence.prefab");
    AssetDatabase database(root.path,
                           AssetDatabase::Mode::ReadWrite,
                           AssetDatabase::projectFolders());
    const uint64_t version = database.version();

    CHECK(database.move(database.findByPath("assets/props/crate.png")->id,
                        "assets/world/deep/box.png"));
    CHECK(database.moveFolder("assets/props", "assets/world/props"));
    CHECK(database.remove(database.findByPath("prefabs/Fence.prefab")->id));
    CHECK(database.removeFolder("assets/old"));
    CHECK(database.createFolder("assets/sounds/ui"));
    const std::optional<AssetId> rock =
        database.import(outside.path / "rock.png", "assets/world");
    CHECK(rock.has_value());
    CHECK(database.version() > version);

    AssetDatabase fresh(root.path,
                        AssetDatabase::Mode::ReadOnly,
                        AssetDatabase::projectFolders());
    CHECK(database.folders() == fresh.folders());
    CHECK(database.records().size() == fresh.records().size());

    for (std::size_t i = 0;
         i < std::min(database.records().size(), fresh.records().size());
         ++i)
    {
      CHECK(database.records()[i].path == fresh.records()[i].path);
      CHECK(database.records()[i].id == fresh.records()[i].id);
      CHECK(database.records()[i].kind == fresh.records()[i].kind);
    }

    CHECK(rock && fresh.find(*rock) != nullptr);
    CHECK(!database.refresh()); // nothing for a rescan to find
  }

  TEST("moving, renaming and moving folders should keep ids")
  {
    TempFolder root("sfs_assets_move");
    touch(root.path / "props/crate.png");
    touch(root.path / "props/barrel.png");
    AssetDatabase database(root.path);
    const AssetId crate = database.findByPath("props/crate.png")->id;
    const AssetId barrel = database.findByPath("props/barrel.png")->id;

    CHECK(database.move(crate, "props/box.png"));
    CHECK(database.find(crate)->path == fs::path("props/box.png"));
    CHECK(fs::exists(root.path / "props/box.png.meta"));
    CHECK(!fs::exists(root.path / "props/crate.png.meta"));
    CHECK(!database.move(crate, "props/barrel.png")); // taken

    CHECK(database.moveFolder("props", "world/props"));
    CHECK(database.find(crate)->path == fs::path("world/props/box.png"));
    CHECK(database.find(barrel)->path == fs::path("world/props/barrel.png"));
    CHECK(!database.moveFolder("world", "world/inner"));     // into itself
    CHECK(AssetDatabase(root.path).find(barrel) != nullptr); // on disk too
  }

  TEST("a copied file and .meta should get an id of its own")
  {
    TempFolder root("sfs_assets_copy");
    touch(root.path / "a.png");
    AssetDatabase database(root.path);
    const AssetId original = database.findByPath("a.png")->id;
    fs::copy_file(root.path / "a.png", root.path / "b.png");
    fs::copy_file(root.path / "a.png.meta", root.path / "b.png.meta");

    CHECK(database.refresh());
    CHECK(database.findByPath("a.png")->id == original); // first path keeps it
    CHECK(database.findByPath("b.png")->id != original);
    CHECK(database.findByPath("b.png")->id.valid());
  }

  TEST("a copy sorting before the original should not take its id")
  {
    TempFolder root("sfs_assets_copy_first");
    touch(root.path / "a.png");
    AssetDatabase database(root.path);
    const AssetId original = database.findByPath("a.png")->id;
    // "a - Copy.png" sorts before "a.png" (' ' < '.').
    fs::copy_file(root.path / "a.png", root.path / "a - Copy.png");
    fs::copy_file(root.path / "a.png.meta", root.path / "a - Copy.png.meta");

    CHECK(database.refresh());
    CHECK(database.findByPath("a.png")->id == original);
    CHECK(database.findByPath("a - Copy.png")->id != original);
    CHECK(database.findByPath("a - Copy.png")->id.valid());
    CHECK(database.find(original)->path == fs::path("a.png"));
    // And on disk: a fresh catalogue agrees.
    CHECK(AssetDatabase(root.path).findByPath("a.png")->id == original);
  }

  TEST("a corrupt .meta should be left alone, its file listed without an id")
  {
    TempFolder root("sfs_assets_corrupt");
    touch(root.path / "tree.png");
    touch(root.path / "rock.png");
    AssetDatabase(root.path); // writes both .meta files
    const std::string corrupt = "<<<<<<< HEAD\n{\"id\": \"0123\"}\n=======\n";
    touch(root.path / "tree.png.meta", corrupt.c_str());
    touch(root.path / "rock.png.meta", ""); // empty: an old crash's

    AssetDatabase database(root.path);
    const AssetRecord* tree = database.findByPath("tree.png");
    CHECK(tree != nullptr);
    CHECK(tree && !tree->id.valid());
    std::ifstream in(root.path / "tree.png.meta");
    const std::string kept{
        std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    CHECK(kept == corrupt); // not overwritten
    // An empty one had nothing to keep: a new id.
    CHECK(database.findByPath("rock.png")->id.valid());
  }

  TEST("delete, new folder and import should update the catalogue and disk")
  {
    TempFolder root("sfs_assets_edit");
    TempFolder outside("sfs_assets_outside");
    touch(outside.path / "tree.png");
    touch(root.path / "tree.png");
    AssetDatabase database(root.path);

    const std::optional<AssetId> copy =
        database.import(outside.path / "tree.png", "");
    CHECK(copy.has_value());
    CHECK(database.find(*copy)->path ==
          fs::path("tree 2.png")); // name was taken
    CHECK(database.createFolder("sounds"));
    CHECK(database.folders() == std::vector<fs::path>{"sounds"});

    CHECK(database.remove(*copy));
    CHECK(database.find(*copy) == nullptr);
    CHECK(!fs::exists(root.path / "tree 2.png.meta"));
    CHECK(database.removeFolder("sounds"));
    CHECK(database.folders().empty());
  }

  TEST("import settings should be saved in the .meta")
  {
    TempFolder root("sfs_assets_settings");
    touch(root.path / "grass.png");
    AssetDatabase database(root.path);
    const AssetId id = database.findByPath("grass.png")->id;
    CHECK(database.setSettings(id, {{"filter", "nearest"}}));
    CHECK(AssetDatabase(root.path).find(id)->settings["filter"] == "nearest");
  }

  TEST("a read-only database should never write")
  {
    TempFolder root("sfs_assets_readonly");
    touch(root.path / "tree.png");
    AssetDatabase database(root.path, AssetDatabase::Mode::ReadOnly);
    CHECK(!fs::exists(root.path / "tree.png.meta"));
    CHECK(database.records().size() == 1u);
    CHECK(!database.records()[0]
               .id.valid()); // listed, but has no id without a .meta
    CHECK(!database.createFolder("x"));
    CHECK(!fs::exists(root.path / "x"));
  }

  TEST("a file changed in place should be reported once, not as a change")
  {
    TempFolder root("sfs_assets_modified");
    touch(root.path / "models/door.glb");
    touch(root.path / "items/Key.asset");
    touch(root.path / "prefabs/Gate.prefab");
    touch(root.path / "tree.png");
    AssetDatabase database(root.path);
    const uint64_t version = database.version();
    CHECK(database.takeModified().empty());

    // Each file moved a minute on, as an outside program's save would.
    const auto later = [&](const char* file)
    {
      const fs::path path = root.path / file;
      fs::last_write_time(
          path, fs::last_write_time(path) + std::chrono::minutes(1));
      return database.findByPath(file)->id;
    };
    const std::vector<AssetId> changed = {later("models/door.glb"),
                                          later("items/Key.asset"),
                                          later("prefabs/Gate.prefab")};

    CHECK(!database.refresh()); // the catalogue lists the same files
    CHECK(database.version() == version);
    std::vector<AssetId> modified = database.takeModified();
    CHECK(modified.size() == 3u);

    for (const AssetId& id : changed)
      CHECK(std::find(modified.begin(), modified.end(), id) != modified.end());

    CHECK(database.takeModified().empty()); // taken
    CHECK(!database.refresh());
    CHECK(database.takeModified().empty()); // the new times are kept

    // A file written here and noted isn't reported.
    const AssetId gate = later("prefabs/Gate.prefab");
    database.noteWritten(gate);
    CHECK(!database.refresh());
    CHECK(database.takeModified().empty());

    // Changed again before being taken: once.
    later("tree.png");
    CHECK(!database.refresh());
    later("tree.png");
    CHECK(!database.refresh());
    CHECK(database.takeModified().size() == 1u);
  }

  TEST("a file changed while the catalogue changes should still be reported")
  {
    TempFolder root("sfs_assets_modified_moved");
    touch(root.path / "a.png");
    AssetDatabase database(root.path);
    const AssetId a = database.findByPath("a.png")->id;
    fs::last_write_time(
        root.path / "a.png",
        fs::last_write_time(root.path / "a.png") + std::chrono::minutes(1));
    touch(root.path / "b.png");

    CHECK(database.refresh()); // b.png is new
    CHECK(database.takeModified() == std::vector<AssetId>{a});
  }

  return testing::report("assetDatabaseTests");
}
