#include "engine/runtime/rendering/backend/nullRenderBackend.h"

#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/rendering/backend/renderBackends.h"
#include "engine/runtime/rendering/nullRenderer.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_int2.hpp>

#include <memory>

namespace sfs
{

void NullRenderBackend::beginFrame(int /*width*/, int /*height*/) {}

void NullRenderBackend::endFrame() {}

bool NullRenderBackend::init(const char* /*title*/, int width, int height)
{
  m_renderer = std::make_unique<NullRenderer>(glm::ivec2(width, height));
  m_assetStore = std::make_unique<AssetStore>();
  m_backends.emplace(
      SceneBackends{.assetStore = *m_assetStore, .renderer = m_renderer.get()});
  return true;
}

void NullRenderBackend::onResize(int width, int height)
{
  if (m_renderer)
    m_renderer->setViewportSize({width, height});
}

SceneBackends* NullRenderBackend::sceneBackends()
{
  return m_backends ? &*m_backends : nullptr;
}

void NullRenderBackend::shutdown()
{
  m_backends.reset();
  m_assetStore.reset();
  m_renderer.reset();
}

void registerNullRenderBackend()
{
  RenderBackends::add(
      "null", [] { return std::make_unique<NullRenderBackend>(); });
}

} // namespace sfs
