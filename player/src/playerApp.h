#pragma once

#include "engine/core/logger/logger.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/gameManifest.h"
#include "engine/runtime/game/runOptions.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/scripting/moduleHost.h"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/**
 * Plays a game: loads its module and start scene into the engine's standard
 * scene, starts its scripts and runs it, as the editor's Play does, without
 * the editor. An exported game's are named by the game.json beside the
 * executable; the command line can play any game folder (a project's, read-
 * only) with a module built elsewhere, from any scene, and run it headless,
 * deterministic, limited, traced (RunOptions, docs/runtime/headless).
 */
class PlayerApp : public sfs::Game
{
public:
  ~PlayerApp() override;

  /**
   * Tells the player why the game can't go on (there's no console to read): a
   * message box naming the log, unless an automated run turned dialogs off,
   * and the game ends. Only the first failure is shown, and its code kept.
   * @param message what happened, for the player
   * @param exitCode what the process ends with (see sfs::exitCodes)
   */
  void fail(const std::string& message, int exitCode);

  /**
   * Reads the command line and the game's folder's game.json (the
   * executable's folder unless `--game` names one; a game folder with none,
   * a project's, is played from what the command line names, in its project
   * file's start scene unless `--scene` names another), and opens the log.
   * @param arguments the command line's arguments (see play())
   * @return false (logged and told, see fail()) if the game can't run
   */
  bool load(const std::vector<std::string>& arguments);

  /** @return the game's manifest, as load() read it */
  inline const sfs::GameManifest& manifest() const { return m_manifest; }

  /**
   * Loads, starts and runs the game, as main() does. What stops it from
   * starting is told to the player (see fail()).
   * @param arguments the command line's arguments, the program's name left
   *        out (sfs::RunOptions)
   * @return the process's exit code (see sfs::exitCodes)
   */
  int play(const std::vector<std::string>& arguments);

protected:
  inline std::filesystem::path gameFolder() const override { return m_folder; }
  std::unique_ptr<sfs::IRenderBackend> makeRenderBackend() override;
  inline void onDestroy() override {}
  inline void onFatalError(const std::string& message) override
  {
    fail(message, sfs::exitCodes::CRASHED);
  }
  void onLoadScene(const std::filesystem::path& scene) override;
  void onSetup() override;

private:
  // The log file, written on a thread of its own: a line logged is only
  // queued, so no game frame waits on the disk (or on another thread's
  // write). Written out at least every second and soon after a warning; an
  // error waits till it's on disk (what comes before a crash).
  struct LogFile
  {
    // Queued; `soon`: flushed as soon as it's written.
    void push(std::string line, bool soon);
    void start();
    // Everything written, the thread ended.
    void stop();
    // Everything queued so far written and flushed (waits).
    void sync();

    // Lines written and flushed.
    uint64_t done = 0;
    bool flushWanted = false;
    std::mutex mutex;
    std::ofstream out;
    // Lines queued.
    uint64_t pushed = 0;
    std::vector<std::string> queued;
    bool stopping = false;
    std::condition_variable wake;
    std::thread writer;
    std::condition_variable written;
  };

  // A Windows game has no console of its own; started from a terminal, its
  // log goes there as well.
  static void attachParentConsole();
  // The game's usual log file, in its folder for its user files
  // (userFolder()), the previous run's moved aside to log.prev.txt.
  std::filesystem::path gameLogPath() const;
  // Starts the log file: --log's, or the game's usual one (gameLogPath());
  // `early` is what was logged before it opened.
  void openLog(const std::vector<std::string>& early);
  // The game's manifest: its folder's game.json, else (a project's folder,
  // named by --game) one made for it, starting in its project file's start
  // scene; then what the command line names instead (--module, --scene).
  // What's wrong, for the player (empty: nothing).
  std::string readManifest();
  // The game's own folder for its user files (sfs::userFolder()), named after
  // it; empty when the platform gives none.
  std::filesystem::path userFolder() const;

  // Shown once: a failure while stopping after another says nothing new.
  bool m_failed = false;
  std::filesystem::path m_folder;
  std::unique_ptr<LogFile> m_log;
  // Empty if there's no log file.
  std::filesystem::path m_logPath;
  sfs::Logger::SinkId m_logSink = -1;
  sfs::GameManifest m_manifest;
  sfs::ModuleHost m_module;
  // How it's run, from the command line.
  sfs::RunOptions m_options;
};
