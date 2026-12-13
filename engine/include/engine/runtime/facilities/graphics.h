#pragma once

#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/rendering/modules/renderModuleHost.h"
#include "engine/runtime/rendering/renderContext.h"
#include "engine/runtime/rendering/renderStats.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_int2.hpp>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace sfs
{

class RenderSystem;
struct TextureData;

namespace facility
{

/**
 * The scene's rendering, as game code uses it (`graphics()` on a System,
 * Service, GameObject or Scene): the render modules (the engine's: grass,
 * deformation, particles, UI...; and a game's own, added here), what the last
 * frame drew, and textures changed as the game runs. A value handle over the
 * scene's RenderSystem, valid for the step that got it: get it where it's
 * used and keep it in no member. A module it gives is valid for this step
 * only too. In a scene that doesn't render its commands do nothing and its
 * queries give empty answers, with one warning a run (available() tells).
 */
class Graphics
{
public:
  /**
   * Adds a render module to the scene's frame: a game's own (its own decals
   * drawn its way). The renderer builds, owns and initialises it; a type is
   * added once (again: the one there, logged).
   * @param args what its constructor takes
   * @return the module, valid for this step; null when the scene doesn't
   *         render
   */
  template <typename TModule, typename... TArgs>
  inline TModule* addModule(TArgs&&... args) const
  {
    RenderModuleHost<RenderContext>* modules = host();
    return modules ? &modules->template withModule<TModule>(
                         std::forward<TArgs>(args)...)
                   : nullptr;
  }

  /** @return whether the scene renders behind this facade */
  inline bool available() const { return m_render != nullptr; }

  /**
   * Whether nothing the scene draws is seen: a headless run (the null render
   * backend, docs/runtime/headless) that doesn't present anyway
   * (IRenderer::presents()), or a scene that doesn't render. For the rare
   * visual work inside a system that does more: a whole system that's only
   * seen is a presentation system (System::presentation()), which a headless
   * scene leaves out by itself. Gameplay must never depend on it. Unlike the
   * other calls, it doesn't warn when the scene doesn't render.
   * @return whether it's headless
   */
  bool headless() const;

  /**
   * The rendering of a registry's scene, as the accessors give it.
   * @param registry the registry (null: none)
   * @return its facade, absent when it has no RenderSystem
   */
  static Graphics in(Registry* registry);

  /**
   * One of the scene's render modules, by type (GrassModule,
   * DeformationModule, ParticleModule, UiModule, or a game's own), valid for
   * this step only: use it now, never keep it.
   * @return the module; null when it isn't added, or the scene doesn't render
   */
  template <typename TModule>
  inline TModule* module() const
  {
    RenderModuleHost<RenderContext>* modules = host();
    return modules ? modules->template module<TModule>() : nullptr;
  }

  /**
   * @return the share of the window's resolution the 3D scene is drawn at
   *         (setRenderScale()'s, or the game's renderScale); 1 when the
   *         scene doesn't render
   */
  float renderScale() const;

  /**
   * Draws the 3D scene at a share of the window's resolution, each way, the
   * UI at the window's own (Unreal's screen percentage): below 1 fewer pixels
   * are shaded, stretched to fill the window; a graphics setting. For every
   * scene, from the next frame.
   * @param scale the share, kept between 0.25 and 2
   */
  void setRenderScale(float scale) const;

  /**
   * Turns temporal anti-aliasing on or off over what the scene and its visual
   * style say (a graphics setting, a development key), or back to theirs.
   * Takes effect from the next frame.
   * @param on whether it's on; nothing: the scene's and its style's
   */
  void setTemporalAntiAliasing(std::optional<bool> on) const;

  /**
   * Switches to a visual style: the next frame draws with it.
   * @param name its name ("asset:<id>" of a .style asset; empty: none)
   * @return whether it's active (true for none); false when the scene doesn't
   *         render
   */
  bool setVisualStyle(std::string_view name) const;

  /** @return what the last frame drew; zeros when the scene doesn't render */
  const RenderStats& stats() const;

  /**
   * @return whether frames are drawn with temporal anti-aliasing (the scene's
   *         setting, its style's, or setTemporalAntiAliasing()'s)
   */
  bool temporalAntiAliasing() const;

  /**
   * Shows a texture's changed pixels (a splat map being painted) on every
   * material using it. Only textures uploaded without mipmaps change.
   * @param texture the texture
   * @param from the changed rectangle's first pixel
   * @param to the pixel past its last
   */
  void updateTexture(const std::shared_ptr<const TextureData>& texture,
                     glm::ivec2 from,
                     glm::ivec2 to) const;

  /**
   * @return the visual style's name ("asset:<id>"; empty: none, or the scene
   *         doesn't render)
   */
  std::string visualStyle() const;

private:
  inline explicit Graphics(RenderSystem* render) : m_render(render) {}

  // The scene's RenderSystem; null (and warned about once) when it doesn't
  // render.
  RenderSystem* backend() const;

  // The RenderSystem, as the host of its modules; null (and warned about
  // once) when the scene doesn't render.
  RenderModuleHost<RenderContext>* host() const;

  RenderSystem* m_render = nullptr;
};

} // namespace facility

inline facility::Graphics System::graphics() const
{
  return facility::Graphics::in(registry);
}

inline facility::Graphics Service::graphics() const
{
  return facility::Graphics::in(m_registry);
}

inline facility::Graphics GameObject::graphics() const
{
  return m_scene ? m_scene->graphics() : facility::Graphics::in(nullptr);
}

inline facility::Graphics Scene::graphics()
{
  return facility::Graphics::in(&m_registry);
}

} // namespace sfs
