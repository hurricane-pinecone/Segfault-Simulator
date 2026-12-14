#include "engine/runtime/saves/saveStore.h"

#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/util/typeKey.h"
#include "engine/runtime/game/userFolder.h"
#include "engine/runtime/serialization/sceneSerializer.h"

#include <nlohmann/json.hpp>

#include <cctype>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>

namespace sfs::detail
{

namespace
{
constexpr int SAVE_FORMAT_VERSION = 1;
constexpr std::size_t MAX_NAME = 64;

std::mutex& folderMutex()
{
  static std::mutex mutex;
  return mutex;
}

std::filesystem::path& folderSlot()
{
  static std::filesystem::path folder;
  return folder;
}

// The save's file, or empty (logged) when there's no folder or the name
// isn't one the store takes.
std::filesystem::path fileOf(std::string_view name)
{
  if (!validSaveName(name))
  {
    LOG_ERROR("\"" + std::string(name) +
              "\" isn't a save name: use 1 to 64 letters, digits, '-', '_' "
              "and '.', not starting with '.'");
    return {};
  }

  const std::filesystem::path folder = saveFolder();

  if (folder.empty())
    return {};

  return folder / (std::string(name) + ".json");
}
} // namespace

const reflect::TypeInfo* reflectedType(std::string_view typeKey)
{
  const std::string readable = readableTypeName(typeKey);
  std::string_view name = readable;

  while (true)
  {
    if (const reflect::TypeInfo* type = reflect::types().find(name))
      return type;

    const std::size_t scope = name.find("::");

    if (scope == std::string_view::npos)
      return nullptr;

    name.remove_prefix(scope + 2);
  }
}

bool readSave(std::string_view name,
              const reflect::TypeInfo& type,
              void* object)
{
  const std::filesystem::path file = fileOf(name);
  std::error_code error;

  if (file.empty() || !std::filesystem::exists(file, error))
    return false;

  try
  {
    std::ifstream in(file);
    const nlohmann::json save = nlohmann::json::parse(in);
    const auto kind = save.find("type");
    const auto data = save.find("data");

    if (kind == save.end() || data == save.end() || !data->is_object())
    {
      LOG_ERROR("The save " + file.string() +
                " isn't one: it has no \"type\" and \"data\"");
      return false;
    }

    if (kind->get<std::string>() != type.name)
    {
      LOG_ERROR("The save " + file.string() + " holds a " +
                kind->get<std::string>() + ", not a " + type.name);
      return false;
    }

    const SceneSerializer serializer(reflect::types(), nullptr);
    serializer.loadObject(type, object, *data);
    return true;
  }
  catch (const std::exception& e)
  {
    LOG_ERROR("Couldn't read the save " + file.string() + ": " + e.what());
    return false;
  }
}

bool removeSave(std::string_view name)
{
  const std::filesystem::path file = fileOf(name);
  std::error_code error;

  if (file.empty() || !std::filesystem::remove(file, error))
    return false;

  keepUserFiles();
  return true;
}

bool saveExists(std::string_view name)
{
  const std::filesystem::path file = fileOf(name);
  std::error_code error;
  return !file.empty() && std::filesystem::exists(file, error);
}

std::filesystem::path saveFolder()
{
  const std::lock_guard lock(folderMutex());
  return folderSlot();
}

void setSaveFolder(const std::filesystem::path& folder)
{
  const std::lock_guard lock(folderMutex());
  folderSlot() = folder;
}

bool validSaveName(std::string_view name)
{
  if (name.empty() || name.size() > MAX_NAME || name.front() == '.')
    return false;

  for (const char c : name)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' &&
        c != '.')
      return false;

  return true;
}

bool writeSave(std::string_view name,
               const reflect::TypeInfo& type,
               const void* object)
{
  const std::filesystem::path file = fileOf(name);

  if (file.empty())
    return false;

  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);

  if (error)
  {
    LOG_ERROR("Couldn't make the saves folder " + file.parent_path().string() +
              ": " + error.message());
    return false;
  }

  // saveObject() only reads the object, through a type-erased pointer.
  const SceneSerializer serializer(reflect::types(), nullptr);
  const nlohmann::json save = {
      {"formatVersion", SAVE_FORMAT_VERSION},
      {"type", type.name},
      {"data", serializer.saveObject(type, const_cast<void*>(object))},
  };

  std::filesystem::path written = file;
  written += ".tmp";

  if (!SceneSerializer::writeJsonFile(save, written))
  {
    LOG_ERROR("Couldn't write the save " + written.string());
    std::filesystem::remove(written, error);
    return false;
  }

  std::filesystem::rename(written, file, error);

  if (error)
  {
    LOG_ERROR("Couldn't put the save " + file.string() +
              " in place: " + error.message());
    std::filesystem::remove(written, error);
    return false;
  }

  keepUserFiles();
  return true;
}

} // namespace sfs::detail
