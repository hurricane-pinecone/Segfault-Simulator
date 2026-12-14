#include "engine/runtime/game/userFolder.h"

#include "engine/core/logger/logger.h"

#include <SDL_error.h>
#include <SDL_filesystem.h>
#include <SDL_stdinc.h>

#include <cctype>
#include <string>

#ifdef __EMSCRIPTEN__
  #include <emscripten.h>
#endif

namespace sfs
{

std::filesystem::path userFolder(std::string_view name)
{
  const std::string folder = userFolderName(name);
  char* pref = SDL_GetPrefPath(USER_FILES_ORGANIZATION, folder.c_str());

  if (!pref)
  {
    LOG_WARN("No folder for " + folder + "'s user files: " + SDL_GetError());
    return {};
  }

  // SDL's paths are UTF-8.
  const std::string text(pref);
  SDL_free(pref);
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

void keepUserFiles()
{
#ifdef __EMSCRIPTEN__
  // The browser's file system belongs to the page's main thread.
  MAIN_THREAD_ASYNC_EM_ASM({
    FS.syncfs(
        false, function(error) {
          if (error)
            console.warn("The game's files couldn't be kept in the browser: " +
                         error);
        });
  });
#endif
}

std::string userFolderName(std::string_view name)
{
  std::string folder;
  folder.reserve(name.size());

  for (const char c : name)
  {
    const bool kept = std::isalnum(static_cast<unsigned char>(c)) || c == ' ' ||
                      c == '-' || c == '_' || c == '.';
    folder += kept ? c : '_';
  }

  // Windows drops these from a folder's name.
  while (!folder.empty() && (folder.back() == ' ' || folder.back() == '.'))
    folder.pop_back();

  return folder.empty() ? std::string("Game") : folder;
}

} // namespace sfs
