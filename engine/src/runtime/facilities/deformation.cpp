#include "engine/runtime/facilities/deformation.h"

#include "absentBackend.h"
#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/rendering/deformation.h"
#include "engine/runtime/systems/deformationSystem.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};
} // namespace

void Deformation::clearRegion(const Entity& ground,
                              std::span<const glm::vec2> polygon) const
{
  if (DeformationSystem* deformation = backend())
    deformation->clearRegion(ground, polygon);
}

void Deformation::clearRegion(const Entity& ground,
                              glm::vec2 low,
                              glm::vec2 high) const
{
  if (DeformationSystem* deformation = backend())
    deformation->clearRegion(ground, low, high);
}

std::optional<float> Deformation::heightAt(const Entity& ground,
                                           glm::vec2 point) const
{
  const DeformationSystem* deformation = backend();
  return deformation ? deformation->heightAt(ground, point) : std::nullopt;
}

Deformation Deformation::in(Registry* registry)
{
  return Deformation(registry ? registry->tryGetSystem<DeformationSystem>()
                              : nullptr);
}

bool Deformation::load(const Entity& ground,
                       std::span<const uint8_t> bytes) const
{
  DeformationSystem* deformation = backend();
  return deformation && deformation->load(ground, bytes);
}

DeformationMap* Deformation::map(const Entity& ground) const
{
  DeformationSystem* deformation = backend();
  return deformation ? deformation->map(ground) : nullptr;
}

float Deformation::offsetAt(const Entity& ground, glm::vec2 point) const
{
  const DeformationSystem* deformation = backend();
  return deformation ? deformation->offsetAt(ground, point) : 0.0f;
}

void Deformation::relax(const Entity& ground, float smooth, float fade) const
{
  if (DeformationSystem* deformation = backend())
    deformation->relax(ground, smooth, fade);
}

void Deformation::relax(const Entity& ground,
                        std::span<const glm::ivec2> tiles,
                        std::span<const glm::vec4> corners) const
{
  if (DeformationSystem* deformation = backend())
    deformation->relax(ground, tiles, corners);
}

std::vector<uint8_t> Deformation::save(const Entity& ground) const
{
  const DeformationSystem* deformation = backend();
  return deformation ? deformation->save(ground) : DeformationMap().save();
}

void Deformation::setContacts(const Entity& ground,
                              DeformerContacts contacts) const
{
  if (DeformationSystem* deformation = backend())
    deformation->setContacts(ground, std::move(contacts));
}

void Deformation::setSoftness(const Entity& ground, float softness) const
{
  if (DeformationSystem* deformation = backend())
    deformation->setSoftness(ground, softness);
}

void Deformation::setSoftness(const Entity& ground,
                              SurfaceSoftness softness) const
{
  if (DeformationSystem* deformation = backend())
    deformation->setSoftness(ground, std::move(softness));
}

void Deformation::stamp(const Entity& ground,
                        glm::vec2 center,
                        float heading,
                        glm::vec2 size,
                        float depth,
                        const std::string& shape) const
{
  if (DeformationSystem* deformation = backend())
    deformation->stamp(ground, center, heading, size, depth, shape);
}

DeformationSystem* Deformation::backend() const
{
  if (!m_deformation)
    warnAbsent(s_warned, "deformation", "DeformationSystem");

  return m_deformation;
}

} // namespace sfs::facility
