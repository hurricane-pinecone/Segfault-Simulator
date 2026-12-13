#include "systems/MovementSystem.h"

#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace rotgut
{

namespace
{
// Slower than this, m/s, it's standing still.
constexpr float STILL = 0.15f;

float yawOf(const glm::quat& rotation)
{
  const glm::vec3 ahead = rotation * glm::vec3(1.0f, 0.0f, 0.0f);
  return std::atan2(ahead.y, ahead.x);
}

// The shortest turn from one heading to another, in (-pi, pi].
float turnBetween(float from, float to)
{
  float turn = std::fmod(to - from, glm::two_pi<float>());

  if (turn > glm::pi<float>())
    turn -= glm::two_pi<float>();
  else if (turn <= -glm::pi<float>())
    turn += glm::two_pi<float>();

  return turn;
}
} // namespace

void MovementSystem::create()
{
  registerComponent<Mover>();
  registerComponent<sfs::RigidBody3DComponent>();
}

void MovementSystem::update(double deltaTime)
{
  const float dt = static_cast<float>(deltaTime);

  for (auto [entity, mover, body] :
       getEntities<Mover, const sfs::RigidBody3DComponent>())
  {
    if (!mover.facing.isValid() && !findFacing(entity, mover))
      continue;

    const glm::vec2 going(body.velocity);
    const glm::vec2 way = glm::length(mover.look) > 1e-3f ? mover.look
                          : glm::length(going) > STILL    ? going
                                                          : glm::vec2(0.0f);
    auto* facing = mover.facing.getComponent<sfs::TransformComponent>();

    if (!facing || glm::length(way) <= 1e-3f)
      continue;

    const float yaw = yawOf(facing->rotation);
    const float step = std::clamp(turnBetween(yaw, std::atan2(way.y, way.x)),
                                  -mover.turnRate * dt,
                                  mover.turnRate * dt);
    facing->rotation = glm::angleAxis(yaw + step, glm::vec3(0.0f, 0.0f, 1.0f));
  }
}

bool MovementSystem::findFacing(const sfs::Entity& entity, Mover& mover)
{
  for (const sfs::Entity node : sfs::hierarchy::descendants(entity))
  {
    const auto* name = node.getComponent<const sfs::NameComponent>();

    if (name && name->name == "Facing")
    {
      mover.facing = node;
      return true;
    }
  }

  return false;
}

} // namespace rotgut
