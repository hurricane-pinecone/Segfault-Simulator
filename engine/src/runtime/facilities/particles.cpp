#include "engine/runtime/facilities/particles.h"

#include "engine/core/assets/scriptableObject.h"
#include "engine/core/particles/particleEffectAsset.h"
#include "engine/core/particles/particleEngine.h"
#include "engine/runtime/facilities/graphics.h"
#include "engine/runtime/rendering/modules/particleModule.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <string>

namespace sfs::facility
{

namespace
{
// A burst's spawn, its height over the ground it lands on raised to `at`.
ParticleSpawnParams
raised(ParticleSpawnParams spawn, const glm::vec3& at, float ground)
{
  spawn.height += at.z - ground;
  return spawn;
}
} // namespace

bool Particles::available() const { return m_module != nullptr; }

bool Particles::burst(const AssetRef<ParticleEffectAsset>& effect,
                      const glm::vec3& at,
                      const ParticleSpawnParams& spawn,
                      float ground) const
{
  return m_module && !effect.empty() &&
         m_module->spawnBurst(
             effect.asset(), glm::vec2(at), ground, raised(spawn, at, ground));
}

bool Particles::burst(const std::string& effect,
                      const glm::vec3& at,
                      const ParticleSpawnParams& spawn,
                      float ground) const
{
  return m_module &&
         m_module->spawnBurst(
             effect, glm::vec2(at), ground, raised(spawn, at, ground));
}

Particles Particles::in(Registry* registry)
{
  return Particles(Graphics::in(registry).module<ParticleModule>());
}

} // namespace sfs::facility
