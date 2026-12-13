#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace sfs
{

/**
 * The folder every Segfault Simulator program keeps its user files under, as
 * SDL_GetPrefPath's organisation: %APPDATA%\SegfaultSimulator\ on Windows,
 * ~/.local/share/SegfaultSimulator/ on Linux.
 */
inline constexpr const char* USER_FILES_ORGANIZATION = "SegfaultSimulator";

/**
 * A program's own folder for its user files (its log, its saves, its
 * settings), named after it under the organisation's folder and made if it
 * isn't there: %APPDATA%\SegfaultSimulator\<name>\ on Windows,
 * ~/.local/share/SegfaultSimulator/<name>/ on Linux. A program's own install
 * folder may not be writable (Program Files, a Steam library), this one is.
 * @param name the program's name (a game's, "SfsEditor"); characters a folder
 *        can't have are replaced (userFolderName())
 * @return the folder, or an empty path when the platform gives none (logged)
 */
std::filesystem::path userFolder(std::string_view name);

/**
 * A program's name made fit to be a folder's on every platform: letters,
 * digits, spaces, '-', '_' and '.' kept, anything else '_', and no trailing
 * space or dot (Windows drops them).
 * @param name the program's name
 * @return the folder's name, or "Game" when nothing is left
 */
std::string userFolderName(std::string_view name);

} // namespace sfs
