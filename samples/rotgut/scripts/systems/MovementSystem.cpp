#include "systems/MovementSystem.h"

#include <engine/core/components/characterController3DComponent.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/math/angles.h>
#include "components/Mover.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/scalar_constants.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

namespace rotgut
{

namespace
{
// Slower than this, m/s, it's standing still.
constexpr float STILL = 0.15f;

} // namespace

void MovementSystem::create()
{
  registerComponent<Mover>();
  registerComponent<sfs::CharacterController3DComponent>();
}

void MovementSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [mover, body] :
       getEntities<Mover, const sfs::CharacterController3DComponent>()
           .components())
  {
    const glm::vec2 going = body.velocity;
    const glm::vec2 drift =
        glm::length(going) > STILL ? going : glm::vec2(0.0f);
    const glm::vec2 way = glm::length(mover.look) > 1e-3f ? mover.look : drift;
    auto* facing = mover.facing.getComponent<sfs::TransformComponent>();

    if (!facing || glm::length(way) <= 1e-3f)
      continue;

    const float heading =
        sfs::math::moveTowardsAngle(sfs::math::yawOf(facing->rotation),
                                    sfs::math::headingOf(way),
                                    mover.turnRate * dt);
    facing->rotation = sfs::math::yawRotation(heading);
  }
}

} // namespace rotgut
