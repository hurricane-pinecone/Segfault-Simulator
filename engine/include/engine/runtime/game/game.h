#pragma once

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/ecs/registry.h"
#include "engine/runtime/console/devConsole.h"
#include "engine/runtime/input/input.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/sceneManager/sceneManager.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <SDL_events.h>
#include <SDL_rect.h>
#include <SDL_stdinc.h>
#include <SDL_video.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace sfs
{

class ScriptableObjects;
class StandardScene;

const double TARGET_FPS = 165.0;
const double FRAME_TIME = 1.0 / TARGET_FPS;

// The longest a frame's update steps the game: a longer frame (a stall, a
// breakpoint, dragging the window) counts as this long, so nothing jumps.
const double MAX_FRAME_TIME = 0.1;

class Game
{
public:
  Game() = default;
  virtual ~Game() = default;

  bool init(int windowWidth, int windowHeight);
  void setup();
  void run();
  void tick();
  void destroy();

  // Show/hide the debug overlay (stats, engine render controls, and the
  // per-scene / app debug panels). Native debug builds only -- the overlay is
  // compiled out elsewhere, so these are harmless no-ops there. Intended to be
  // driven live (e.g. a Lua command or a key).
  void setDebugUiVisible(bool visible) { m_debugUiVisible = visible; }
  void toggleDebugUi() { m_debugUiVisible = !m_debugUiVisible; }
  bool isDebugUiVisible() const { return m_debugUiVisible; }

  /**
   * Development keys, for trying things out while a game is made: F8 switches
   * the scene to the project's next visual style (Shift+F8: the one before;
   * see cycleVisualStyle()). On in debug builds and in the editor's Play; a
   * release game has them only when exported as a development build (its
   * game.json says "development": true), so a shipped game never does.
   */
  void setDevKeys(bool on) { m_devKeys = on; }
  bool devKeys() const { return m_devKeys; }

  // --- For game code (scripts reach the game through Scene::game()) --------

  /** End the game once this frame is done. In the editor, this stops Play. */
  void quit() { m_quitRequested = true; }

  /**
   * Switch to another scene file once this frame is done, e.g.
   * "scenes/level2.scene" (relative to the game's folder: the project in the
   * editor, the export folder in a shipped game). The current scene and its
   * scripts are destroyed, then the new one's scripts start.
   */
  void loadScene(const std::filesystem::path& scene)
  {
    m_requestedScene = scene;
  }

  // The game's window. Inside the editor the window is the editor's, so these
  // are ignored there (logged once).
  void setWindowTitle(const std::string& title);
  void setFullscreen(bool fullscreen);
  bool isFullscreen() const;
  void setWindowSize(int width, int height);
  glm::ivec2 windowSize() const { return {windowWidth, windowHeight}; }
  /**
   * The window's size in pixels: windowSize() on most screens, more on a
   * high-DPI one where the system counts window sizes in points. What the
   * scene draws at, and what its mouse positions are in.
   */
  glm::ivec2 pixelSize() const { return {m_pixelWidth, m_pixelHeight}; }

  /**
   * Wait for the display before showing each frame (vsync, the default in a
   * shipped game: no tearing, and no faster than the screen shows), or show
   * frames as soon as they're drawn. Takes effect at once.
   */
  void setVsync(bool vsync);
  /** At most this many frames a second (0: no cap beyond vsync's). */
  void setMaxFrameRate(double framesPerSecond)
  {
    m_maxFrameRate = framesPerSecond > 0.0 ? framesPerSecond : 0.0;
  }
  double maxFrameRate() const { return m_maxFrameRate; }

  /**
   * Where the current scene is drawn: an OS window (by SDL window id) and a
   * rectangle in it, in window pixels. Mouse positions given to the scene are
   * relative to the rectangle's top-left corner.
   */
  struct SceneView
  {
    Uint32 windowId = 0;
    SDL_Rect rect{0, 0, 0, 0};
  };

protected:
  virtual void onInit(){};
  virtual void onSetup(){};
  virtual void onProcessInput(const Input& input){};
  // Every SDL event, as it's polled (before the game's own input handling),
  // e.g. for files dropped onto the window.
  virtual void onEvent(const SDL_Event& event){};
  virtual void onUpdate(double deltaTime){};
  virtual void onRender(){};
  // App-level debug UI, drawn inside the engine's ImGui frame (native debug
  // builds only) alongside the per-scene debug UI.
  virtual void onDebugUI(){};
  virtual void onDestroy() = 0;

  /**
   * Create the render backend the game runs on. The default is the first one
   * the program offers (RenderBackends: a player registers the engine's, see
   * registerWebGpuBackend()); a game can return any backend of its own.
   */
  virtual std::unique_ptr<IRenderBackend> makeRenderBackend();

  /**
   * Whether the current scene gets this frame's input. Always, by default; a
   * host that embeds the game (the editor) passes it on only while the game's
   * view has focus.
   */
  virtual bool sceneReceivesInput() const { return true; }

  /**
   * Whether the scene gets mouse presses and the wheel (on top of
   * sceneReceivesInput()). Always, by default; the editor passes them on only
   * while the pointer is over the game's view, so scrolling another panel
   * doesn't zoom the game's camera. Releases always get through, so a drag
   * that ends outside doesn't leave a button held.
   */
  virtual bool sceneReceivesMouse() const { return true; }

  /**
   * Where the current scene is drawn. The whole window, by default; a host that
   * draws it into part of its UI (the editor's viewport) says where.
   */
  virtual SceneView sceneView() const;

  /** Carry out quit(). By default the game loop ends. */
  virtual void onQuit() { isRunning = false; }

  /**
   * The window's close button was pressed (or the OS asked the program to
   * quit). Return false to keep running, e.g. to ask about unsaved changes
   * first (the editor). By default the game loop ends.
   */
  virtual bool onCloseRequested() { return true; }

  /**
   * The game can't go on: an uncaught exception or fatal error (see
   * fatalError()) in a frame, or the graphics device was lost. By default:
   * logged, said in a message box (a shipped game has no console), and the
   * game loop ends. A host may handle it its own way (the editor stops Play).
   */
  virtual void onFatalError(const std::string& message);

  /**
   * Carry out loadScene(), between frames. By default, playScene() (logging a
   * failure); a host overrides it to handle failure its own way.
   */
  virtual void onLoadScene(const std::filesystem::path& scene);

  /**
   * Replace the current scene with a scene file (relative to gameFolder()) and
   * start it: a fresh scene from replaceScene(), then StandardScene::play.
   * Needs a renderer.
   *
   * @return false (logged) if it can't
   */
  bool playScene(const std::filesystem::path& scene);

  /** The folder scene file paths are relative to (the game's folder). */
  virtual std::filesystem::path gameFolder() const
  {
    return std::filesystem::current_path();
  }

  /**
   * The asset catalogue scenes load assets by id from (null for none). Without
   * one, playScene() opens gameFolder()/assets read-only, as a shipped game
   * needs; a host with its own (the editor's read-write one) sets it here.
   */
  void setAssetDatabase(const AssetDatabase* database);

  /**
   * The process's scriptable objects, for the host that runs the game (the
   * editor, the player): where they're found and the meshes their fields name,
   * an edited asset to read again, and clearing them before a game module is
   * unloaded. Game code reads them through the `assets()` facility instead.
   * @return them
   */
  static ScriptableObjects& scriptableObjects();

  /**
   * Destroy the current scene and create the new, current one a scene file is
   * played into. A plain StandardScene by default; a host with its own kind of
   * scene (the editor) makes that instead.
   */
  virtual StandardScene& replaceScene();

  /** Whether the window belongs to the game (not when it runs in the editor).
   */
  virtual bool ownsWindow() const { return true; }

  // The active render backend, for a game that needs its concrete type (e.g. to
  // hand a WebGPU device to a scene's systems).
  IRenderBackend* renderBackend() const { return m_backend.get(); }

protected:
  SceneManager sceneManager;
  bool isRunning = false;
  int windowWidth;
  int windowHeight;
  // Owned by the render backend; cached here for input/event routing.
  SDL_Window* window = nullptr;

private:
  void processInput();
  void update(double deltaTime);
  void render();

  // One pass of the game loop (input, update, render), its errors handed to
  // onFatalError.
  void frame();

  // Read the window's size in pixels (pixelSize()) after it changed.
  void updatePixelSize();

  // Desktop: while the window is minimized, wait for something to happen
  // instead of drawing frames no one sees. True if it waited.
  bool waitWhileMinimized();

  // Desktop: sleep out the rest of the frame under setMaxFrameRate().
  void capFrameRate(Uint64 frameStart);

  // Act on quit() and loadScene() calls, after the frame's updates.
  void applyRequests();

  // True (logging once) if game code may change the window.
  bool canChangeWindow();

  // Whether the active Lua VM (if any) has opted into the dev console.
  bool devConsoleEnabled() const;

private:
  Uint64 previousTime;
  Input input;

  int m_pixelWidth = 0;
  int m_pixelHeight = 0;
  double m_maxFrameRate = 0.0;
  // A scene was played: let go of the assets it doesn't use after its first
  // frame (see AssetStore::collectUnused()).
  bool m_collectUnusedAssets = false;

  bool m_debugUiVisible = true;
#ifdef NDEBUG
  bool m_devKeys = false;
#else
  bool m_devKeys = true;
#endif

  // A development key (see setDevKeys()) was pressed: act on it. True if it
  // was one.
  bool handleDevKey(const SDL_Event& event);

  bool m_quitRequested = false;
  std::optional<std::filesystem::path> m_requestedScene;
  bool m_windowChangeLogged = false;

  std::unique_ptr<IRenderBackend> m_backend;
  // The renderer and asset store the active render backend supplies
  // (SceneBackends); non-owning.
  SceneBackends* m_backends = nullptr;
  // The shipped game's own assets/ catalogue, opened by playScene().
  std::optional<AssetDatabase> m_assetDatabase;

  // Backtick-toggled Lua console, drawn over the frame (native builds only).
  DevConsole m_console;
};

} // namespace sfs
