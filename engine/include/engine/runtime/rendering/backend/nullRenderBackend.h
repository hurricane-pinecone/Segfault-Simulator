#pragma once

#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/nullRenderer.h"
#include "engine/runtime/sceneManager/scene.h"

#include <SDL_video.h>

#include <memory>
#include <optional>
#include <string_view>

namespace sfs
{

/**
 * The render backend of a run with no screen (a test, a server, a batch
 * job): no window, no graphics device, no frames presented. Scenes get a
 * NullRenderer, which hands out handles and draws nothing, at the window
 * size the game asked for, and an asset store that loads on the CPU. A
 * game on it runs its scenes as a drawn one does, minus the drawing
 * (docs/runtime/headless). Offered as "null" by registerNullRenderBackend();
 * the player picks it with `--headless`.
 *
 * It holds the renderer and the store, made by init() and let go by
 * shutdown(); its frames do nothing.
 */
class NullRenderBackend : public IRenderBackend
{
public:
  void beginFrame(int width, int height) override;
  void endFrame() override;

  /** @return true: it shows nothing */
  inline bool headless() const override { return true; }

  /**
   * Makes the renderer, at the window's size, and the asset store. Never
   * fails.
   * @param title ignored: there's no window
   * @param width the nominal window's width
   * @param height the nominal window's height
   * @return true
   */
  bool init(const char* title, int width, int height) override;

  /** @return "null" */
  inline std::string_view name() const override { return "null"; }

  void onResize(int width, int height) override;
  SceneBackends* sceneBackends() override;
  void shutdown() override;

  /** @return null: there's no window */
  inline SDL_Window* window() const override { return nullptr; }

private:
  std::unique_ptr<AssetStore> m_assetStore;
  std::optional<SceneBackends> m_backends;
  std::unique_ptr<NullRenderer> m_renderer;
};

/** Offers NullRenderBackend among RenderBackends, as "null". */
void registerNullRenderBackend();

} // namespace sfs
