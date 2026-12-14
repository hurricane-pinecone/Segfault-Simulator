#include "systems/PropSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/math/angles.h>
#include <engine/core/math/randomDraws.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/facilities/prefabs.h>
#include <engine/runtime/systems/collisionWorld3D.h>
#include "components/Explosive.h"
#include "components/Leader.h"
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/Placement.h"
#include "data/Settings.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

#include <algorithm>
#include <optional>

namespace rotgut
{

namespace
{
// Tries for a clear spot before waiting for the next.
constexpr int TRIES = 8;
// How much room one needs, metres.
constexpr float ROOM = 0.7f;

} // namespace

void PropSystem::create()
{
  m_random = sfs::random::Stream::named("props");
  registerComponent<Scattered>();
  registerComponent<sfs::TransformComponent>();
  events().on<TileClearedEvent>(this, &PropSystem::onTileCleared);
}

void PropSystem::update(double deltaTime)
{
  const Settings* settings = registry->sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;

  if (!arena || arena->props.empty())
    return;

  m_nextIn -= static_cast<float>(deltaTime);

  if (m_nextIn > 0.0f ||
      static_cast<int>(getEntities<Scattered>().size()) >= arena->mostProps)
    return;

  m_nextIn = arena->propEvery;
  const auto leaders =
      registry->query<sfs::With<Leader>, const sfs::TransformComponent>();
  const glm::vec2 player =
      leaders.empty()
          ? glm::vec2(0.0f)
          : glm::vec2(leaders.front()
                          .getComponent<const sfs::TransformComponent>()
                          ->position);

  const auto draw = [&]
  {
    return player + sfs::math::randomInRing(
                        m_random,
                        arena->propClearance,
                        std::max(arena->propReach, arena->propClearance));
  };
  const std::optional<glm::vec2> at =
      findClearSpot(physics(), draw, TRIES, ROOM, ROOM + 0.05f);

  if (!at)
    return;

  sfs::TransformComponent placed;
  placed.position = glm::vec3(*at, 0.0f);
  placed.rotation = sfs::math::yawRotation(sfs::math::randomAngle(m_random));
  prefabs().spawn(
      arena->props[sfs::math::randomIndex(m_random, arena->props.size())],
      placed);
}

void PropSystem::onTileCleared(const TileClearedEvent& cleared)
{
  m_cleared.clear();

  for (auto [entity, transform] :
       getEntities<sfs::With<Scattered>, const sfs::TransformComponent>())
    if (covers(cleared, transform.position))
      m_cleared.push_back(entity);

  for (const sfs::Entity& prop : m_cleared)
    prefabs().despawn(prop);
}

} // namespace rotgut
