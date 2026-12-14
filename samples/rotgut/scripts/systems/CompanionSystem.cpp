#include "systems/CompanionSystem.h"

#include <engine/core/components/characterController3DComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/ecs/registry.h>
#include <engine/core/logger/logger.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/facilities/prefabs.h>
#include "components/Companion.h"
#include "components/Gunner.h"
#include "components/Knockback.h"
#include "components/Leader.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/Events.h"
#include "data/RecruitSpec.h"
#include "data/Upgrades.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>

namespace rotgut
{

namespace
{
// Where each companion keeps about the player (x up the screen, y left):
// behind and to the sides, out of the way of where the player looks.
constexpr std::array<glm::vec2, 4> PLACES{{
    {-1.4f, 1.5f},
    {-1.4f, -1.5f},
    {-2.6f, 0.0f},
    {0.6f, 2.2f},
}};
// Near enough their place to stand, metres; past this, they hurry.
constexpr float AT_PLACE = 0.35f;
constexpr float FAR = 6.0f;
// How much faster than their running speed they catch up.
constexpr float CATCH_UP = 1.3f;
// How sharply they ease in to their place: speed per metre away.
constexpr float SETTLE = 3.0f;
// How near a zombie may come before they step away, metres.
constexpr float PERSONAL_SPACE = 1.6f;

// The player: where they stand, if they're alive.
std::optional<glm::vec2> leaderOf(sfs::Registry& registry)
{
  for (auto [survivor, transform] : registry
                                        .query<sfs::With<Leader>,
                                               const Survivor,
                                               const sfs::TransformComponent>()
                                        .components())
    if (survivor.alive)
      return glm::vec2(transform.position);

  return std::nullopt;
}
} // namespace

void CompanionSystem::create()
{
  registerComponent<Companion>();
  registerComponent<Survivor>();
  registerComponent<sfs::TransformComponent>();
  registerComponent<sfs::CharacterController3DComponent>();
  events().on<UpgradeChosenEvent>(this, &CompanionSystem::onUpgradeChosen);
}

void CompanionSystem::update(double)
{
  const std::optional<glm::vec2> leader = leaderOf(*registry);
  const auto zombies =
      registry->query<const Zombie, const sfs::TransformComponent>();

  for (auto [entity, companion, survivor, transform, body] :
       getEntities<const Companion,
                   const Survivor,
                   const sfs::TransformComponent,
                   sfs::CharacterController3DComponent>())
  {
    // Reeling from a blow or knocked flat, their legs don't carry them
    // (KnockdownSystem).
    if (entity.hasComponent<Staggered>() || entity.hasComponent<KnockedDown>())
      continue;

    if (!leader || !survivor.alive || survivor.bleeding > 0.0f)
    {
      body.velocity = glm::vec2(0.0f);
      continue;
    }

    // To their place, easing in, hurrying if left behind.
    const glm::vec2 at(transform.position);
    const glm::vec2 to =
        *leader +
        PLACES[static_cast<std::size_t>(companion.slot) % PLACES.size()] - at;
    const float distance = glm::length(to);
    const float most = survivor.speed * (distance > FAR ? CATCH_UP : 1.0f);
    glm::vec2 move = distance > AT_PLACE
                         ? to / distance * std::min(most, distance * SETTLE)
                         : glm::vec2(0.0f);

    // Away from zombies too near, the nearer the harder.
    for (auto [state, where] : zombies.components())
    {
      if (state.state == ZombieState::Dead)
        continue;

      const glm::vec2 away = at - glm::vec2(where.position);
      const float apart = glm::length(away);

      if (apart < PERSONAL_SPACE && apart > 1e-3f)
        move += away / apart * survivor.speed * (1.0f - apart / PERSONAL_SPACE);
    }

    const float speed = glm::length(move);

    if (speed > most)
      move *= most / speed;

    body.velocity = move;
  }
}

void CompanionSystem::onUpgradeChosen(const UpgradeChosenEvent& chosen)
{
  if (chosen.offer.upgrade != Upgrade::Recruit)
    return;

  const RecruitSpec* recruit = chosen.offer.recruit.get();
  const std::optional<glm::vec2> leader = leaderOf(*registry);

  if (!recruit || recruit->prefab.empty() || !leader)
    return;

  // The first place no one living keeps.
  std::array<bool, PLACES.size()> taken{};

  for (auto [companion, survivor] :
       getEntities<const Companion, const Survivor>().components())
    if (survivor.alive)
      taken[static_cast<std::size_t>(companion.slot) % PLACES.size()] = true;

  std::size_t slot = 0;

  while (slot + 1 < PLACES.size() && taken[slot])
    ++slot;

  sfs::TransformComponent placed;
  placed.position = glm::vec3(*leader + PLACES[slot], 0.0f);
  const sfs::Entity joined = prefabs().spawn(recruit->prefab, placed);

  if (!joined.isValid())
    return;

  if (Companion* companion = joined.getComponent<Companion>())
  {
    companion->recruit = chosen.offer.recruit;
    companion->slot = static_cast<int>(slot);
  }

  if (Survivor* survivor = joined.getComponent<Survivor>())
    survivor->name = recruit->title;

  if (Gunner* gunner = joined.getComponent<Gunner>())
    gunner->weapon = recruit->weapon;

  LOG_INFO("Rotgut: " + recruit->title + " joined");
  send(CompanionJoinedEvent{joined});
}

} // namespace rotgut
