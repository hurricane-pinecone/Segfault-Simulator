#include "engine/runtime/facilities/cameras.h"

#include "absentBackend.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/rendering/camera.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/systems/cameraSystem.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <atomic>
#include <optional>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_cameraWarned{false};
std::atomic<bool> s_renderWarned{false};
} // namespace

EntityView Cameras::active() const
{
  const CameraSystem* cameras = cameraBackend();
  return cameras ? cameras->activeCamera() : Entity{};
}

Cameras Cameras::in(Registry* registry)
{
  if (!registry)
    return Cameras(nullptr, nullptr);

  return Cameras(registry->tryGetSystem<CameraSystem>(),
                 registry->tryGetSystem<RenderSystem>());
}

const Camera& Cameras::rendered() const
{
  static const Camera none;
  const RenderSystem* render = renderBackend();
  return render ? render->camera() : none;
}

Ray Cameras::screenRay(const glm::vec2& pixel) const
{
  const RenderSystem* render = renderBackend();
  return render ? render->screenRay(pixel) : Ray{};
}

void Cameras::shake(const Entity& camera,
                    float strength,
                    float duration,
                    float decay) const
{
  CameraSystem::shake(camera, strength, duration, decay);
}

void Cameras::shake(float strength, float duration, float decay) const
{
  if (const CameraSystem* cameras = cameraBackend())
    CameraSystem::shake(cameras->activeCamera(), strength, duration, decay);
}

std::optional<glm::vec2> Cameras::worldToScreen(const glm::vec3& point) const
{
  const RenderSystem* render = renderBackend();
  return render ? render->worldToScreen(point) : std::nullopt;
}

CameraSystem* Cameras::cameraBackend() const
{
  if (!m_cameras)
    warnAbsent(s_cameraWarned, "cameras", "CameraSystem");

  return m_cameras;
}

RenderSystem* Cameras::renderBackend() const
{
  if (!m_render)
    warnAbsent(s_renderWarned, "cameras", "RenderSystem");

  return m_render;
}

} // namespace sfs::facility
