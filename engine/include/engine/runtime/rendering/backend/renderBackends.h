#pragma once

#include "engine/runtime/rendering/backend/iRenderBackend.h"

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

/**
 * The render backends a program can run on, by name: the engine's ("webgpu",
 * see registerWebGpuBackend(), which runs on Vulkan, Direct3D 12, Metal or,
 * on machines without them, OpenGL; "null", see registerNullRenderBackend(),
 * for a run with no screen) and any of a program's own. A game's manifest
 * names the one it prefers; if that one can't start (no driver for it), Game
 * tries the others that show a picture, in the order they were added.
 */
class RenderBackends
{
public:
  using Factory = std::function<std::unique_ptr<IRenderBackend>()>;

  /** Offer a backend (replacing any of the same name). */
  static void add(std::string name, Factory make);

  /** A new backend of that name; null if there's none. */
  static std::unique_ptr<IRenderBackend> make(std::string_view name);

  /** Every backend's name, in the order added. */
  static std::vector<std::string> names();

  /**
   * Starts a backend: the one given, or if it can't start here (no driver
   * for it), the first other that shows a picture and can, in the order they
   * were added. SDL's video is started for each that needs it. One that
   * shows nothing (IRenderBackend::headless()) is never a stand-in for one
   * that does, and a headless one that fails isn't replaced.
   * @param preferred the backend wanted (null: none, the others are tried)
   * @param title the window's title
   * @param width the window's width, in points
   * @param height the window's height, in points
   * @return the started backend; null (logged) if none could start
   */
  static std::unique_ptr<IRenderBackend>
  start(std::unique_ptr<IRenderBackend> preferred,
        const char* title,
        int width,
        int height);

private:
  // Starts one backend, SDL's video first unless it's headless.
  static bool
  startOne(IRenderBackend& backend, const char* title, int width, int height);
};

} // namespace sfs
