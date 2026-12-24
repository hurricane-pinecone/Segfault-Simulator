#pragma once

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/game/devTools.h"
#include "engine/runtime/game/frameClock.h"
#include "engine/runtime/game/gameWindow.h"
#include "engine/runtime/game/inputPump.h"
#include "engine/runtime/game/runLimits.h"
#include "engine/runtime/game/stateTrace.h"
#include "engine/runtime/input/input.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/sceneManager/sceneManager.h"
#include "engine/runtime/serialization/sceneOverride.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <SDL_events.h>
#include <SDL_video.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

class ScriptableObjects;
class StandardScene;
struct RunOptions;

/**
 * The codes a game's process ends with (Game::quit(), Game::run(), the
 * player's return), as a test runner reads them (docs/runtime/headless).
 */
namespace exitCodes
{
/** The game quit normally, or a run's checks passed. */
inline constexpr int PASSED = 0;
/** A run's checks failed (the game says so with quit(FAILED)). */
inline constexpr int FAILED = 1;
/** The game couldn't start: no game files, code, scene or graphics. */
inline constexpr int COULD_NOT_START = 2;
/** A run went on past the time it was given. */
inline constexpr int TIMED_OUT = 3;
/** The game stopped on an error: an uncaught exception or a fatal error. */
inline constexpr int CRASHED = 4;

/**
 * An exit code's name, as the log line a run ends with gives it.
 * @param code the exit code
 * @return "passed", "failed", "could not start", "timed out" or "crashed";
 *         "the game's own" for any other
 */
std::string_view name(int code);
} // namespace exitCodes

/**
 * A game: its window, the loop that runs the current scene a frame at a time
 * (input, update, render), and what game code asks of it through
 * Scene::tryGame() (quit, switch scenes, change the window, its command
 * line's arguments). A player or the editor derives from it. A host runs it
 * as its command line says (setRunOptions(): a deterministic run, limits, a
 * state trace). On a headless render backend (NullRenderBackend) it
 * runs with no window, video, audio, input or error dialogs
 * (docs/runtime/headless).
 */
class Game
{
public:
  /** A game with no window yet: init() starts it. */
  /**
   * Made in the engine's own code, as it's destroyed there: on Windows a
   * program's copy of the C++ library can't free what the engine's made.
   */
  Game();
  /** Puts the log's clock back to the wall clock if this game set it. */
  virtual ~Game();

  /**
   * The game's own command-line arguments: what follows `--` on the
   * player's command line (Godot's `OS.get_cmdline_user_args()`).
   * @return them; empty when there are none
   */
  inline const std::vector<std::string>& arguments() const
  {
    return m_arguments;
  }

  /**
   * Ends the game: onDestroy(), the scenes and the render backend go, then
   * SDL. run() calls it as the loop ends.
   */
  void destroy();

  /**
   * The code the game's process ends with: what quit() was given, or
   * exitCodes::CRASHED after a fatal error.
   * @return the code
   */
  inline int exitCode() const { return m_exitCode; }

  /** @return each frame's time when it's fixed; 0 while frames are measured */
  inline double fixedFrameTime() const { return m_frameClock.fixedFrameTime(); }

  /**
   * Whether the game runs with no screen: its render backend is headless (see
   * IRenderBackend::headless()). Known once init() has started it.
   * @return whether it's headless
   */
  inline bool headless() const { return m_headless; }

  /**
   * Starts SDL, its render backend (the game's choice, or another that can
   * show a picture here) and its window. A headless backend needs no video
   * or audio, so neither is started.
   * @param title the window's title
   * @param width the window's width, in points
   * @param height the window's height, in points
   * @return false (logged) if the game can't run here
   */
  bool init(const std::string& title, int width, int height);

  /** @return whether the game's own window is fullscreen */
  bool isFullscreen() const;

  /**
   * Switch to another scene file once this frame is done, e.g.
   * "scenes/level2.scene" (relative to the game's folder: the project in the
   * editor, the export folder in a shipped game). The current scene and its
   * scripts are destroyed, then the new one's scripts start.
   * @param scene the scene file
   */
  inline void loadScene(const std::filesystem::path& scene)
  {
    m_requestedScene = scene;
  }

  /** @return the most frames a second (0: no cap beyond vsync's) */
  inline double maxFrameRate() const { return m_frameClock.maxFrameRate(); }

  /** @return the longest a measured frame counts as, in seconds */
  inline double maxFrameTime() const { return m_frameClock.maxFrameTime(); }

  /**
   * The window's size in pixels: windowSize() on most screens, more on a
   * high-DPI one where the system counts window sizes in points. What the
   * scene draws at, and what its mouse positions are in. A headless game's is
   * the size init() was given.
   * @return the size
   */
  inline glm::ivec2 pixelSize() const { return m_window.pixelSize(); }

  /**
   * End the game once this frame is done, as Unity's `Application.Quit(int)`
   * and Godot's `quit(exit_code)`. In the editor, this stops Play.
   * @param exitCode what the game's process ends with (see exitCodes)
   */
  void quit(int exitCode = exitCodes::PASSED);

  /**
   * Runs the game loop until the game ends, then destroy(). In a browser the
   * page runs the loop and this returns at once.
   * @return exitCode()
   */
  int run();

  /** @param visible whether the debug overlay shows (native debug builds) */
  inline void setDebugUiVisible(bool visible)
  {
    m_devTools.setDebugUiVisible(visible);
  }

  /**
   * Makes every frame exactly this long, however long it really takes: no
   * frame cap, no clamp, no waiting while minimized, as Godot's `--fixed-fps`
   * and Unity's `Time.captureDeltaTime`. Game time, real time, the time
   * scale's steps and the physics' fixed steps then follow from the frame
   * count alone, so a run plays the same every time and as fast as the
   * machine allows. The log is then stamped with the game time and frame
   * ("g 12.500 f 750"), so two runs' logs compare line by line. 0, the
   * default, measures frames on the wall clock.
   * @param seconds the frame time (0: measured)
   */
  void setFixedFrameTime(double seconds);

  /** @param fullscreen whether the game's own window is fullscreen */
  inline void setFullscreen(bool fullscreen)
  {
    m_window.setFullscreen(fullscreen);
  }

  /**
   * At most this many frames a second, slept out after each frame (not
   * under a fixed frame time).
   * @param framesPerSecond the cap (0: no cap beyond vsync's)
   */
  inline void setMaxFrameRate(double framesPerSecond)
  {
    m_frameClock.setMaxFrameRate(framesPerSecond);
  }

  /**
   * The longest a measured frame counts as (0.1 s by default): a longer one
   * (a stall, a breakpoint, dragging the window) counts as this long, so
   * nothing jumps.
   * @param seconds the longest frame time (0: unclamped)
   */
  inline void setMaxFrameTime(double seconds)
  {
    m_frameClock.setMaxFrameTime(seconds);
  }

  /**
   * Draws the 3D scene at a share of the window's resolution, each way, the
   * UI at the window's own (IRenderer::setRenderScale()): below 1 for speed,
   * stretched to fill it. Takes effect from the next frame.
   * @param scale the share, kept between 0.25 and 2
   */
  void setRenderScale(float scale);

  /**
   * Runs the game as a command line says (RunOptions, docs/runtime/headless),
   * before setup(): the game's arguments; fixed frames; a deterministic run
   * (fixed frames, every scene's jobs and planning in lockstep, the engine's
   * random source seeded); the real threads jobs run on; when the run ends by
   * itself (RunLimits); its state trace and dumps (StateTrace); its profile
   * report (profiling.h); and the overrides set in the first scene it plays.
   * What to load and how to show it is the host's.
   * @param options the options
   * @return false (logged) if they can't be used: after setup(), a debug
   *         feature where those aren't allowed (RunOptions::debugFlag()), a
   *         trace file that can't be written
   */
  bool setRunOptions(const RunOptions& options);

  /**
   * Where the game's saves go (facility::Saves), for the whole process: the
   * player gives the game's own folder for its user files, the editor the
   * project's, so a game played in either finds the same saves. A run's
   * `--save-dir` (setRunOptions()) replaces it.
   * @param folder the folder (made when the first save is written); empty:
   *        none, and saves().available() is false
   */
  static void setSaveFolder(const std::filesystem::path& folder);

  /** Starts the game's scenes: their backends, then onSetup(). */
  void setup();

  /**
   * Wait for the display before showing each frame (vsync, the default in a
   * shipped game: no tearing, and no faster than the screen shows), or show
   * frames as soon as they're drawn. Takes effect at once.
   * @param vsync whether to wait
   */
  void setVsync(bool vsync);

  /**
   * Resizes the game's own window (in the editor it's ignored, logged once).
   * @param width its width, in points
   * @param height its height, in points
   */
  inline void setWindowSize(int width, int height)
  {
    m_window.setSize(width, height);
  }

  /** @param title the game's own window's title (ignored in the editor) */
  inline void setWindowTitle(const std::string& title)
  {
    m_window.setTitle(title);
  }

  /** @return the window's size, in points */
  inline glm::ivec2 windowSize() const { return m_window.size(); }

protected:
  /**
   * Ends the game loop after this frame, at once (unlike quit(), no
   * onQuit()): what a host does on its own quit, or after an error.
   * @param exitCode what the game's process ends with (see exitCodes)
   */
  void endLoop(int exitCode);

  /**
   * The folder scene file paths are relative to (the game's folder).
   * @return the folder
   */
  inline virtual std::filesystem::path gameFolder() const
  {
    return std::filesystem::current_path();
  }

  /**
   * Create the render backend the game runs on. The default is the first one
   * the program offers (RenderBackends: a player registers the engine's, see
   * registerWebGpuBackend()); a game can return any backend of its own.
   * @return the backend; null (logged) if there's none
   */
  virtual std::unique_ptr<IRenderBackend> makeRenderBackend();

  /**
   * The window's close button was pressed (or the OS asked the program to
   * quit). Return false to keep running, e.g. to ask about unsaved changes
   * first (the editor). By default the game loop ends.
   * @return whether to end the game
   */
  inline virtual bool onCloseRequested() { return true; }

  /** App-level debug UI, drawn inside the engine's ImGui frame (native debug
   * builds only) alongside the per-scene debug UI. */
  inline virtual void onDebugUI() {}

  /** The game ends: its own state goes, before the scenes and backend. */
  virtual void onDestroy() = 0;

  /**
   * Every SDL event, as it's polled (before the game's own input handling),
   * e.g. for files dropped onto the window.
   * @param event the event
   */
  inline virtual void onEvent(const SDL_Event& event) {}

  /**
   * The game can't go on: an uncaught exception or fatal error (see
   * fatalError()) in a frame, or the graphics device was lost. By default:
   * logged, said in a message box (a shipped game has no console), the exit
   * code becomes exitCodes::CRASHED and the game loop ends. A host may handle
   * it its own way (the editor stops Play).
   * @param message what happened, for the player
   */
  virtual void onFatalError(const std::string& message);

  /** Once init() has started the window and backend. */
  inline virtual void onInit() {}

  /**
   * Carry out loadScene(), between frames. By default, playScene() (logging a
   * failure); a host overrides it to handle failure its own way.
   * @param scene the scene file
   */
  virtual void onLoadScene(const std::filesystem::path& scene);

  /**
   * The frame's input, after the scene's.
   * @param input the input
   */
  inline virtual void onProcessInput(const Input& input) {}

  /** Carry out quit(). By default the game loop ends. */
  inline virtual void onQuit() { m_running = false; }

  /** After the scene has drawn, before the debug overlay. */
  inline virtual void onRender() {}

  /** Once setup() has given the scenes their backends. */
  inline virtual void onSetup() {}

  /**
   * Once a frame, after the scene's update.
   * @param deltaTime the frame's real time
   */
  inline virtual void onUpdate(double deltaTime) {}

  /**
   * Whether the window belongs to the game (not when it runs in the editor).
   * @return whether it does
   */
  inline virtual bool ownsWindow() const { return true; }

  /**
   * Replace the current scene with a scene file (relative to gameFolder()) and
   * start it: a fresh scene from replaceScene(), then StandardScene::play,
   * the run's overrides set in it if it's the first (setRunOptions()). Needs
   * a renderer (a headless backend's NullRenderer will do).
   * @param scene the scene file
   * @return false (logged) if it can't
   */
  bool playScene(const std::filesystem::path& scene);

  /** @return the active render backend, for a game that needs its type */
  inline IRenderBackend* renderBackend() const { return m_backend.get(); }

  /**
   * Destroy the current scene and create the new, current one a scene file is
   * played into. A plain StandardScene by default; a host with its own kind of
   * scene (the editor) makes that instead.
   * @return the new scene; null (logged, the current scene kept) before
   *         setup() has given the scenes their backends
   */
  virtual StandardScene* replaceScene();

  /** @return whether the game loop goes on */
  inline bool running() const { return m_running; }

  /**
   * What its scenes are made with: the render backend's renderer and asset
   * store, and the worker pool their jobs share.
   * @return them; null before setup()
   */
  inline const SceneBackends* sceneBackends() const
  {
    return m_backends ? &*m_backends : nullptr;
  }

  /** @return the game's scenes */
  inline SceneManager& sceneManager() { return m_sceneManager; }

  /**
   * Whether the current scene gets this frame's input. Always, by default; a
   * host that embeds the game (the editor) passes it on only while the game's
   * view has focus.
   * @return whether it does
   */
  inline virtual bool sceneReceivesInput() const { return true; }

  /**
   * Whether the scene gets mouse presses and the wheel (on top of
   * sceneReceivesInput()). Always, by default; the editor passes them on only
   * while the pointer is over the game's view, so scrolling another panel
   * doesn't zoom the game's camera. Releases always get through, so a drag
   * that ends outside doesn't leave a button held.
   * @return whether it does
   */
  inline virtual bool sceneReceivesMouse() const { return true; }

  /**
   * Where the current scene is drawn. The whole window, by default; a host that
   * draws it into part of its UI (the editor's viewport) says where.
   * @return the view
   */
  virtual SceneView sceneView() const;

  /**
   * The process's scriptable objects, for the host that runs the game (the
   * editor, the player): where they're found and the meshes their fields name,
   * an edited asset to read again, and clearing them before a game module is
   * unloaded. Game code reads them through the `assets()` facility instead.
   * @return them
   */
  static ScriptableObjects& scriptableObjects();

  /**
   * The asset catalogue scenes load assets by id from (null for none). Without
   * one, playScene() opens gameFolder()/assets read-only, as a shipped game
   * needs; a host with its own (the editor's read-write one) sets it here.
   * @param database the catalogue
   */
  void setAssetDatabase(const AssetDatabase* database);

  /** @return the game's window (null in a host without one) */
  inline SDL_Window* window() const { return m_window.window(); }

private:
  // Act on quit() and loadScene() calls, after the frame's updates.
  void applyRequests();
  // After a frame: the state trace's due work, then whether the run ends by
  // itself (RunLimits).
  void checkRun();
  // One pass of the game loop (input, update, render), its errors handed to
  // onFatalError.
  void frame();
  // A quit, a close or a window change in an SDL event: acted on.
  void handleWindowEvent(const SDL_Event& event);
  // A headless or limited run's last line: its exit code and when it ended.
  void logRunEnd();
  // Every SDL event offered to the console, ImGui, the game and the
  // development keys, then the window and the frame's input.
  void pollEvents(bool console);
  // The frame's input: the platform's events (none when headless), then the
  // scene and the game get it.
  void processInput();
  void render();
  // Updates the stamp a fixed-frame log's lines take, as a frame begins.
  void stampLog();
  void update(double deltaTime);
  // While the window is minimized, waits for something to happen instead of
  // drawing frames no one sees (never under a fixed frame time). True if it's
  // still minimized: the loop skips the frame.
  bool waitWhileMinimized();

  // The game's own command-line arguments (setRunOptions()).
  std::vector<std::string> m_arguments;
  // The shipped game's own assets/ catalogue, opened by playScene().
  std::optional<AssetDatabase> m_assetDatabase;
  std::unique_ptr<IRenderBackend> m_backend;
  // What its scenes are made with (from setup()): the active render
  // backend's renderer and asset store, and m_jobWorkers.
  std::optional<SceneBackends> m_backends;
  // A scene was played: let go of the assets it doesn't use after its first
  // frame (see AssetStore::collectUnused()).
  bool m_collectUnusedAssets = false;
  DevTools m_devTools;
  int m_exitCode = exitCodes::PASSED;
  FrameClock m_frameClock;
  bool m_headless = false;
  InputPump m_input;
  // The one pool every scene's background jobs run on (from setup());
  // declared before the scenes, so it outlives them.
  std::unique_ptr<WorkerPool> m_jobWorkers;
  // How its scenes' jobs run in a deterministic run; none: normally.
  std::optional<JobSystem::LockstepTiming> m_lockstep;
  // What a fixed-frame log's lines are stamped with, read by any thread
  // that logs (see setFixedFrameTime()).
  std::atomic<uint64_t> m_logFrame{0};
  std::atomic<double> m_logGameTime{0.0};
  std::atomic<double> m_logRealTime{0.0};
  // Whether this game set the log's clock.
  bool m_logStamped = false;
  // Set in the first scene played (setRunOptions()), then forgotten.
  std::vector<SceneOverride> m_overrides;
  // How the profiler runs (setRunOptions()), set up in setup().
  profiling::Settings m_profiling;
  bool m_quitRequested = false;
  std::optional<std::filesystem::path> m_requestedScene;
  // When the run ends by itself.
  RunLimits m_runLimits;
  bool m_running = false;
  SceneManager m_sceneManager;
  // The run's state trace and dumps.
  StateTrace m_stateTrace;
  GameWindow m_window;
  // The real threads its scenes' jobs run on; 0: JobSystem::workerThreads().
  unsigned m_workerThreads = 0;
};

} // namespace sfs
