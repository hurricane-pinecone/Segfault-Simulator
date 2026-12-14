#pragma once

#include <engine/core/assets/prefabRef.h>
#include <engine/core/ecs/service.h>
#include <engine/core/util/random.h>
#include <engine/runtime/systems/raycastHit3D.h>
#include "data/Events.h"
#include "data/GoreSpec.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <array>
#include <vector>

namespace rotgut
{

/**
 * What bodies coming apart look and sound like: blood spraying from every
 * hit, marking the body where it's hit and the walls and cars behind it, and
 * splashed on the ground behind, parts flying off and lying where
 * they land, stumps that bleed on, the dead left to bleed out where they
 * come to rest (BleedOut), and a body blown into lumps. All of it from the
 * scene's GoreSpec (Settings::gore).
 */
class GoreService : public sfs::Service
{
protected:
  void create() override;

private:
  // Marks the body a shot hit, on the bone nearest the hit, and the first
  // wall or car behind it within the spec's reach.
  void markHit(const GoreSpec& gore, const ZombieShotEvent& shot);
  void onLimbSevered(const LimbSeveredEvent& severed);
  void onZombieKilled(const ZombieKilledEvent& killed);
  void onZombieShot(const ZombieShotEvent& shot);
  // Lays a splash on the ground from `from`, thrown along `direction`,
  // `scale` times the spec's size.
  void splash(const GoreSpec& gore,
              const glm::vec2& from,
              const glm::vec2& direction,
              float scale);
  // Lays one of `looks` on the ground at `at`, `size` across, welling up
  // over `spreadTime` seconds (0: at once), as `gore` has stains look.
  void stain(const GoreSpec& gore,
             const std::vector<BloodStain>& looks,
             const glm::vec2& at,
             float rotation,
             float size,
             float spreadTime);
  // Throws a gib out from `at`, along `direction`.
  void throwGib(const sfs::PrefabRef& prefab,
                const glm::vec3& at,
                const glm::vec3& direction,
                float force);

  // A frame's hits behind a shot, nearest first (the body's own first).
  std::array<sfs::RaycastHit3D, 8> m_hits;
  sfs::random::Stream m_random;
};

} // namespace rotgut
