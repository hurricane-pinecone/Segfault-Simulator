#include "engine/runtime/facilities/animation.h"

#include "absentBackend.h"
#include "engine/core/animation/animation.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/runtime/animation/animationSystem.h"

#include <atomic>
#include <string>
#include <string_view>
#include <vector>

namespace sfs::facility
{

namespace
{
std::atomic<bool> s_warned{false};
} // namespace

std::vector<std::string> Animation::clipNames(const EntityView& animator) const
{
  const AnimationSystem* animation = backend();
  return animation
             ? animation->clipNames(detail::EntityAccess::entity(animator))
             : std::vector<std::string>{};
}

const AnimationSet* Animation::clips(const EntityView& animator) const
{
  const AnimationSystem* animation = backend();
  return animation ? animation->clips(detail::EntityAccess::entity(animator))
                   : nullptr;
}

float Animation::getFloat(const EntityView& animator,
                          AnimationName parameter) const
{
  const AnimationSystem* animation = backend();
  return animation ? animation->parameter(
                         detail::EntityAccess::entity(animator), parameter)
                   : 0.0f;
}

Animation Animation::in(Registry* registry)
{
  return Animation(registry ? registry->tryGetSystem<AnimationSystem>()
                            : nullptr);
}

bool Animation::inState(const EntityView& animator, AnimationName state) const
{
  const AnimationSystem* animation = backend();
  return animation &&
         animation->inState(detail::EntityAccess::entity(animator), state);
}

float Animation::length(const EntityView& animator, std::string_view clip) const
{
  const AnimationSystem* animation = backend();
  return animation
             ? animation->length(detail::EntityAccess::entity(animator), clip)
             : 0.0f;
}

void Animation::play(const Entity& animator,
                     std::string_view clip,
                     float fade) const
{
  if (AnimationSystem* animation = backend())
    animation->play(animator, clip, fade);
}

void Animation::restart(const Entity& animator) const
{
  if (AnimationSystem* animation = backend())
    animation->restart(animator);
}

void Animation::setBool(const Entity& animator,
                        AnimationName parameter,
                        bool value) const
{
  if (AnimationSystem* animation = backend())
    animation->setParameter(animator, parameter, value ? 1.0f : 0.0f);
}

void Animation::setFloat(const Entity& animator,
                         AnimationName parameter,
                         float value) const
{
  if (AnimationSystem* animation = backend())
    animation->setParameter(animator, parameter, value);
}

void Animation::trigger(const Entity& animator, AnimationName parameter) const
{
  if (AnimationSystem* animation = backend())
    animation->setParameter(animator, parameter, 1.0f);
}

AnimationSystem* Animation::backend() const
{
  if (!m_animation)
    warnAbsent(s_warned, "animation", "AnimationSystem");

  return m_animation;
}

} // namespace sfs::facility
