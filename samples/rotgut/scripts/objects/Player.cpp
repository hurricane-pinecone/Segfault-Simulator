#include "objects/Player.h"

#include <engine/core/components/rigidBody3DComponent.h>
#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/input/input.h>
#include <engine/runtime/input/keyboardInput.h>
#include "components/Knockback.h"
#include "components/Survivor.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

namespace rotgut
{

void Player::onProcessInput(const sfs::Input& input)
{
  const Survivor* survivor = entity().getComponent<const Survivor>();
  auto* body = entity().getComponent<sfs::RigidBody3DComponent>();

  // Reeling from a blow, their legs don't carry them (KnockdownSystem).
  if (!survivor || !body || !survivor->alive ||
      entity().hasComponent<Staggered>())
    return;

  const sfs::KeyboardInput& keys = input.keyboard();

  // The camera looks along +X: up the screen is +X, left is +Y.
  glm::vec2 move = autoWalk;
  move.x +=
      keys.keyHeld(sfs::Key::W) || keys.keyHeld(sfs::Key::Up) ? 1.0f : 0.0f;
  move.x -=
      keys.keyHeld(sfs::Key::S) || keys.keyHeld(sfs::Key::Down) ? 1.0f : 0.0f;
  move.y +=
      keys.keyHeld(sfs::Key::A) || keys.keyHeld(sfs::Key::Left) ? 1.0f : 0.0f;
  move.y -=
      keys.keyHeld(sfs::Key::D) || keys.keyHeld(sfs::Key::Right) ? 1.0f : 0.0f;

  // A stick's y runs down: pushed up is forward (+X), pushed left is +Y.
  const glm::vec2 stick = input.gamepad().leftStick();
  move += glm::vec2(-stick.y, -stick.x);
  move = glm::length(move) > 1.0f ? glm::normalize(move) : move;
  body->velocity =
      glm::vec3(move * survivor->speed, physics().velocity(entity()).z);
}

} // namespace rotgut
