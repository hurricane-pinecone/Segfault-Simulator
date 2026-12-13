#include "engine/runtime/facilities/saves.h"

#include "engine/core/logger/logger.h"
#include "engine/runtime/saves/saveStore.h"

#include <atomic>
#include <filesystem>
#include <string_view>

namespace sfs::facility
{

bool Saves::available() const { return !detail::saveFolder().empty(); }

bool Saves::exists(std::string_view name) const
{
  return ready() && detail::saveExists(name);
}

std::filesystem::path Saves::folder() const { return detail::saveFolder(); }

Saves Saves::in() { return Saves(); }

bool Saves::remove(std::string_view name) const
{
  return ready() && detail::removeSave(name);
}

bool Saves::ready() const
{
  if (available())
    return true;

  static std::atomic<bool> warned{false};

  if (!warned.exchange(true))
    LOG_WARN("saves(): this game has no folder for its saves (a tool or "
             "test), so nothing is saved or loaded");

  return false;
}

} // namespace sfs::facility
