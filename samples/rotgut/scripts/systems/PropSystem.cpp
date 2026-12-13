#include "systems/PropSystem.h"

#include "components/Companion.h"
#include "components/Survivor.h"
#include "data/ArenaSpec.h"
#include "data/Random.h"

#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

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
  m_random = runRandom();
  registerComponent<Scattered>();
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

  for (auto [entity, survivor, transform] :
       registry->query<const Survivor, const sfs::TransformComponent>())
    if (!entity.hasComponent<Companion>())
      player = glm::vec2(transform.position);

  std::uniform_real_distribution<float> across(
      -arena->arenaHalf + 1.0f, arena->arenaHalf - 1.0f);
  std::uniform_real_distribution<float> turn(0.0f, glm::two_pi<float>());
  const sfs::CollisionShape3D room{
      sfs::CollisionShape3D::Kind::Sphere, glm::vec3(ROOM), glm::vec3(0.0f)};

  for (int attempt = 0; attempt < TRIES; ++attempt)
  {
    const glm::vec2 at(across(m_random), across(m_random));

    if (glm::distance(at, player) < arena->propClearance ||
        physics().overlaps(room,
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

} // namespace rotgut
