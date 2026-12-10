#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace sfs
{

/**
 * Describes an exported game: `game.json`, next to the game's executable (the
 * engine's player). The editor writes it on export; the player reads it to know
 * what to load. Paths are relative to the game's folder. A project's folder,
 * played as it's being made, has none: the player starts it in the scene its
 * project file names (projectStartScene()).
 */
struct GameManifest
{
  /**
   * The scene a project starts in: the `startScene` its project file
   * (PROJECT_FILE_NAME) names, as the editor sets it.
   * @param folder the project's folder
   * @return the scene, relative to the folder; empty (logged) if the folder
   *         has no project file that can be read or it names none
   */
  static std::filesystem::path
  projectStartScene(const std::filesystem::path& folder);

  /**
   * Reads `folder/game.json`.
   * @param folder the game's folder
   * @return the manifest; nothing (logged) if it's missing or invalid
   */
  static std::optional<GameManifest> read(const std::filesystem::path& folder);

  /**
   * Writes `folder/game.json`.
   * @param folder the game's folder
   * @return false (logged) if it couldn't be written
   */
  bool write(const std::filesystem::path& folder) const;

  /** The manifest's file name in the game's folder. */
  static constexpr const char* FILE_NAME = "game.json";
  /** The newest file format this engine reads and writes. */
  static constexpr int FORMAT_VERSION = 1;
  /** A project's file in its folder (the editor's project). */
  static constexpr const char* PROJECT_FILE_NAME = "project.sfsproj";

  /**
   * The render backend it prefers ("webgpu", or one the player adds; see
   * RenderBackends); empty: the player's first. Another is tried if it can't
   * start.
   */
  std::string backend;
  /**
   * A development build ("development"): its debug features work (see
   * debugFeatures.h), the development keys and the console among them. Off for
   * a game to ship.
   */
  bool development = false;
  /**
   * At most this many frames a second ("maxFrameRate"); 0: no cap beyond
   * vsync's.
   */
  double maxFrameRate = 0.0;
  /** The game module library. */
  std::filesystem::path module;
  /** The module's registration name. */
  std::string moduleName;
  /** The game's name: its window's title. */
  std::string name;
  /** The scene the game starts in. */
  std::filesystem::path startScene;
  /**
   * Wait for the display before showing a frame ("vsync"): no tearing, and no
   * faster than the screen shows. On unless the game turns it off.
   */
  bool vsync = true;
  /** The window's height, in points. */
  int windowHeight = 900;
  /** The window's width, in points. */
  int windowWidth = 1600;
};

} // namespace sfs
