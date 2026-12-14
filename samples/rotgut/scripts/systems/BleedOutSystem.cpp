#include "systems/BleedOutSystem.h"

#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/decals.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/facilities/physics3D.h>
#include "components/BleedOut.h"
#include "data/GoreSpec.h"
#include "data/Settings.h"
#include "data/Stains.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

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
  m_random = sfs::random::Stream::named("bleeding");
  registerComponent<BleedOut>();
}

void BleedOutSystem::update(double deltaTime)
{
  const Settings* settings = registry->sceneData<const Settings>();

  if (!settings)
    return;

  const GoreSpec& gore = settings->gore.getOrDefault();

  for (auto [entity, bleed] : getEntities<BleedOut>())
  {
    bleed.waited += static_cast<float>(deltaTime);
    const sfs::Entity middle = bleed.middle.isValid() ? bleed.middle : entity;
    const bool still = bleed.waited >= FALLING &&
                       glm::length(physics().velocity(middle)) < AT_REST;

    if (!still && bleed.waited < LONGEST)
      continue;

    layStain(decals(),
             gore,
             gore.pools,
             glm::vec2(sfs::hierarchy::worldPosition(middle)),
             sfs::math::randomAngle(m_random),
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
