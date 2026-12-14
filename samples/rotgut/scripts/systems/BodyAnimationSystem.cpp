#include "systems/BodyAnimationSystem.h"

#include <engine/core/animation/animationName.h>
#include <engine/core/components/animatorComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/runtime/facilities/animation.h>
#include "components/BodyAnimation.h"
#include "components/Dead.h"
#include "components/Knockback.h"
#include "components/Survivor.h"
#include "components/Zombie.h"
#include "data/ZombieSpec.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

namespace rotgut
{

namespace
{

// Slower than this, m/s, it's standing still.
constexpr float STILL = 0.15f;

// The body controller's parameters and its attack state.
constexpr sfs::AnimationName ATTACKING = sfs::animationName("attacking");
constexpr sfs::AnimationName ATTACK_PACE = sfs::animationName("attackPace");
constexpr sfs::AnimationName CRAWLING = sfs::animationName("crawling");
constexpr sfs::AnimationName CRAWL_PACE = sfs::animationName("crawlPace");
constexpr sfs::AnimationName DEAD = sfs::animationName("dead");
constexpr sfs::AnimationName GET_UP_BACK = sfs::animationName("getUpBack");
constexpr sfs::AnimationName GET_UP_FRONT = sfs::animationName("getUpFront");
constexpr sfs::AnimationName MOVING = sfs::animationName("moving");
constexpr sfs::AnimationName WALK_PACE = sfs::animationName("walkPace");

} // namespace

void BodyAnimationSystem::create() { registerComponent<BodyAnimation>(); }

void BodyAnimationSystem::update(double)
{
  const sfs::facility::Animation animation = this->animation();

  for (auto [entity, body] : getEntities<BodyAnimation>())
  {
    if (!body.rig.isValid())
      body.rig = sfs::hierarchy::findDescendant<sfs::AnimatorComponent>(entity);

    const sfs::Entity& rig = body.rig;

    if (!rig.hasComponent<sfs::AnimatorComponent>())
      continue;

    const bool dead =
        entity.hasComponent<Dead>() || entity.hasComponent<Downed>();
    animation.setBool(rig, DEAD, dead);

    if (dead)
      continue;

    // Knocked flat: limp (physics has it) until it gets up, from its back or
    // its front.
    if (const KnockedDown* fallen = entity.getComponent<const KnockedDown>())
    {
      const bool rising = fallen->stage == FallStage::GettingUp;

      if (rising && !body.gettingUp)
        animation.trigger(rig, fallen->faceDown ? GET_UP_FRONT : GET_UP_BACK);

      body.gettingUp = rising;
      continue;
    }

    body.gettingUp = false;
    const auto* zombie = entity.getComponent<const Zombie>();
    const bool attacking = zombie && zombie->state == ZombieState::Attacking;
    const bool crawling = zombie && zombie->state == ZombieState::Crawling;
    animation.setBool(rig, ATTACKING, attacking);
    animation.setBool(rig, CRAWLING, crawling);

    // A swing lands once a pass (its "hit" marker): played at the pace that
    // gives its spec's blows a second.
    if (attacking)
      if (const float swing = animation.length(rig, "Attack"); swing > 0.0f)
        animation.setFloat(rig,
                           ATTACK_PACE,
                           swing / zombie->spec.getOrDefault().attackInterval);

    const auto* rigid = entity.getComponent<const sfs::RigidBody3DComponent>();
    const float speed = rigid ? glm::length(glm::vec2(rigid->velocity)) : 0.0f;
    const bool moving = speed > STILL;
    animation.setBool(rig, MOVING, moving);

    // Standing, its gait keeps the pace it had.
    if (moving)
      animation.setFloat(
          rig,
          crawling ? CRAWL_PACE : WALK_PACE,
          speed / (crawling ? body.crawlStride : body.walkStride));
  }
}

} // namespace rotgut
