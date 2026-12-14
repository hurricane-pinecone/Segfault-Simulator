#include "systems/KnockdownSystem.h"

#include <engine/core/animation/animationName.h>
#include <engine/core/components/characterController3DComponent.h>
#include <engine/core/components/ragdollComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/math/angles.h>
#include <engine/core/math/approach.h>
#include <engine/runtime/animation/animationMarkerEvent.h>
#include <engine/runtime/facilities/physics3D.h>
#include "components/Knockback.h"
#include "components/Mover.h"
#include "components/Ragdolled.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/Body.h"
#include "data/Events.h"
#include "data/Throw.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>

namespace rotgut
{

namespace
{
// Shoved this hard, m/s, a body goes down.
constexpr float KNOCKDOWN = 5.0f;
// A stagger: the fastest it throws a body back, how quickly that dies away
// (a second's share), and how long it lasts for each m/s, at most.
constexpr float MAX_STAGGER = 6.0f;
constexpr float STAGGER_DRAG = 7.0f;
constexpr float STAGGER_PER_SPEED = 0.08f;
constexpr float LONGEST_STAGGER = 0.6f;
// A fall: how much of the shove throws the whole body and the part struck,
// and how much it lifts.
constexpr float BODY_SHARE = 0.8f;
constexpr float PART_SHARE = 0.5f;
constexpr float LIFT = 0.35f;
// How long it lies at least and at most, and how slow its middle must be to
// count as come to rest.
constexpr float LIE_LEAST = 1.2f;
constexpr float LIE_MOST = 4.0f;
constexpr float AT_REST = 0.4f;
// A get-up's end (its clip's "up" marker), and the longest one waits for it
// in case its clip has none.
constexpr sfs::AnimationName UP = sfs::animationName("up");
constexpr float GETTING_UP_MOST = 5.0f;
// How hard a fall is felt, for each m/s of the shove.
constexpr float FELT_PER_SPEED = 0.04f;
} // namespace

void KnockdownSystem::create()
{
  registerComponent<Shove>();
  m_markers = consumer<sfs::AnimationMarkerEvent>();
}

void KnockdownSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  // The shoves this step: a stagger, a fall, or more throw for one down.
  m_done.clear();

  for (auto [entity, shove] : getEntities<const Shove>())
  {
    m_done.push_back(entity);
    const Zombie* zombie = entity.getComponent<const Zombie>();

    if (zombie && zombie->state == ZombieState::Dead)
      continue;

    if (entity.hasComponent<KnockedDown>())
    {
      if (entity.getComponent<const KnockedDown>()->stage == FallStage::Lying)
        throwRagdoll(entity,
                     shove.point,
                     shove.velocity * BODY_SHARE,
                     shove.velocity * PART_SHARE);

      continue;
    }

    const float speed = glm::length(shove.velocity);
    const Survivor* survivor = entity.getComponent<const Survivor>();
    // (A survivor bleeding out is down already.)
    const bool standing =
        zombie ? zombie->ready
               : survivor && survivor->alive && survivor->bleeding <= 0.0f;

    if (standing && speed >= KNOCKDOWN && ragdollOf(entity).isValid())
    {
      knockDown(entity, shove);
      continue;
    }

    auto* body = entity.getComponent<sfs::CharacterController3DComponent>();

    if (!body)
      continue;

    glm::vec2 back(shove.velocity);
    const float flat = glm::length(back);

    if (flat < 1e-3f)
      continue;

    back *= std::min(flat, MAX_STAGGER) / flat;
    const float left = std::min(STAGGER_PER_SPEED * flat, LONGEST_STAGGER);
    const bool reeling = entity.hasComponent<Staggered>();

    if (!reeling)
      entity.addComponent<Staggered>();

    Staggered& staggered = *entity.getComponent<Staggered>();
    staggered.left = std::max(staggered.left, left);
    body->velocity = (reeling ? body->velocity : glm::vec2(0.0f)) + back;
  }

  for (const sfs::Entity& entity : m_done)
    entity.removeComponent<Shove>();

  // Staggering bodies slow, then find their feet.
  m_done.clear();

  for (auto [entity, staggered, body] :
       registry->query<Staggered, sfs::CharacterController3DComponent>())
  {
    staggered.left -= dt;
    body.velocity =
        sfs::math::damp(body.velocity, glm::vec2(0.0f), STAGGER_DRAG, dt);

    if (staggered.left <= 0.0f)
    {
      body.velocity = glm::vec2(0.0f);
      m_done.push_back(entity);
    }
  }

  for (const sfs::Entity& entity : m_done)
    entity.removeComponent<Staggered>();

  // The fallen lie, then get up.
  m_done.clear();

  for (auto [entity, fallen, ragdolled] :
       registry->query<KnockedDown, const Ragdolled>())
  {
    fallen.time += dt;

    if (fallen.stage == FallStage::GettingUp)
    {
      if (fallen.time >= GETTING_UP_MOST)
        m_done.push_back(entity);

      continue;
    }

    const bool still =
        ragdolled.middle.isValid() &&
        glm::length(physics().velocity(ragdolled.middle)) < AT_REST;

    if ((fallen.time >= LIE_LEAST && still) || fallen.time >= LIE_MOST)
      if (!standUp(entity, fallen))
        m_done.push_back(entity);
  }

  // Up on its feet, as its get-up clip says.
  for (auto [rig, marker] : m_markers.read())
  {
    if (marker.marker != UP)
      continue;

    const sfs::Entity entity = sfs::hierarchy::findAncestor<KnockedDown>(rig);
    const KnockedDown* fallen = entity.getComponent<const KnockedDown>();

    if (fallen && fallen->stage == FallStage::GettingUp)
      m_done.push_back(entity);
  }

  for (const sfs::Entity& entity : m_done)
    entity.removeComponent<KnockedDown>();
}

void KnockdownSystem::knockDown(const sfs::Entity& body, const Shove& shove)
{
  body.addComponent<KnockedDown>();
  body.removeComponent<Staggered>();

  // It looks nowhere while it's down: its facing stays as it fell.
  if (auto* mover = body.getComponent<Mover>())
    mover->look = glm::vec2(0.0f);

  // Its capsule leaves the world while it lies: in no one's way, its ragdoll
  // has it.
  if (auto* walker = body.getComponent<sfs::CharacterController3DComponent>())
  {
    walker->enabled = false;
    walker->velocity = glm::vec2(0.0f);
  }

  ragdollOf(body).getComponent<sfs::RagdollComponent>()->simulating = true;
  const float speed = glm::length(shove.velocity);
  const glm::vec3 thrown =
      shove.velocity +
      glm::vec3(0.0f, 0.0f, LIFT * glm::length(glm::vec2(shove.velocity)));
  throwRagdoll(body, shove.point, thrown * BODY_SHARE, thrown * PART_SHARE);
  send(HeavyImpactEvent{std::clamp(speed * FELT_PER_SPEED, 0.2f, 0.6f)});
}

bool KnockdownSystem::standUp(const sfs::Entity& entity, KnockedDown& fallen)
{
  const sfs::Entity ragdoll = ragdollOf(entity);
  const Ragdolled* ragdolled = entity.getComponent<const Ragdolled>();
  const sfs::Entity torso = ragdolled ? ragdolled->middle : sfs::Entity();

  if (ragdoll.isValid())
    ragdoll.getComponent<sfs::RagdollComponent>()->simulating = false;

  stillRagdoll(entity);

  // (Turned back on, it stands where its transform is set below.)
  if (auto* walker = entity.getComponent<sfs::CharacterController3DComponent>())
  {
    walker->enabled = true;
    walker->velocity = glm::vec2(0.0f);
  }

  if (!torso.isValid())
    return false;

  // Set down where its middle lies, facing along its body: its feet ahead
  // lying on its back (the get-up clip has it so), its head lying on its
  // front.
  const glm::mat4 lying = sfs::hierarchy::worldMatrix(torso);
  const glm::vec3 spine = glm::vec3(lying[2]);
  fallen.faceDown = glm::vec3(lying[0]).z < 0.0f;
  const sfs::Entity hips = sfs::hierarchy::parentOf(torso);
  const glm::vec3 middle =
      sfs::hierarchy::worldPosition(hips.isValid() ? hips : torso);

  if (auto* placed = entity.getComponent<sfs::TransformComponent>())
    placed->position = glm::vec3(glm::vec2(middle), placed->position.z);

  glm::vec2 ahead = glm::vec2(fallen.faceDown ? spine : -spine);
  const Mover* mover = entity.getComponent<const Mover>();

  if (glm::length(ahead) > 1e-3f && mover && mover->facing.isValid())
    if (auto* facing = mover->facing.getComponent<sfs::TransformComponent>())
      facing->rotation = sfs::math::yawRotation(sfs::math::headingOf(ahead));

  // Legless, a zombie drags itself on from where it lies.
  if (const Zombie* zombie = entity.getComponent<const Zombie>())
    if (!has(*zombie, Part::LegL) || !has(*zombie, Part::LegR))
      return false;

  fallen.stage = FallStage::GettingUp;
  fallen.time = 0.0f;
  return true;
}

} // namespace rotgut
