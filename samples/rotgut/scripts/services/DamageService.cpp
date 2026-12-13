#include "services/DamageService.h"

#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/hierarchy/hierarchy.h>
#include "components/Mover.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/Events.h"
#include "data/ZombieSpec.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/matrix.hpp>

#include <cstddef>
#include <cstdlib>

namespace rotgut
{

namespace
{
// Where a standing body's parts are, up its middle, in metres from its feet
// (makeArt.py's rig).
constexpr float NECK_HEIGHT = 1.58f;
constexpr float WAIST_HEIGHT = 0.95f;
constexpr float SHOULDER_WIDTH = 0.21f;
} // namespace

void DamageService::create()
{
  events().on<ZombieShotEvent>(this, &DamageService::onZombieShot);
}

void DamageService::kill(const sfs::Entity& zombie,
                         Zombie& body,
                         const ZombieShotEvent& shot,
                         bool explode)
{
  const ZombieSpec& spec = body.spec.getOrDefault();
  const glm::vec3 position = sfs::hierarchy::worldMatrix(zombie)[3];
  body.state = ZombieState::Dead;
  send(ZombieKilledEvent{zombie,
                         position,
                         shot.point,
                         shot.direction,
                         shot.damage,
                         explode,
                         spec.burstRadius,
                         spec.burstDamage,
                         spec.coins,
                         spec.xp});

  // Blown apart, every part flies.
  if (!explode)
    return;

  for (int part = 0; part < PART_COUNT; ++part)
    if (severable(static_cast<Part>(part)) &&
        has(body, static_cast<Part>(part)))
      sever(zombie, body, static_cast<Part>(part), shot.direction, 2.5f);
}

void DamageService::onZombieShot(const ZombieShotEvent& shot)
{
  Zombie* body = shot.zombie.getComponent<Zombie>();

  if (!body || !body->ready)
    return;

  // Dead already, it's only thrown further.
  if (body->state == ZombieState::Dead)
  {
    if (!shot.fire)
      send(CorpseShotEvent{
          shot.zombie, shot.point, shot.direction, shot.damage});

    return;
  }

  const ZombieSpec& spec = body->spec.getOrDefault();
  const Mover* mover = shot.zombie.getComponent<const Mover>();

  if (!mover)
    return;

  // (A fallen one's limb was hit: that part, wherever it lies.)
  Part part = shot.part >= 0 && shot.part < PART_COUNT
                  ? static_cast<Part>(shot.part)
                  : partHit(*body, mover->facing, shot.point);
  // A heavy gun's critical hit tears limbs off and bodies apart.
  const bool tearing = shot.crit && shot.dismembers;
  // How far past dead it takes to blow the body apart, and what can.
  const float overkill = spec.overkill * shot.overkill;
  const bool bursting = tearing || shot.overkill < 1.0f;

  // A shot where a part used to be goes into the body, as does one into a
  // limb that's taken all it can from a shot that can't take it off.
  const bool limb = part != Part::Head && part != Part::Torso;

  if (!has(*body, part) ||
      (limb && !tearing &&
       body->health[static_cast<std::size_t>(part)] <= 0.0f))
    part = Part::Torso;

  float& health = body->health[static_cast<std::size_t>(part)];
  health -= shot.damage;

  if (part == Part::Torso)
  {
    if (health <= 0.0f)
      kill(shot.zombie,
           *body,
           shot,
           (bursting && health < -overkill) || spec.burstRadius > 0.0f);

    return;
  }

  // Parts take some of the body with them.
  body->health[static_cast<std::size_t>(Part::Torso)] -= shot.damage * 0.25f;

  if (health > 0.0f)
    return;

  if (part == Part::Head)
  {
    // A crit pops the head, bursting it when it's far past what it could
    // take; otherwise they drop where they stand.
    if (shot.crit)
      sever(shot.zombie,
            *body,
            part,
            shot.direction,
            health < -spec.overkill ? 2.0f : 1.0f);

    kill(shot.zombie, *body, shot, spec.burstRadius > 0.0f);
    return;
  }

  if (tearing)
    sever(shot.zombie, *body, part, shot.direction, 1.0f);
}

Part DamageService::partHit(const Zombie& body,
                            const sfs::Entity& facing,
                            const glm::vec3& point)
{
  // Where it hit, in the body's own frame (it faces +X, its feet at 0).
  const glm::vec3 local = glm::inverse(sfs::hierarchy::worldMatrix(facing)) *
                          glm::vec4(point, 1.0f);

  // Face down with no legs: the head leads, the rest is body.
  if (body.state == ZombieState::Crawling)
    return local.x > 0.7f ? Part::Head : Part::Torso;

  if (local.z > NECK_HEIGHT)
    return Part::Head;

  if (local.z < WAIST_HEIGHT)
    return local.y > 0.0f ? Part::LegL : Part::LegR;

  // The arms reach out in front, or hang at the sides.
  if (local.x > 0.16f || std::abs(local.y) > SHOULDER_WIDTH)
    return local.y > 0.0f ? Part::ArmL : Part::ArmR;

  return Part::Torso;
}

void DamageService::sever(const sfs::Entity& zombie,
                          Zombie& body,
                          Part part,
                          const glm::vec3& direction,
                          float force)
{
  sfs::Entity& node = body.parts[static_cast<std::size_t>(part)];

  if (!node.isValid())
    return;

  const glm::vec3 joint = sfs::hierarchy::worldMatrix(node)[3];
  const auto* placed = node.getComponent<const sfs::TransformComponent>();
  send(LimbSeveredEvent{zombie,
                        part,
                        joint,
                        sfs::hierarchy::parentOf(node),
                        placed ? placed->position : glm::vec3(0.0f),
                        direction,
                        force});
  destroyEntity(node);
  node = {};
}

} // namespace rotgut
