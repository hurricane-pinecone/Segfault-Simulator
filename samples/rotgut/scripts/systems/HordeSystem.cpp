#include "systems/HordeSystem.h"

#include <engine/core/assets/prefabRef.h>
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
#include "components/Leader.h"
#include "components/Zombie.h"
#include "data/ArenaSpec.h"
#include "data/Events.h"
#include "data/Placement.h"
#include "data/RunState.h"
#include "data/Settings.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

#include <algorithm>
#include <optional>
#include <tuple>
#include <vector>

namespace rotgut
{

namespace
{
// Zombies brought in one update at most, so a surge doesn't land at once.
constexpr int MOST_A_STEP = 4;
// Tries for a clear spot before waiting for the next update.
constexpr int TRIES = 6;
// How wide a surge's side is, radians either way.
constexpr float SURGE_SPREAD = 0.5f;
// How much room a zombie needs where it comes in, metres.
constexpr float ROOM = 0.5f;

} // namespace

void HordeSystem::create()
{
  m_random = sfs::random::Stream::named("horde");
  registry->addSceneData<Horde>();
  events().on<TileClearedEvent>(this, &HordeSystem::onTileCleared);
  events().on<ZombieKilledEvent>(this, &HordeSystem::onZombieKilled);
}

void HordeSystem::update(double deltaTime)
{
  Horde* horde = registry->sceneData<Horde>();
  const RunState* run = registry->sceneData<const RunState>();
  const Settings* settings = registry->sceneData<const Settings>();
  const ArenaSpec* arena = settings ? settings->arena.get() : nullptr;

  if (!horde || !run || !arena || run->phase != RunPhase::Playing)
    return;

  if (!horde->started)
  {
    horde->started = true;
    horde->surgeIn = arena->surgeEvery;
    send(RunStartedEvent{});
  }

  const float dt = static_cast<float>(deltaTime);
  const float minutes = run->time / 60.0f;

  // A surge: warned of, then it pours in from one side.
  const float before = horde->surgeIn;
  horde->surgeIn -= dt;

  if (before > arena->surgeWarning && horde->surgeIn <= arena->surgeWarning)
    send(HordeSurgeEvent{std::max(horde->surgeIn, 0.0f)});

  if (horde->surgeIn <= 0.0f)
  {
    horde->surging += arena->surgeSize + arena->surgeGrowth * horde->surges;
    horde->surgeFrom = sfs::math::randomAngle(m_random);
    horde->surgeIn += arena->surgeEvery;
    ++horde->surges;
  }

  const auto leaders =
      registry->query<sfs::With<Leader>, const sfs::TransformComponent>();
  const glm::vec2 player =
      leaders.empty()
          ? glm::vec2(0.0f)
          : glm::vec2(leaders.front()
                          .getComponent<const sfs::TransformComponent>()
                          ->position);

  // A surge comes on top of the most alive at once, up to the cap.
  const int most = std::min(
      arena->maxAliveCap,
      arena->maxAlive + static_cast<int>(arena->maxAliveGrowth * minutes));
  const int limit = horde->surging > 0 ? arena->maxAliveCap : most;
  horde->nextIn -= dt;

  for (int made = 0; made < MOST_A_STEP && horde->nextIn <= 0.0f; ++made)
  {
    if (horde->alive >= limit)
    {
      horde->nextIn = 0.0f;
      break;
    }

    const bool surge = horde->surging > 0;
    const float rate =
        surge ? arena->surgeRate
              : arena->spawnRate + arena->spawnRateGrowth * minutes;

    if (!spawn(*arena,
               *horde,
               player,
               minutes,
               surge ? &horde->surgeFrom : nullptr))
      break;

    horde->surging = std::max(horde->surging - 1, 0);
    horde->nextIn += 1.0f / std::max(rate, 0.1f);
  }
}

void HordeSystem::onTileCleared(const TileClearedEvent& cleared)
{
  // The living left far behind go with their tile; the dead are remains.
  m_cleared.clear();

  for (auto [entity, zombie, transform] :
       registry->query<const Zombie, const sfs::TransformComponent>())
    if (zombie.state != ZombieState::Dead &&
        covers(cleared, transform.position))
      m_cleared.push_back(entity);

  Horde* horde = registry->sceneData<Horde>();

  for (const sfs::Entity& zombie : m_cleared)
  {
    prefabs().despawn(zombie);

    if (horde)
      horde->alive = std::max(horde->alive - 1, 0);
  }
}

void HordeSystem::onZombieKilled(const ZombieKilledEvent&)
{
  if (Horde* horde = registry->sceneData<Horde>())
    horde->alive = std::max(horde->alive - 1, 0);
}

const sfs::PrefabRef* HordeSystem::pick(const ArenaSpec& arena, float minutes)
{
  const float roll = sfs::math::random01(m_random);
  const auto from = [&](const std::vector<sfs::PrefabRef>& kind)
  { return &kind[sfs::math::randomIndex(m_random, kind.size())]; };
  float share = 0.0f;

  // The rarer kinds first, each its share once its time has come.
  for (const auto& [kind, since, part] :
       {std::tuple{&arena.brutes, arena.brutesFrom, arena.bruteShare},
        std::tuple{&arena.bloaters, arena.bloatersFrom, arena.bloaterShare},
        std::tuple{&arena.runners, arena.runnersFrom, arena.runnerShare}})
  {
    if (kind->empty() || minutes < since)
      continue;

    share += part;

    if (roll < share)
      return from(*kind);
  }

  return arena.zombies.empty() ? nullptr : from(arena.zombies);
}

bool HordeSystem::spawn(const ArenaSpec& arena,
                        Horde& horde,
                        const glm::vec2& player,
                        float minutes,
                        const float* angle)
{
  const sfs::PrefabRef* prefab = pick(arena, minutes);

  if (!prefab)
    return false;

  // Within the surge's spread of its heading, or anywhere round; standing
  // room among what doesn't move.
  const auto draw = [&]
  {
    const float heading =
        angle ? *angle + sfs::math::randomRange(
                             m_random, -SURGE_SPREAD, SURGE_SPREAD)
              : sfs::math::randomAngle(m_random);
    const float away =
        sfs::math::randomRange(m_random, arena.spawnNear, arena.spawnFar);
    return player + sfs::math::directionOf(heading) * away;
  };
  const std::optional<glm::vec2> at = findClearSpot(
      physics(), draw, TRIES, ROOM, 0.9f, {.dynamicBodies = false});

  if (!at)
    return false;

  sfs::TransformComponent placed;
  placed.position = glm::vec3(*at, 0.0f);
  const sfs::Entity zombie = prefabs().spawn(*prefab, placed);

  if (!zombie.isValid())
    return false;

  if (Zombie* made = zombie.getComponent<Zombie>())
    made->pace = (1.0f + arena.speedGrowth * minutes) *
                 sfs::math::randomRange(m_random, 0.85f, 1.2f);

  ++horde.alive;
  return true;
}

} // namespace rotgut
