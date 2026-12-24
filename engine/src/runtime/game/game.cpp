#include "engine/runtime/game/game.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/allocationMetrics.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/errorDialog.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/random.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/audio/audioDevice.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/game/inputPump.h"
#include "engine/runtime/game/runOptions.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/backend/renderBackends.h"
#include "engine/runtime/rendering/debug/ui.h"
#include "engine/runtime/rendering/standardScene.h"
#include "engine/runtime/saves/saveStore.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scriptableObjects/scriptableObjects.h"

#include <SDL.h>
#include <SDL_error.h>
#include <SDL_events.h>
#include <SDL_hints.h>
#include <SDL_messagebox.h>
#include <SDL_rect.h>
#include <SDL_ttf.h>
#include <SDL_video.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
  #include <emscripten.h>
#endif

namespace sfs
{

// A deterministic run's frames a second, unless its options say.
constexpr double DETERMINISTIC_FRAME_RATE = 60.0;
// The game seconds between the profiler's periodic lines in a run of fixed
// frames.
constexpr double PROFILE_LOG_SECONDS = 5.0;

std::string_view exitCodes::name(int code)
{
  switch (code)
  {
  case PASSED:
    return "passed";
  case FAILED:
    return "failed";
  case COULD_NOT_START:
    return "could not start";
  case TIMED_OUT:
    return "timed out";
  case CRASHED:
    return "crashed";
  default:
    return "the game's own";
  }
}

Game::Game() = default;

Game::~Game()
{
  if (m_logStamped)
    Logger::setClock({});
}

void Game::destroy()
{
  // How the run ended and its last state, while its scene is whole.
  if (m_sceneManager)
  {
    logRunEnd();
    m_stateTrace.finish(*m_sceneManager.current());
  }

  profiling::finish();

  m_runLimits.stop();
  onDestroy();

  // Loaded scriptable objects first: they may be of the game module's types.
  scriptableObjects().setCatalogue(nullptr);

  // Scenes first: their systems may own GPU resources (meshes, textures) that
  // must be released before the backend tears down the device.
  m_sceneManager.destroyAll();
  m_sceneManager.setSceneBackends(nullptr);
  m_backends.reset();
  m_jobWorkers.reset();

  // Tear down GPU-backed resources while the context is still valid.
  if (m_backend)
  {
    m_backend->shutdown();
    m_backend.reset();
  }

  m_window.detach();

  if (std::exchange(m_logStamped, false))
    Logger::setClock({});

  setErrorDialog({});
  detail::audioDevice().close();
  SDL_Quit();
}

bool Game::init(const std::string& title, int width, int height)
{
#ifdef ENGINE_WEB
  // Scope keyboard input to the canvas (default is the whole window). Otherwise
  // SDL swallows every keystroke on the page, so nothing else on it can be
  // typed into. With this, keys only reach the game when the canvas is focused
  // (click it).
  SDL_SetHint(SDL_HINT_EMSCRIPTEN_KEYBOARD_ELEMENT, "#canvas");
#endif

  // A window of its own is drawn at the screen's real resolution on a high-DPI
  // display (per monitor, as it moves), not scaled up blurry by Windows.
  if (ownsWindow())
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");

  if (SDL_Init(SDL_INIT_TIMER) != 0)
  {
    LOG_ERROR(std::string("Error initializing SDL: ") + SDL_GetError());
    return false;
  }

  // Text is laid out on the CPU, so a headless game has fonts too.
  if (TTF_Init() != 0)
    LOG_ERROR(std::string("Error initializing TTF: ") + TTF_GetError());

  // The game's backend, or another that can show a picture here.
  m_backend =
      RenderBackends::start(makeRenderBackend(), title.c_str(), width, height);

  if (!m_backend)
    return false;

  m_headless = m_backend->headless();
  m_window.attach(m_backend->window(), width, height, ownsWindow());

  if (m_headless)
    LOG_INFO("Headless: no window, video, audio, input or error dialogs");

  // No sound (no audio device, a broken driver) is no reason not to play: the
  // game runs silent.
  if (!m_headless && SDL_InitSubSystem(SDL_INIT_AUDIO) != 0)
    LOG_WARN(std::string("No audio, the game runs without sound: ") +
             SDL_GetError());
  else if (!m_headless)
    detail::audioDevice().open();

  // Gamepads plugged in already are announced as "added" events once this
  // starts. Without it the game plays on the keyboard and mouse.
  if (!m_headless && SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0)
    LOG_WARN(std::string("No gamepads: ") + SDL_GetError());

#ifndef __EMSCRIPTEN__
  // Errors shown to the person playing (a fatal one, a failed sfs::expect in
  // development) are SDL message boxes over the game's window. They work
  // without a window too; a headless game's errors are only logged.
  if (!m_headless)
    setErrorDialog(
        [this](const std::string& message)
        {
          SDL_ShowSimpleMessageBox(
              SDL_MESSAGEBOX_ERROR,
              "Error",
              message.c_str(),
              m_window.owned() ? m_window.window() : nullptr);
        });
#endif

  onInit();
  m_running = true;
  return true;
}

bool Game::isFullscreen() const { return m_window.isFullscreen(); }

void Game::quit(int exitCode)
{
  m_exitCode = exitCode;
  m_quitRequested = true;
}

int Game::run()
{
  m_frameClock.restart();

#ifdef __EMSCRIPTEN__
  // The page runs the loop: this pointer is for the static callback.
  static Game* self = this;

  const auto loop = []()
  {
    if (!self->m_running)
    {
      self->destroy();
      emscripten_cancel_main_loop();
      return;
    }

    self->frame();
  };

  emscripten_set_main_loop(loop, 0, 1);
  return m_exitCode;
#else
  while (m_running)
  {
    if (waitWhileMinimized())
      continue;

    frame();
    {
      SFS_PROFILE_SCOPE("frame cap");
      m_frameClock.waitOutFrame();
    }
    profiling::endFrame();
  }

  destroy();
  return m_exitCode;
#endif
}

void Game::setFixedFrameTime(double seconds)
{
  m_frameClock.setFixedFrameTime(seconds);

  if (m_frameClock.fixedFrameTime() <= 0.0)
  {
    if (std::exchange(m_logStamped, false))
      Logger::setClock({});

    return;
  }

  // Stamped with what every run of the game shares: its game time and frame,
  // and timed (repeats, flushes) by the sum of its fixed frames.
  m_logStamped = true;
  Logger::setClock({.seconds = [this] { return m_logRealTime.load(); },
                    .stamp =
                        [this]
                    {
                      char stamp[64];
                      std::snprintf(
                          stamp,
                          sizeof(stamp),
                          "g %.3f f %llu",
                          m_logGameTime.load(),
                          static_cast<unsigned long long>(m_logFrame.load()));
                      return std::string(stamp);
                    }});
}

bool Game::setRunOptions(const RunOptions& options)
{
  if (m_backends)
  {
    LOG_ERROR("A run's options are set before setup(), which starts the "
              "scenes they're for");
    return false;
  }

  if (const std::string_view flag = options.debugFlag();
      !flag.empty() && !debugFeatures::enabled())
  {
    LOG_ERROR(std::string(flag) + " is a debug feature, which this build "
                                  "doesn't allow (a development build does)");
    return false;
  }

  m_arguments = options.arguments;
  m_overrides = options.overrides;
  m_workerThreads = options.threads;
  const double deterministicRate =
      options.deterministic ? DETERMINISTIC_FRAME_RATE : 0.0;
  const double frameRate =
      options.fixedFrameRate > 0.0 ? options.fixedFrameRate : deterministicRate;

  m_profiling.report = options.profile;

  if (!options.saveDir.empty())
  {
    std::error_code error;
    setSaveFolder(std::filesystem::absolute(options.saveDir, error));
  }

  // Fixed frames log the profiler's times at the same frames every run.
  if (frameRate > 0.0)
  {
    m_profiling.framesPerLog =
        static_cast<uint32_t>(std::lround(PROFILE_LOG_SECONDS * frameRate));
    setFixedFrameTime(1.0 / frameRate);
    LOG_INFO("Fixed frames: each is 1/" + std::to_string(frameRate) +
             " s long, however long it takes");
  }

  if (options.deterministic)
  {
    m_lockstep = options.lockstep;
    LOG_INFO("Deterministic: jobs and planning in lockstep, on " +
             std::to_string(options.lockstep.workers) +
             " virtual planning workers");
  }

  // Ids the engine draws (a scene file's new entries') come the same.
  if (options.seed || options.deterministic)
    random::seed(options.seed.value_or(0));

  return m_runLimits.start(options) && m_stateTrace.start(options);
}

void Game::setSaveFolder(const std::filesystem::path& folder)
{
  detail::setSaveFolder(folder);

  if (!folder.empty())
    LOG_INFO("Saves: " + folder.string());
}

void Game::setup()
{
  sfs::ScopedMemoryTracking tracking{sfs::MemoryTrackingPhase::Setup};

  profiling::configure(m_profiling);

  // One pool for every scene's jobs, so scenes never add threads.
  m_jobWorkers = std::make_unique<WorkerPool>(
      m_workerThreads > 0 ? m_workerThreads : JobSystem::workerThreads());
  const SceneBackends* backends = m_backend->sceneBackends();
  m_backends.emplace(SceneBackends{.assetStore = backends->assetStore,
                                   .lockstep = m_lockstep,
                                   .renderer = backends->renderer,
                                   .workers = m_jobWorkers.get()});
  m_sceneManager.setSceneBackends(&*m_backends);
  m_sceneManager.setGame(this);

  onSetup();
}

void Game::setRenderScale(float scale)
{
  if (!m_backend)
    return;

  if (const SceneBackends* backends = m_backend->sceneBackends();
      backends && backends->renderer)
    backends->renderer->setRenderScale(scale);
}

void Game::setVsync(bool vsync)
{
  if (m_backend)
    m_backend->setVsync(vsync);
}

void Game::endLoop(int exitCode)
{
  m_exitCode = exitCode;
  m_running = false;
}

std::unique_ptr<IRenderBackend> Game::makeRenderBackend()
{
  const std::vector<std::string> names = RenderBackends::names();

  if (names.empty())
  {
    LOG_ERROR("No render backend to run on (register one, e.g. "
              "registerWebGpuBackend())");
    return nullptr;
  }

  return RenderBackends::make(names.front());
}

void Game::onFatalError(const std::string& message)
{
  LOG_ERROR(message);
  // Unless nobody's there to click it (an automated run sets
  // SFS_NO_ERROR_DIALOG): then the log says it, and the game ends rather than
  // waiting on a dialog.
  showErrorDialog(message + "\n\nThe log has the details.");
  endLoop(exitCodes::CRASHED);
}

void Game::onLoadScene(const std::filesystem::path& scene)
{
  if (!playScene(scene))
    LOG_ERROR("loadScene: couldn't play " + scene.generic_string());
}

bool Game::playScene(const std::filesystem::path& scene)
{
  if (!m_backends || !m_backends->renderer)
  {
    LOG_ERROR("Playing " + scene.generic_string() +
              ": scene files need a renderer, and this game has none");
    return false;
  }

  AssetStore& store = m_backends->assetStore;

  if (!store.database())
  {
    std::error_code error;
    bool any = false;

    for (const std::filesystem::path& folder : AssetDatabase::projectFolders())
      any |= std::filesystem::is_directory(gameFolder() / folder, error);

    if (any)
      store.setDatabase(
          &m_assetDatabase.emplace(gameFolder(),
                                   AssetDatabase::Mode::ReadOnly,
                                   AssetDatabase::projectFolders()));
  }

  // What the previous scene loaded and this one doesn't use goes once it has
  // loaded and drawn its first frame (materials load as they're first drawn).
  // Only where the game has the store to itself: a host's (the editor's) is
  // shared with the scenes it edits.
  if (ownsWindow())
  {
    store.beginUseTracking();
    m_collectUnusedAssets = true;
  }

  StandardScene* next = replaceScene();

  if (!next)
    return false;

  // Scriptable objects come from the same catalogue. Taking a new one destroys
  // every loaded asset, so only once the old scene, which may still point at
  // them, is gone; the same one keeps them.
  if (scriptableObjects().catalogue() != store.database())
    scriptableObjects().setCatalogue(store.database());

  // The run's overrides are for the scene it starts in.
  const std::vector<SceneOverride> overrides = std::exchange(m_overrides, {});
  return next->play(gameFolder() / scene, overrides);
}

StandardScene* Game::replaceScene()
{
  if (!m_backends)
  {
    LOG_ERROR("A scene was played before setup() gave the scenes their "
              "backends; the current one is kept");
    return nullptr;
  }

  m_sceneManager.destroyAll();
  return m_sceneManager.createScene<StandardScene>();
}

SceneView Game::sceneView() const
{
  // In window coordinates, as SDL's mouse events are.
  const glm::ivec2 size = m_window.size();
  return SceneView{
      .rect = SDL_Rect{0, 0, size.x, size.y},
      .windowId = m_window.window() ? SDL_GetWindowID(m_window.window()) : 0};
}

ScriptableObjects& Game::scriptableObjects()
{
  return detail::scriptableObjects();
}

void Game::setAssetDatabase(const AssetDatabase* database)
{
  if (m_backends)
    m_backends->assetStore.setDatabase(database);
}

void Game::applyRequests()
{
  if (m_requestedScene)
  {
    const std::filesystem::path scene =
        *std::exchange(m_requestedScene, std::nullopt);
    onLoadScene(scene);
  }

  if (std::exchange(m_quitRequested, false))
    onQuit();
}

void Game::checkRun()
{
  if (!m_running || !m_sceneManager)
    return;

  Scene& scene = *m_sceneManager.current();
  m_stateTrace.afterFrame(scene);
  const facility::Time time = scene.time();
  const std::optional<int> ended =
      m_runLimits.reached(time.frame(), time.gameTime());

  if (ended)
    endLoop(*ended);
}

void Game::frame()
{
  const double deltaTime = m_frameClock.tick();
  stampLog();

  // A throw escaping a frame (a script's bug, a fatalError()) would otherwise
  // end the program with no word of why: say what it was, and stop.
  try
  {
    SFS_PROFILE_SCOPE("frame");
    {
      SFS_PROFILE_SCOPE("input");
      processInput();
    }
    {
      SFS_PROFILE_SCOPE("update");
      update(deltaTime);
    }
    {
      SFS_PROFILE_SCOPE("render");
      render();
    }

    checkRun();

    if (std::exchange(m_collectUnusedAssets, false) && m_backends)
      m_backends->assetStore.collectUnused();

    if (m_backend && m_backend->deviceLost())
      onFatalError("The graphics device stopped working (it was lost: a "
                   "driver crash or update, or the GPU was removed).");
  }
  catch (const std::exception& error)
  {
    onFatalError(std::string("The game stopped because of an error: ") +
                 error.what());
  }
  catch (...)
  {
    onFatalError("The game stopped because of an unknown error.");
  }

  Logger::update();
}

void Game::handleWindowEvent(const SDL_Event& event)
{
  // With ImGui panels dragged out into their own OS windows, SDL only sends
  // SDL_QUIT once the last window closes, so closing the main window must
  // quit explicitly.
  if ((event.type == SDL_QUIT || m_window.isClose(event)) && onCloseRequested())
    m_running = false;

  if (m_window.handleResize(event))
    m_backend->onResize(m_window.pixelSize().x, m_window.pixelSize().y);
}

void Game::logRunEnd()
{
  if (!m_headless && !m_runLimits.limited())
    return;

  const facility::Time time = m_sceneManager.current()->time();
  char line[160];
  std::snprintf(line,
                sizeof(line),
                "The run ends with exit code %d (%.*s) after %llu frames, "
                "%.3f game seconds",
                m_exitCode,
                static_cast<int>(exitCodes::name(m_exitCode).size()),
                exitCodes::name(m_exitCode).data(),
                static_cast<unsigned long long>(time.frame()),
                time.gameTime());
  LOG_INFO(line);
}

void Game::pollEvents(bool console)
{
  SDL_Event event;

  while (SDL_PollEvent(&event))
  {
    // The console gets first refusal on input. Available on web too: it
    // shares the VM the on-page editor drives.
    if (m_devTools.handleConsoleEvent(event, console))
      continue;

    m_backend->imguiProcessEvent(event);
    onEvent(event);

    if (sceneReceivesInput() && m_sceneManager &&
        m_devTools.handleKey(event,
                             *m_sceneManager.current(),
                             m_window.owned() ? m_window.window() : nullptr))
      continue;

    handleWindowEvent(event);
    m_input.pump(event);
  }

  // Reading the keyboard's state calls into SDL, which isn't tracked.
  m_input.endFrame();
}

void Game::processInput()
{
  // Mouse positions are relative to where the scene is drawn, in the pixels
  // it's drawn in: a window of the game's own may count its size in points
  // on a high-DPI screen (as SDL's mouse events do), so they're scaled.
  m_input.beginFrame(sceneView(), m_window.pixelScale(), sceneReceivesMouse());
  const bool console = m_devTools.consoleEnabled();

  // A headless game has no window, keyboard or mouse: its input stays empty.
  if (!m_headless)
    pollEvents(console);

  sfs::ScopedMemoryTracking tracking{sfs::MemoryTrackingPhase::Input};

  // While the console is open it has keyboard focus; the game must not also
  // act on the keys being typed (input is polled, not event-driven).
  if (console && m_devTools.consoleOpen())
    return;

  const Input& input = m_input.input();

  if (sceneReceivesInput() && m_sceneManager)
    m_sceneManager.current()->processInput(input);

  onProcessInput(input);
}

void Game::render()
{
  // Headless, nothing is shown, but the scene's render pass still runs on the
  // CPU: render modules keep what game code reads (a grass field's maps
  // around the camera, the UI's layout), and the transform pass caches world
  // matrices. The null renderer drops the draws.
  if (m_headless)
  {
    if (m_sceneManager)
      m_sceneManager.current()->render();

    return;
  }

  // In pixels (the window's size on most screens).
  {
    SFS_PROFILE_SCOPE("render/begin frame");
    m_backend->beginFrame(m_window.pixelSize().x, m_window.pixelSize().y);
  }

  // Without a scene the frame still ends (and shows), empty.
  if (m_sceneManager)
  {
    Scene& scene = *m_sceneManager.current();
    // The console shows over the scene's UI, where it has one.
    m_devTools.showConsole(scene, m_devTools.consoleEnabled());
    scene.render();
    SFS_PROFILE_SCOPE("render/game");
    sfs::ScopedMemoryTracking tracking{sfs::MemoryTrackingPhase::Render};
    onRender();
  }

#if !defined(NDEBUG) && !defined(ENGINE_WEB)
  if (m_devTools.debugUiVisible() && m_backend->imguiAvailable())
    renderDebugUI(
        *m_backend, m_sceneManager.current(), [this] { onDebugUI(); });
#endif

  SFS_PROFILE_SCOPE("render/end frame (submit, present)");
  m_backend->endFrame();
}

void Game::stampLog()
{
  if (!m_logStamped)
    return;

  // The scene's clock counts a frame as it begins, inside its update: the
  // frame about to run is the next one. Repeats and flushes are timed on the
  // loop's real time, which doesn't start again with a new scene.
  m_logRealTime.store(m_frameClock.realTime());

  if (!m_sceneManager)
    return;

  const facility::Time time = m_sceneManager.current()->time();
  m_logFrame.store(time.frame() + 1);
  m_logGameTime.store(time.gameTime());
}

void Game::update(double deltaTime)
{
  sfs::ScopedMemoryTracking tracking{sfs::MemoryTrackingPhase::Update};

  // Edited scriptable objects reloaded, and the catalogue's changes taken in,
  // before anything reads them this frame.
  scriptableObjects().sync();

  if (m_sceneManager)
  {
    m_sceneManager.current()->update(deltaTime);
    SFS_PROFILE_SCOPE("update/game");
    onUpdate(deltaTime);
  }

  // After every script has run, so none is destroyed mid-update.
  applyRequests();
}

bool Game::waitWhileMinimized()
{
  if (m_frameClock.fixedFrameTime() > 0.0 || !m_window.minimized())
    return false;

  // The time asleep doesn't count as a frame's.
  const bool woken = GameWindow::waitForEvent();
  m_frameClock.restart();
  return !woken && m_window.minimized();
}

} // namespace sfs
