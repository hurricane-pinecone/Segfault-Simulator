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
   * The share of the window's resolution a project's 3D scene is drawn at:
   * the `renderScale` its project file names (1 when it names none), which
   * an export and a web build carry into game.json.
   * @param folder the project's folder
   * @return the scale
   */
  static float projectRenderScale(const std::filesystem::path& folder);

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
  /**
   * The share of the window's resolution the 3D scene is drawn at, each way
   * ("renderScale"; the UI at the window's own): below 1 draws fewer pixels,
   * stretched to fill it, for a high-resolution screen or a browser. 1 unless
   * the game says. A settings menu changes it with
   * graphics().setRenderScale().
   */
  float renderScale = 1.0f;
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
