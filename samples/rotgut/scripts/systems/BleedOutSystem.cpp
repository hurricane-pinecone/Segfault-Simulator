#include "systems/BleedOutSystem.h"

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/rendering/modules/decalModule.h>
#include "components/BleedOut.h"
#include "data/GoreSpec.h"
#include "data/Random.h"
#include "data/Stains.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <random>

namespace rotgut
{

namespace
{
// Slower than this, m/s, its middle has come to rest.
constexpr float AT_REST = 0.3f;
// It's given this long to start falling before it counts as at rest.
constexpr float FALLING = 0.4f;
// Seconds after which it bleeds out wherever it is.
constexpr float LONGEST = 2.5f;
} // namespace

void BleedOutSystem::create()
{
  m_random = runRandom();
  registerComponent<BleedOut>();
}

void BleedOutSystem::update(double deltaTime)
{
  static const GoreSpec fallback;
  const GoreSpec* found = assets().find<GoreSpec>("gore");
  const GoreSpec& gore = found ? *found : fallback;
  auto* decals = graphics().module<sfs::DecalModule>();
  std::uniform_real_distribution<float> turn(0.0f, 6.2831853f);

  for (auto [entity, bleed] : getEntities<BleedOut>())
  {
    bleed.waited += static_cast<float>(deltaTime);
    const sfs::Entity middle = bleed.middle.isValid() ? bleed.middle : entity;
    const bool still = bleed.waited >= FALLING &&
                       glm::length(physics().velocity(middle)) < AT_REST;

    if (!still && bleed.waited < LONGEST)
      continue;

    if (decals)
      layStain(*decals,
               gore,
               gore.pools,
               glm::vec2(sfs::hierarchy::worldPosition(middle)),
               turn(m_random),
               glm::vec2(gore.poolSize),
               gore.poolSpread,
               m_random);

    m_bled.push_back(entity);
  }

  for (const sfs::Entity& entity : m_bled)
    entity.removeComponent<BleedOut>();

  m_bled.clear();
}

} // namespace rotgut
