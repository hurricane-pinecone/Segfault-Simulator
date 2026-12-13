#include "playerApp.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/cpuFeatures.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/errorDialog.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/gameManifest.h"
#include "engine/runtime/game/runOptions.h"
#include "engine/runtime/game/userFolder.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/backend/nullRenderBackend.h"
#include "engine/runtime/rendering/backend/renderBackends.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"
#include "engine/webgpu/webGpuRenderBackend.h"

#ifdef SFS_STATIC_GAME_MODULE
  #include "engine/runtime/scripting/gameModule.h"
#endif

#include <SDL_filesystem.h>
#include <SDL_messagebox.h>
#include <SDL_stdinc.h>
#include <SDL_video.h>

#include <cctype>
#include <chrono>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <cstdio>
#endif

PlayerApp::~PlayerApp()
{
  // If it stopped before destroy() (an error as it started): the scenes and
  // scriptable objects go before the module their code is in.
  sceneManager().destroyAll();
  scriptableObjects().clear();
  sfs::Logger::flush(); // a repeat count still held back

  if (m_logSink >= 0)
    sfs::Logger::removeSink(m_logSink);

  if (m_log)
    m_log->stop();
}

std::unique_ptr<sfs::IRenderBackend> PlayerApp::makeRenderBackend()
{
  // Every backend the player has: the game's choice, or none at all with
  // --headless (another that shows a picture is tried if the choice can't
  // start here).
  sfs::registerWebGpuBackend();
  sfs::registerNullRenderBackend();
  const std::vector<std::string> names = sfs::RenderBackends::names();
  const std::string windowed =
      m_manifest.backend.empty() ? names.front() : m_manifest.backend;
  const std::string choice =
      m_options.headless ? std::string("null") : windowed;
  std::unique_ptr<sfs::IRenderBackend> backend =
      sfs::RenderBackends::make(choice);

  if (!backend)
  {
    LOG_ERROR("This player has no '" + choice + "' renderer");
    return backend;
  }

  // Fixed frames run as fast as the machine allows, never waiting on the
  // display.
  backend->setVsync(m_manifest.vsync && m_options.fixedFrameRate <= 0.0 &&
                    !m_options.deterministic);
  return backend;
}

void PlayerApp::onDestroy()
{
  // The scene's code lives in the module, and so may the types of the
  // scriptable objects it loaded: all gone before it's unloaded.
  sceneManager().destroyAll();
  scriptableObjects().clear();
  m_module.unload();
}

void PlayerApp::onLoadScene(const std::filesystem::path& scene)
{
  if (!playScene(scene))
    fail("The scene " + scene.generic_string() + " couldn't be loaded.",
         sfs::exitCodes::CRASHED);
}

void PlayerApp::onSetup()
{
  setDebugUiVisible(false); // a shipped game shows only itself

  if (!m_manifest.name.empty())
    setWindowTitle(m_manifest.name);

  setRenderScale(m_manifest.renderScale);

  // Scripts first: the scene's components and game objects live in the module
  // (compiled into this player on the web, which can't load libraries).
#ifdef SFS_STATIC_GAME_MODULE
  sfsRegisterModule(sfs::reflect::types());
#else
  // A module named on the command line may be anywhere; the game's own is in
  // its folder.
  if (!m_manifest.module.empty() &&
      !m_module.load(m_folder / m_manifest.module, m_manifest.moduleName))
  {
    fail("The game's code (" + m_manifest.module.string() +
             ") couldn't be loaded.",
         sfs::exitCodes::COULD_NOT_START);
    return;
  }
#endif

  if (!playScene(m_manifest.startScene))
  {
    fail("The start scene (" + m_manifest.startScene.string() +
             ") couldn't be loaded.",
         sfs::exitCodes::COULD_NOT_START);
    return;
  }

  LOG_INFO("Playing " + m_manifest.name);
}

void PlayerApp::fail(const std::string& message, int exitCode)
{
  LOG_ERROR(message);
  const bool first = !std::exchange(m_failed, true);
  endLoop(first ? exitCode : this->exitCode());

  if (!first || m_options.headless || !sfs::errorDialogsAllowed())
    return;

  const std::string title =
      m_manifest.name.empty() ? std::string("Game") : m_manifest.name;
  // Works without a window too (when one couldn't be made). In a browser the
  // log file is in memory only: its lines are in the browser's console.
#ifdef __EMSCRIPTEN__
  const std::string details =
      "\n\nDetails are in the browser's developer console.";
#else
  const std::string details = m_logPath.empty()
                                  ? std::string()
                                  : "\n\nDetails are in " + m_logPath.string();
#endif
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
                           title.c_str(),
                           (message + details).c_str(),
                           window());
}

bool PlayerApp::load(const std::vector<std::string>& arguments)
{
  attachParentConsole();

  // What's logged before the log file is open (reading game.json, whose name
  // says where it goes) is kept for it.
  std::vector<std::string> early;
  m_logSink = sfs::Logger::addSink(
      [&early](sfs::Logger::Level, const std::string& message)
      { early.push_back(message); });
  // The arguments first, so a headless run shows no dialog however it fails.
  std::expected<sfs::RunOptions, std::string> options =
      sfs::RunOptions::parse(arguments);

  if (options)
    m_options = std::move(*options);

  const char* base = SDL_GetBasePath();
  const std::filesystem::path executable =
      base ? std::filesystem::path(base) : std::filesystem::current_path();
  SDL_free(const_cast<char*>(base));
  m_folder = m_options.game.empty()
                 ? executable
                 : std::filesystem::absolute(m_options.game).lexically_normal();

  // "games/racer/" names the folder "racer".
  if (!m_folder.has_filename())
    m_folder = m_folder.parent_path();

  const std::string wrongManifest = readManifest();
  sfs::Logger::removeSink(m_logSink);
  m_logSink = -1;
  openLog(early);

  // The engine's physics is built for AVX2 (see missingCpuFeatures): without
  // it the game would crash at the first physics step, so say so now.
  if (const std::string missing = sfs::missingCpuFeatures(); !missing.empty())
  {
    fail("This game needs a processor with " + missing +
             " support, which this computer's doesn't have (or its operating "
             "system doesn't enable).",
         sfs::exitCodes::COULD_NOT_START);
    return false;
  }

  if (!options)
  {
    fail(options.error(), sfs::exitCodes::COULD_NOT_START);
    return false;
  }

  if (!wrongManifest.empty())
  {
    fail(wrongManifest, sfs::exitCodes::COULD_NOT_START);
    return false;
  }

  return true;
}

int PlayerApp::play(const std::vector<std::string>& arguments)
{
  if (!load(arguments))
    return exitCode();

    // Debug features (drawing colliders, measuring switches, the development
    // keys, the console; see debugFeatures.h): a development build's only, so a
    // shipped game never has them, whatever its scenes or environment say (a
    // debug player always). Decided before the renderer starts, which reads its
    // switches as it does.
#ifdef NDEBUG
  sfs::debugFeatures::allow(m_manifest.development);
#endif
  LOG_INFO(sfs::debugFeatures::enabled()
               ? "Debug features: on (development build)"
               : "Debug features: off (release build)");

  const std::string title =
      m_manifest.name.empty() ? std::string("Game") : m_manifest.name;

  // A headless game still lays its UI out at the window's size.
  if (!init(title, m_manifest.windowWidth, m_manifest.windowHeight))
  {
#ifdef __EMSCRIPTEN__
    fail("The game couldn't start: this browser didn't give it WebGPU "
         "graphics. It needs a recent Chrome, Edge or Safari with WebGPU on, "
         "and hardware acceleration enabled.",
         sfs::exitCodes::COULD_NOT_START);
#else
    fail("The game couldn't start: no graphics driver it can use was found "
         "(it needs Vulkan, Direct3D 12, Metal or OpenGL). Updating the "
         "graphics driver may help.",
         sfs::exitCodes::COULD_NOT_START);
#endif
    return exitCode();
  }

  setMaxFrameRate(m_manifest.maxFrameRate);

  if (const std::filesystem::path folder = userFolder(); !folder.empty())
    setSaveFolder(folder / "saves");

  if (!setRunOptions(m_options))
  {
    fail("The game can't run as its command line asks (the log says why).",
         sfs::exitCodes::COULD_NOT_START);
    return exitCode();
  }

  // The start scene's scripts run as it starts: a throw there ends the game
  // like one in a frame (run() then only tears down).
  try
  {
    setup();
  }
  catch (const std::exception& error)
  {
    fail(std::string("The game stopped as it started, because of an error: ") +
             error.what(),
         sfs::exitCodes::CRASHED);
  }

  return run();
}

void PlayerApp::attachParentConsole()
{
#if defined(_WIN32)
  if (AttachConsole(ATTACH_PARENT_PROCESS))
  {
    std::FILE* ignored = nullptr;
    freopen_s(&ignored, "CONOUT$", "w", stdout);
    freopen_s(&ignored, "CONOUT$", "w", stderr);
  }
#endif
}

std::filesystem::path PlayerApp::gameLogPath() const
{
  // Next to the executable may not be writable (Program Files, a Steam
  // library): the game's own folder for its user files is.
  std::filesystem::path folder = userFolder();

  if (folder.empty())
    folder = m_folder;

  // The last run's log is kept beside this one's: the one before a crash is
  // usually the one wanted.
  const std::filesystem::path path = folder / "log.txt";
  std::error_code error;

  if (std::filesystem::exists(path, error))
  {
    const std::filesystem::path previous = folder / "log.prev.txt";
    std::filesystem::remove(previous, error);
    std::filesystem::rename(path, previous, error);
  }

  return path;
}

void PlayerApp::openLog(const std::vector<std::string>& early)
{
  std::error_code error;

  // A run's own log, where it says: two runs at once never share one.
  if (!m_options.log.empty())
  {
    m_logPath = std::filesystem::absolute(m_options.log, error);
    std::filesystem::create_directories(m_logPath.parent_path(), error);
  }
  else
    m_logPath = gameLogPath();

  m_log = std::make_unique<LogFile>();
  m_log->out.open(m_logPath, std::ios::trunc);

  if (!m_log->out)
  {
    LOG_WARN("Can't write a log file at " + m_logPath.string());
    m_log.reset();
    m_logPath.clear();
    return;
  }

  for (const std::string& line : early)
    m_log->out << line << '\n';

  m_log->start();

  // Written out on a warning or an error (what comes before a crash: an error
  // is on disk before the call returns), and at least every second, rather
  // than on every line; by the log file's own thread.
  m_logSink = sfs::Logger::addSink(
      [log = m_log.get()](sfs::Logger::Level level, const std::string& message)
      {
        log->push(message, level >= sfs::Logger::Level::Warn);

        if (level >= sfs::Logger::Level::Error)
          log->sync();
      });
  LOG_INFO("Logging to " + m_logPath.string());
}

std::string PlayerApp::readManifest()
{
  std::error_code error;
  const bool exported =
      std::filesystem::exists(m_folder / sfs::GameManifest::FILE_NAME, error);

  if (!exported && m_options.game.empty())
    return "This game is missing its game.json.";

  if (exported)
  {
    std::optional<sfs::GameManifest> manifest =
        sfs::GameManifest::read(m_folder);

    if (!manifest)
      return "This game's game.json can't be read.";

    m_manifest = std::move(*manifest);
  }

  // A project's folder, played as it's being made: with its debug features,
  // from what the command line names, else its project file's start scene
  // (as Godot plays a project's main scene).
  if (!exported)
  {
    m_manifest.name = m_folder.filename().string();
    m_manifest.development = true;
    m_manifest.renderScale = sfs::GameManifest::projectRenderScale(m_folder);
  }

  if (!m_options.module.empty())
  {
    m_manifest.module = std::filesystem::absolute(m_options.module, error);
    m_manifest.moduleName = m_options.module.stem().string();
  }

  if (!m_options.scene.empty())
    m_manifest.startScene = m_options.scene;
  else if (!exported)
    m_manifest.startScene = sfs::GameManifest::projectStartScene(m_folder);

  if (m_manifest.startScene.empty())
    return std::string("There's no scene to start in: --scene names one, or "
                       "a project's ") +
           sfs::GameManifest::PROJECT_FILE_NAME + " its startScene.";

  return {};
}

void PlayerApp::LogFile::push(std::string line, bool soon)
{
  {
    const std::lock_guard lock(mutex);
    queued.push_back(std::move(line));
    ++pushed;
    flushWanted = flushWanted || soon;
  }

  if (soon)
    wake.notify_one();
}

void PlayerApp::LogFile::start()
{
  writer = std::thread(
      [this]
      {
        std::unique_lock lock(mutex);
        sfs::Stopwatch sinceFlush;

        while (true)
        {
          wake.wait_for(
              lock,
              std::chrono::seconds(1),
              [this]
              { return stopping || flushWanted || queued.size() >= 256; });
          std::vector<std::string> lines;
          lines.swap(queued);
          const uint64_t upTo = pushed;
          const bool now = flushWanted || stopping;
          flushWanted = false;
          const bool last = stopping;
          lock.unlock();

          for (const std::string& line : lines)
            out << line << '\n';

          if (now || sinceFlush.seconds() >= 1.0)
          {
            out.flush();
            sinceFlush.restart();
          }

          lock.lock();

          if (now)
            done = upTo;

          written.notify_all();

          if (last && queued.empty())
            return;
        }
      });
}

void PlayerApp::LogFile::stop()
{
  {
    const std::lock_guard lock(mutex);
    stopping = true;
  }
  wake.notify_one();

  if (writer.joinable())
    writer.join();

  out.flush();
}

void PlayerApp::LogFile::sync()
{
  std::unique_lock lock(mutex);
  const uint64_t upTo = pushed;
  flushWanted = true;
  wake.notify_one();
  written.wait(lock, [&] { return done >= upTo || !writer.joinable(); });
}

std::filesystem::path PlayerApp::userFolder() const
{
  return sfs::userFolder(m_manifest.name.empty()
                             ? m_folder.parent_path().filename().string()
                             : m_manifest.name);
}
