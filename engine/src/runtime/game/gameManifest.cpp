#include "engine/runtime/game/gameManifest.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/jsonValue.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <string>

namespace sfs
{

float GameManifest::projectRenderScale(const std::filesystem::path& folder)
{
  const std::optional<nlohmann::json> json =
      SceneSerializer::readJsonFile(folder / PROJECT_FILE_NAME);

  return json && json->is_object() ? jsonValueOr(*json, "renderScale", 1.0f)
                                   : 1.0f;
}

std::filesystem::path
GameManifest::projectStartScene(const std::filesystem::path& folder)
{
  const std::filesystem::path file = folder / PROJECT_FILE_NAME;
  const std::optional<nlohmann::json> json =
      SceneSerializer::readJsonFile(file);

  if (!json || !json->is_object())
  {
    LOG_ERROR("No project file can be read at " + file.string());
    return {};
  }

  const std::string scene = jsonValueOr(*json, "startScene", std::string());

  if (scene.empty())
    LOG_ERROR(file.string() + " names no start scene");

  return scene;
}

std::optional<GameManifest>
GameManifest::read(const std::filesystem::path& folder)
{
  const std::filesystem::path file = folder / FILE_NAME;
  const std::optional<nlohmann::json> json =
      SceneSerializer::readJsonFile(file);

  if (!json || !json->is_object())
  {
    LOG_ERROR("No game description at " + file.string());
    return std::nullopt;
  }

  if (jsonValueOr(*json, "formatVersion", 0) > FORMAT_VERSION)
  {
    LOG_ERROR(file.string() + " was written by a newer engine");
    return std::nullopt;
  }

  GameManifest manifest;
  manifest.name = jsonValueOr(*json, "name", std::string());
  manifest.moduleName = jsonValueOr(*json, "moduleName", std::string());
  manifest.module = jsonValueOr(*json, "module", std::string());
  manifest.startScene = jsonValueOr(*json, "startScene", std::string());
  manifest.windowWidth =
      jsonValueOr(*json, "windowWidth", manifest.windowWidth);
  manifest.windowHeight =
      jsonValueOr(*json, "windowHeight", manifest.windowHeight);
  manifest.backend = jsonValueOr(*json, "backend", std::string());
  manifest.vsync = jsonValueOr(*json, "vsync", manifest.vsync);
  manifest.renderScale =
      jsonValueOr(*json, "renderScale", manifest.renderScale);
  manifest.development =
      jsonValueOr(*json, "development", manifest.development);
  manifest.maxFrameRate =
      std::max(jsonValueOr(*json, "maxFrameRate", manifest.maxFrameRate), 0.0);

  if (manifest.startScene.empty())
  {
    LOG_ERROR(file.string() + " names no start scene");
    return std::nullopt;
  }

  return manifest;
}

bool GameManifest::write(const std::filesystem::path& folder) const
{
  // Forward slashes, so a manifest reads the same on every platform.
  nlohmann::json json = {{"formatVersion", FORMAT_VERSION},
                         {"name", name},
                         {"moduleName", moduleName},
                         {"module", module.generic_string()},
                         {"startScene", startScene.generic_string()},
                         {"windowWidth", windowWidth},
                         {"windowHeight", windowHeight},
                         {"vsync", vsync}};

  if (!backend.empty())
    json["backend"] = backend;

  if (maxFrameRate > 0.0)
    json["maxFrameRate"] = maxFrameRate;

  if (renderScale != 1.0f)
    json["renderScale"] = renderScale;

  if (development)
    json["development"] = true;

  return SceneSerializer::writeJsonFile(json, folder / FILE_NAME);
}

} // namespace sfs
