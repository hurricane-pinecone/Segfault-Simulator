#include "../../testHarness.h"
#include "engine/runtime/game/gameManifest.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

using namespace sfs;
namespace fs = std::filesystem;

int main()
{
  const fs::path folder = fs::temp_directory_path() / "sfsGameManifestTests";
  fs::remove_all(folder);
  fs::create_directories(folder);

  TEST("a game should have vsync on and no frame cap unless it says")
  {
    std::ofstream(folder / GameManifest::FILE_NAME)
        << R"({"formatVersion": 1, "name": "Old", "startScene": "a.scene"})";
    const std::optional<GameManifest> manifest = GameManifest::read(folder);
    CHECK(manifest.has_value());
    CHECK(manifest && manifest->vsync);
    CHECK(manifest && manifest->maxFrameRate == 0.0);
    CHECK(manifest && !manifest->development); // shipped: no dev keys
  }

  TEST("a development build should say so, and a release one not at all")
  {
    GameManifest written;
    written.name = "Game";
    written.startScene = "scenes/main.scene";
    CHECK(written.write(folder));
    {
      // Closed before the next write: Windows can't replace an open file.
      std::ifstream plain(folder / GameManifest::FILE_NAME);
      const std::string text((std::istreambuf_iterator<char>(plain)),
                             std::istreambuf_iterator<char>());
      CHECK(text.find("development") == std::string::npos);
    }

    written.development = true;
    CHECK(written.write(folder));
    const std::optional<GameManifest> read = GameManifest::read(folder);
    CHECK(read && read->development);
  }

  TEST("vsync and the frame cap should be written and read back")
  {
    GameManifest written;
    written.name = "Game";
    written.startScene = "scenes/main.scene";
    written.vsync = false;
    written.maxFrameRate = 144.0;
    CHECK(written.write(folder));
    const std::optional<GameManifest> read = GameManifest::read(folder);
    CHECK(read.has_value());
    CHECK(read && !read->vsync);
    CHECK(read && read->maxFrameRate == 144.0);
  }

  TEST("a value of the wrong type should be read as missing, not stop the "
       "game")
  {
    std::ofstream(folder / GameManifest::FILE_NAME)
        << R"({"formatVersion": "1", "name": 3, "startScene": "a.scene",
              "windowWidth": "wide", "vsync": 1, "maxFrameRate": -5})";
    const std::optional<GameManifest> manifest = GameManifest::read(folder);
    CHECK(manifest.has_value());
    CHECK(manifest && manifest->name.empty());
    CHECK(manifest && manifest->windowWidth == GameManifest().windowWidth);
    CHECK(manifest && manifest->vsync);
    CHECK(manifest && manifest->maxFrameRate == 0.0);
  }

  TEST("a project should start in the scene its project file names")
  {
    std::ofstream(folder / GameManifest::PROJECT_FILE_NAME)
        << R"({"formatVersion": 1, "name": "Game",
              "startScene": "scenes/main.scene"})";
    CHECK(GameManifest::projectStartScene(folder) ==
          fs::path("scenes/main.scene"));

    std::ofstream(folder / GameManifest::PROJECT_FILE_NAME)
        << R"({"formatVersion": 1, "startScene": 7})";
    CHECK(GameManifest::projectStartScene(folder).empty());

    fs::remove(folder / GameManifest::PROJECT_FILE_NAME);
    CHECK(GameManifest::projectStartScene(folder).empty());
  }

  TEST("a render scale should be written only when it isn't 1, read back, "
       "and taken from a project file (1 when it names none)")
  {
    GameManifest written;
    written.name = "Game";
    written.startScene = "scenes/main.scene";
    CHECK(written.write(folder));
    {
      std::ifstream plain(folder / GameManifest::FILE_NAME);
      const std::string text((std::istreambuf_iterator<char>(plain)),
                             std::istreambuf_iterator<char>());
      CHECK(text.find("renderScale") == std::string::npos);
    }

    written.renderScale = 0.75f;
    CHECK(written.write(folder));
    const std::optional<GameManifest> read = GameManifest::read(folder);
    CHECK(read && read->renderScale == 0.75f);

    std::ofstream(folder / GameManifest::PROJECT_FILE_NAME)
        << R"({"formatVersion": 1, "startScene": "a.scene",
              "renderScale": 0.5})";
    CHECK(GameManifest::projectRenderScale(folder) == 0.5f);
    std::ofstream(folder / GameManifest::PROJECT_FILE_NAME)
        << R"({"formatVersion": 1, "startScene": "a.scene"})";
    CHECK(GameManifest::projectRenderScale(folder) == 1.0f);
  }

  fs::remove_all(folder);
  return testing::report("gameManifestTests");
}
