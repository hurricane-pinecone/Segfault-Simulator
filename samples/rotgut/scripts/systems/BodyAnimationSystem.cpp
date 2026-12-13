#include "systems/BodyAnimationSystem.h"

#include <engine/core/components/animatorComponent.h>
#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include "components/BodyAnimation.h"
#include "components/Dead.h"
#include "components/Knockback.h"
#include "components/Survivor.h"
#include "components/Zombie.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <string>

namespace rotgut
{

namespace
{
// Slower than this, m/s, it's standing still.
constexpr float STILL = 0.15f;
} // namespace

void BodyAnimationSystem::create() { registerComponent<BodyAnimation>(); }

void BodyAnimationSystem::update(double)
{
  for (auto [entity, animation] : getEntities<BodyAnimation>())
  {
    if (!animation.rig.isValid())
      animation.rig =
          sfs::hierarchy::findDescendant<sfs::AnimatorComponent>(entity);

    auto* animator = animation.rig.getComponent<sfs::AnimatorComponent>();

    if (!animator)
      continue;

    if (entity.hasComponent<Dead>() || entity.hasComponent<Downed>())
    {
      play(*animator, animation.dieClip, false);
      animator->speed = 1.0f;
      continue;
    }

    // Knocked flat: limp (physics has it) until it gets up, from its back or
    // its front, the clip played from its start.
    if (const KnockedDown* fallen = entity.getComponent<const KnockedDown>())
    {
      if (fallen->stage == FallStage::GettingUp)
      {
        const std::string& clip = fallen->faceDown ? animation.getUpFrontClip
                                                   : animation.getUpBackClip;

        // (The same clip ended from a fall before: started again.)
        if (animator->clip != clip ||
            (animator->finished && fallen->time < 0.3f))
        {
          play(*animator, clip, false);
          animator->time = 0.0f;
        }

        animator->speed = 1.0f;
      }

      continue;
    }

    const auto* zombie = entity.getComponent<const Zombie>();

    if (zombie && zombie->state == ZombieState::Attacking &&
        !animation.attackClip.empty())
    {
      play(*animator, animation.attackClip, true);
      animator->speed = 1.0f;
      continue;
    }

    const auto* body = entity.getComponent<const sfs::RigidBody3DComponent>();
    const float speed = body ? glm::length(glm::vec2(body->velocity)) : 0.0f;
    const bool crawling = zombie && zombie->state == ZombieState::Crawling &&
                          !animation.crawlClip.empty();
    const bool moving = speed > STILL;
    const std::string& gait =
        crawling ? animation.crawlClip : animation.walkClip;
    const std::string& clip = moving ? gait : animation.idleClip;

    if (clip.empty())
      continue;

    play(*animator, clip, true);
    const float stride =
        crawling ? animation.crawlStride : animation.walkStride;
    animator->speed = moving ? speed / stride : 1.0f;
  }
}

void BodyAnimationSystem::play(sfs::AnimatorComponent& animator,
                               const std::string& clip,
                               bool loop)
{
  if (animator.clip == clip)
    return;

  animator.clip = clip;
  animator.loop = loop;
  animator.playing = true;
}

} // namespace rotgut
