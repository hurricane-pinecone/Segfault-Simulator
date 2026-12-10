#pragma once

#include "engine/runtime/rendering/backend/renderTarget.h"
#include "engine/runtime/rendering/iRenderer.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <SDL_events.h>
#include <SDL_video.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string_view>

namespace sfs
{

struct SceneBackends;

/**
 * The platform window, the graphics context and the per-frame lifecycle a
 * Game draws through. One concrete backend per graphics API (WebGPU), and
 * NullRenderBackend for a run with no screen. Game owns one and drives it;
 * scenes never touch it: they reach drawing through the SceneBackends it
 * supplies.
 */
class IRenderBackend
{
public:
  virtual ~IRenderBackend() = default;

  /**
   * Starts a frame: acquires the window's picture and clears it (WebGPU with
   * SFS_LATE_ACQUIRE, and in a browser: later, once the scene's offscreen
   * passes are submitted).
   * @param width the window's width, in pixels
   * @param height the window's height, in pixels
   */
  virtual void beginFrame(int width, int height) = 0;

  /**
   * A picture for a tool to show, from tightly packed 8-bit RGBA, top row
   * first. A backend without tools returns null.
   * @param size its size, in pixels
   * @param rgba its pixels
   * @return the picture, or null
   */
  inline virtual std::unique_ptr<IImage>
  createImage(glm::ivec2 size, std::span<const uint8_t> rgba)
  {
    (void)size;
    (void)rgba;
    return nullptr;
  }

  /**
   * Another renderer on this backend's device, for previews drawn apart from
   * the scene (the editor's). A backend without tools returns null.
   * @param shadowMapResolution its sun shadow map's size, in pixels
   * @return the renderer, or null
   */
  inline virtual std::unique_ptr<IRenderer>
  createRenderer(uint32_t shadowMapResolution)
  {
    (void)shadowMapResolution;
    return nullptr;
  }

  /**
   * An offscreen picture to draw into and show in a tool's panel. A backend
   * without tools returns null, and the tool shows less (no viewport panel,
   * previews or thumbnails).
   * @return the target, or null
   */
  inline virtual std::unique_ptr<IRenderTarget> createRenderTarget()
  {
    return nullptr;
  }

  /**
   * Whether the graphics device was lost (a driver crash or update, the GPU
   * removed): nothing more can be drawn. Game checks after each frame.
   * @return whether it was lost
   */
  inline virtual bool deviceLost() const { return false; }

  /**
   * Draws one frame of `renderer` (one of createRenderer()'s) into `target`
   * (one of createRenderTarget()'s): `draw` runs its beginFrame(), draws and
   * endFrame().
   * @param target where it's drawn
   * @param renderer what draws it
   * @param draw the frame's drawing
   */
  inline virtual void drawInto(IRenderTarget& target,
                               IRenderer& renderer,
                               const std::function<void()>& draw)
  {
    (void)target;
    (void)renderer;
    (void)draw;
  }

  /** Ends the frame: shows the window's picture. */
  virtual void endFrame() = 0;

  /**
   * Whether it shows nothing to anyone: no window, display, input or sound,
   * as NullRenderBackend (Unreal's `-nullrhi`, Godot's headless display
   * server). Game then starts no video or audio, reads no input, shows no
   * error dialogs and never begins or ends a frame on it; the scene's render
   * pass still runs, on a renderer that's headless too
   * (IRenderer::headless()).
   * @return whether it's headless
   */
  inline virtual bool headless() const { return false; }

  /** @return whether ImGui runs on it; the debug overlay needs it */
  inline virtual bool imguiAvailable() const { return false; }

  /** Starts ImGui's frame. Nothing on a backend without ImGui. */
  inline virtual void imguiNewFrame() {}

  /**
   * Hands ImGui an SDL event. Nothing on a backend without ImGui.
   * @param event the event
   */
  inline virtual void imguiProcessEvent(const SDL_Event& event) { (void)event; }

  /** Draws ImGui's frame. Nothing on a backend without ImGui. */
  inline virtual void imguiRenderDrawData() {}

  /**
   * Creates the window and the graphics context and device. SDL's video is
   * started before this runs, unless the backend is headless().
   * @param title the window's title
   * @param width the window's width, in points
   * @param height the window's height, in points
   * @return false (logged) if it can't run here
   */
  virtual bool init(const char* title, int width, int height) = 0;

  /**
   * @return its name among RenderBackends ("webgpu", "null", ...), for logs
   *         and settings
   */
  inline virtual std::string_view name() const { return {}; }

  /**
   * The window's size changed: the picture follows it.
   * @param width its width, in pixels
   * @param height its height, in pixels
   */
  virtual void onResize(int width, int height) = 0;

  /**
   * The renderer and asset store this backend offers scenes, built by init()
   * and owned by the backend until shutdown().
   * @return them; null before init()
   */
  virtual SceneBackends* sceneBackends() = 0;

  /**
   * Draws the scene into `target` (one of createRenderTarget()'s) instead of
   * the window, which then only shows ImGui. Nothing on a backend without
   * tools.
   * @param target where it's drawn; null: back to the window
   */
  inline virtual void setSceneTarget(IRenderTarget* target) { (void)target; }

  /**
   * Waits for the display when presenting (vsync): no tearing, and no faster
   * than the screen shows. Before init() or any time after; it takes effect
   * from the next frame.
   * @param vsync whether to wait
   */
  inline virtual void setVsync(bool vsync) { (void)vsync; }

  /** Lets go of the device and the window, after the scenes have gone. */
  virtual void shutdown() = 0;

  /** @return the SDL window, for the input Game routes; null without one */
  virtual SDL_Window* window() const = 0;
};

} // namespace sfs
