#include "../../testHarness.h"
#include "Door.h"
#include "engine/core/reflection/reflection.h"
#include "engine/runtime/facilities/saves.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/userFolder.h"
#include "engine/runtime/saves/saveStore.h"
#include "registerValueTypes.h"
#include "rigComponent.h"
#include "Spawner.h"

#include <glm/glm/ext/vector_float3.hpp>
#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

// Reflected structs kept as saves (facility::Saves), in a folder of the
// test's own.
using namespace sfs;
using sfs::testing3d::LogLines;

namespace
{

/** A type nothing reflects. */
struct Unreflected
{
  int value = 0;
};

/** A test's own empty folder, under the system's temporary one. */
std::filesystem::path freshFolder()
{
  std::error_code error;
  const std::filesystem::path folder =
      std::filesystem::temp_directory_path(error) / "sfsSavesTests";
  std::filesystem::remove_all(folder, error);
  return folder;
}

/** A save file's contents. */
nlohmann::json fileOf(const std::filesystem::path& folder,
                      const std::string& name)
{
  std::ifstream in(folder / (name + ".json"));
  return nlohmann::json::parse(in);
}

} // namespace

int main()
{
  tests::registerValueTypes(reflect::types());
  const std::filesystem::path folder = freshFolder();
  const facility::Saves saves = facility::Saves::in();

  TEST("with no folder, nothing should be saved or loaded, warned once")
  {
    LogLines log;
    Game::setSaveFolder({});
    tests::Wave wave;
    CHECK(!saves.available());
    CHECK(!saves.save("wave", wave));
    CHECK(!saves.load("wave", wave));
    CHECK(!saves.exists("wave"));
    CHECK(log.count("has no folder for its saves") == 1u);
  }

  Game::setSaveFolder(folder);

  TEST("a struct should save and load back field for field")
  {
    tests::Wave wave;
    wave.name = "First";
    wave.delay = 2.5f;
    wave.points = {glm::vec3(1.0f, 2.0f, 3.0f), glm::vec3(-4.0f)};
    wave.gate = tests::Swing::Sliding;
    wave.exits = {tests::Swing::Inward, tests::Swing::Sliding};
    CHECK(saves.available());
    CHECK(saves.folder() == folder);
    CHECK(saves.save("wave", wave));
    CHECK(saves.exists("wave"));

    tests::Wave loaded;
    CHECK(saves.load("wave", loaded));
    CHECK(loaded.name == "First");
    CHECK(loaded.delay == 2.5f);
    CHECK(loaded.points.size() == 2u);
    CHECK(loaded.points[1] == glm::vec3(-4.0f));
    CHECK(loaded.gate == tests::Swing::Sliding);
    CHECK(loaded.exits == wave.exits);
  }

  TEST("a component with a list of structs should save and load")
  {
    tests::Spawner spawner;
    spawner.waves.resize(2);
    spawner.waves[1].name = "Second";
    spawner.order = {tests::Swing::Outward, tests::Swing::Inward};
    CHECK(saves.save("spawner", spawner));

    tests::Spawner loaded;
    CHECK(saves.load("spawner", loaded));
    CHECK(loaded.waves.size() == 2u);
    CHECK(loaded.waves[1].name == "Second");
    CHECK(loaded.order == spawner.order);
  }

  TEST("the file should name its type and format, the data the fields")
  {
    const nlohmann::json file = fileOf(folder, "wave");
    CHECK(file["formatVersion"] == 1);
    CHECK(file["type"] == "tests::Wave");
    CHECK(file["data"]["name"] == "First");
    CHECK(!std::filesystem::exists(folder / "wave.json.tmp"));
  }

  TEST("a save missing a field should keep that field's value")
  {
    std::ofstream(folder / "old.json")
        << R"({"formatVersion": 1, "type": "tests::Wave", "data": {"delay": 9}})";
    tests::Wave loaded;
    loaded.name = "Kept";
    CHECK(saves.load("old", loaded));
    CHECK(loaded.delay == 9.0f);
    CHECK(loaded.name == "Kept");
  }

  TEST("saving again should replace the save")
  {
    tests::Wave wave;
    wave.delay = 7.0f;
    CHECK(saves.save("wave", wave));
    tests::Wave loaded;
    CHECK(saves.load("wave", loaded));
    CHECK(loaded.delay == 7.0f);
  }

  TEST("no save of a name should load nothing, without a word")
  {
    LogLines log;
    tests::Wave loaded;
    loaded.delay = 3.0f;
    CHECK(!saves.load("none", loaded));
    CHECK(loaded.delay == 3.0f);
    CHECK(log.count("") == 0u);
  }

  TEST("a save of another type should not load, logged")
  {
    LogLines log;
    tests::Spawner spawner;
    CHECK(!saves.load("wave", spawner));
    CHECK(log.count("holds a tests::Wave, not a tests::Spawner") == 1u);
  }

  TEST("a broken save should not load, logged, its values kept")
  {
    LogLines log;
    std::ofstream(folder / "broken.json") << "{ not json";
    tests::Wave loaded;
    loaded.delay = 4.0f;
    CHECK(!saves.load("broken", loaded));
    CHECK(loaded.delay == 4.0f);
    CHECK(log.count("Couldn't read the save") == 1u);
  }

  TEST("a name that could leave the folder should be refused, logged")
  {
    LogLines log;
    tests::Wave wave;
    CHECK(!saves.save("../escape", wave));
    CHECK(!saves.save(".hidden", wave));
    CHECK(!saves.save("", wave));
    CHECK(!saves.save(std::string(65, 'a'), wave));
    CHECK(!std::filesystem::exists(folder.parent_path() / "escape.json"));
    CHECK(log.count("isn't a save name") == 4u);
    CHECK(detail::validSaveName("slot-1_v2.backup"));
  }

  TEST("a type nothing reflects should not save, logged once")
  {
    LogLines log;
    Unreflected data;
    CHECK(!saves.save("unreflected", data));
    CHECK(!saves.load("unreflected", data));
    CHECK(log.count("mark") == 1u);
    CHECK(log.count("Unreflected") == 1u);
  }

  TEST("a removed save should be gone")
  {
    CHECK(saves.remove("spawner"));
    CHECK(!saves.exists("spawner"));
    CHECK(!saves.remove("spawner"));
  }

  TEST("a type should be found by its name in its namespace")
  {
    const reflect::TypeInfo* hinge =
        detail::reflectedType(detail::componentTypeKey<tests::Door::Hinge>());
    CHECK(hinge != nullptr);
    CHECK(hinge && hinge->key == "tests::Door::Hinge");
    CHECK(detail::reflectedType(detail::componentTypeKey<Unreflected>()) ==
          nullptr);
  }

  TEST("a program's name should make a folder name any platform takes")
  {
    CHECK(userFolderName("My Game: Deluxe") == "My Game_ Deluxe");
    CHECK(userFolderName("Trailing. ") == "Trailing");
    CHECK(userFolderName("..") == "Game");
    CHECK(userFolderName("") == "Game");
  }

  Game::setSaveFolder({});
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  return testing::report("savesTests");
}
