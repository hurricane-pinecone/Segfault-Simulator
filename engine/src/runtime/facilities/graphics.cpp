#include "engine/runtime/facilities/graphics.h"

#include "absentBackend.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/modules/renderModuleHost.h"
#include "engine/runtime/rendering/renderContext.h"
#include "engine/runtime/rendering/renderStats.h"
#include "engine/runtime/rendering/renderSystem.h"

#include <glm/glm/ext/vector_int2.hpp>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};
} // namespace

bool Graphics::headless() const
{
  return !m_render || !m_render->renderer().presents();
}

Graphics Graphics::in(Registry* registry)
{
  return Graphics(registry ? registry->tryGetSystem<RenderSystem>() : nullptr);
}

float Graphics::renderScale() const
{
  RenderSystem* render = backend();
  return render ? render->renderer().renderScale() : 1.0f;
}

void Graphics::setRenderScale(float scale) const
{
  if (RenderSystem* render = backend())
    render->renderer().setRenderScale(scale);
}

void Graphics::setTemporalAntiAliasing(std::optional<bool> on) const
{
  if (RenderSystem* render = backend())
    render->forceTemporalAntiAliasing(on);
}

bool Graphics::setVisualStyle(std::string_view name) const
{
  RenderSystem* render = backend();
  return render && render->setVisualStyle(name);
}

const RenderStats& Graphics::stats() const
{
  static const RenderStats none;
  const RenderSystem* render = backend();
  return render ? render->stats() : none;
}

bool Graphics::temporalAntiAliasing() const
{
  const RenderSystem* render = backend();
  return render && render->effectiveTemporalAntiAliasing();
}

void Graphics::updateTexture(const std::shared_ptr<const TextureData>& texture,
                             glm::ivec2 from,
                             glm::ivec2 to) const
{
  if (RenderSystem* render = backend())
    render->renderer().updateTexture(texture, from, to);
}

std::string Graphics::visualStyle() const
{
  const RenderSystem* render = backend();
  return render ? render->visualStyleName() : std::string();
}

RenderSystem* Graphics::backend() const
{
  if (!m_render)
    warnAbsent(s_warned, "graphics", "RenderSystem");

  return m_render;
}

RenderModuleHost<RenderContext>* Graphics::host() const { return backend(); }

} // namespace sfs::facility
