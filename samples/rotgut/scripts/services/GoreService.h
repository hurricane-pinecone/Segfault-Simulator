#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/ecs/service.h>
#include <engine/runtime/rendering/modules/particleModule.h>
#include "data/Events.h"
#include "data/GoreSpec.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <random>
#include <vector>

namespace rotgut
{

/**
 * What bodies coming apart look and sound like: blood spraying from every
 * hit and splashed on the ground behind, parts flying off and lying where
 * they land, stumps that bleed on, the dead left to bleed out where they
 * come to rest (BleedOut), and a body blown into lumps. All of it from the
 * scene's GoreSpec ("gore").
 */
class GoreService : public sfs::Service
{
protected:
  void create() override;

private:
  void onLimbSevered(const LimbSeveredEvent& severed);
  void onZombieKilled(const ZombieKilledEvent& killed);
  void onZombieShot(const ZombieShotEvent& shot);
  // Registers the blood effects with the particles, the first time they're
  // needed (and there are particles: a headless run has none).
  sfs::ParticleModule* particles();
  // Lays a splash on the ground from `from`, thrown along `direction`,
  // `scale` times the spec's size.
  void splash(const GoreSpec& gore,
              const glm::vec2& from,
              const glm::vec2& direction,
              float scale);
  // Lays one of `looks` on the ground at `at`, `size` across, welling up
  // over `spreadTime` seconds (0: at once).
  void stain(const std::vector<BloodStain>& looks,
             const glm::vec2& at,
             float rotation,
             float size,
             float spreadTime);
  // Throws a gib out from `at`, along `direction`.
  void throwGib(const sfs::PrefabRef& prefab,
                const glm::vec3& at,
                const glm::vec3& direction,
                float force);

  bool m_registered = false;
  std::minstd_rand m_random;
};

} // namespace rotgut
