#include "systems/BloodTrailSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/math/angles.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/graphics.h>
#include <engine/runtime/rendering/modules/decalModule.h>
#include "components/BloodTrail.h"
#include "data/GoreSpec.h"
#include "data/Random.h"
#include "data/Stains.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>

namespace rotgut
{

void BloodTrailSystem::create()
{
  m_random = runRandom();
  registerComponent<BloodTrail>();
  registerComponent<sfs::TransformComponent>();
}

void BloodTrailSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);
  static const GoreSpec fallback;
  const GoreSpec* found = assets().find<GoreSpec>("gore");
  const GoreSpec& gore = found ? *found : fallback;
  auto* decals = graphics().module<sfs::DecalModule>();

  for (auto [trail, transform] :
       getEntities<BloodTrail, const sfs::TransformComponent>().components())
  {
    if (trail.left <= 0.0f)
      continue;

    trail.left -= dt;
    const glm::vec2 here(transform.position);

    if (!trail.started)
    {
      trail.lastMark = here;
      trail.started = true;
      continue;
    }

    const glm::vec2 way = here - trail.lastMark;
    const float length = glm::length(way);

    if (length < gore.trailSpacing)
      continue;

    // Long enough to overlap the last, from where that one ended.
    if (decals)
      layStain(*decals,
               gore,
               gore.smears,
               (here + trail.lastMark) * 0.5f,
               sfs::math::headingOf(way),
               glm::vec2(length * 1.6f, gore.trailWidth),
               0.0f,
               m_random,
               std::clamp(trail.left / 8.0f, 0.25f, 1.0f));

    trail.lastMark = here;
  }
}

} // namespace rotgut
