#include "systems/PropSystem.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/facilities/prefabs.h>
#include <engine/runtime/systems/collisionWorld3D.h>
#include "components/Companion.h"
#include "components/Explosive.h"
#include "components/Survivor.h"
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/Random.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <random>

namespace rotgut
{

namespace
{
// Tries for a clear spot before waiting for the next.
constexpr int TRIES = 8;
// How much room one needs, metres.
constexpr float ROOM = 0.7f;

// Whether `at` lies on the cleared tile.
bool inside(const glm::vec3& at, const TileClearedEvent& cleared)
{
  return at.x >= cleared.lo.x && at.x < cleared.hi.x && at.y >= cleared.lo.y &&
         at.y < cleared.hi.y;
}
} // namespace

void PropSystem::create()
{
  m_random = runRandom();
  registerComponent<Scattered>();
  registerComponent<sfs::TransformComponent>();
  events().on<TileClearedEvent>(this, &PropSystem::onTileCleared);
}

void PropSystem::update(double deltaTime)
{
  const ArenaSpec* arena = assets().find<ArenaSpec>("arena");

  if (!arena || arena->props.empty())
    return;

  m_nextIn -= static_cast<float>(deltaTime);

  if (m_nextIn > 0.0f ||
      static_cast<int>(getEntities<Scattered>().size()) >= arena->mostProps)
    return;

  m_nextIn = arena->propEvery;
  glm::vec2 player{0.0f};

  for (auto [entity, transform] :
       registry->query<sfs::With<Survivor>, const sfs::TransformComponent>())
    if (!entity.hasComponent<Companion>())
      player = glm::vec2(transform.position);

  std::uniform_real_distribution<float> away(
      arena->propClearance, std::max(arena->propReach, arena->propClearance));
  std::uniform_real_distribution<float> turn(0.0f, glm::two_pi<float>());
  const sfs::CollisionShape3D room{
      sfs::CollisionShape3D::Kind::Sphere, glm::vec3(ROOM), glm::vec3(0.0f)};

  for (int attempt = 0; attempt < TRIES; ++attempt)
  {
    const float heading = turn(m_random);
    const glm::vec2 at =
        player +
        glm::vec2(std::cos(heading), std::sin(heading)) * away(m_random);

    if (physics().overlaps(room,
                           glm::vec3(at, ROOM + 0.05f),
                           glm::quat(1.0f, 0.0f, 0.0f, 0.0f)))
      continue;

    sfs::TransformComponent placed;
    placed.position = glm::vec3(at, 0.0f);
    placed.rotation =
        glm::angleAxis(turn(m_random), glm::vec3(0.0f, 0.0f, 1.0f));
    prefabs().spawn(arena->props[m_random() % arena->props.size()], placed);
    return;
  }
}

void PropSystem::onTileCleared(const TileClearedEvent& cleared)
{
  m_cleared.clear();

  for (auto [entity, transform] :
       getEntities<sfs::With<Scattered>, const sfs::TransformComponent>())
    if (inside(transform.position, cleared))
      m_cleared.push_back(entity);

  for (const sfs::Entity& prop : m_cleared)
    prefabs().despawn(prop);
}

} // namespace rotgut
