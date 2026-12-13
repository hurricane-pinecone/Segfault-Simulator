#pragma once

#include <engine/runtime/game/gameObject.h>
#include <engine/runtime/input/input.h>

#include <glm/glm/ext/vector_float2.hpp>

namespace rotgut
{

/**
 * The player: runs on the left stick, WASD or the arrow keys, setting their
 * rigid body's velocity at their Survivor's speed. Their gun is their Gunner
 * (GunnerSystem fires it), their body their Survivor (SurvivorSystem's).
 */
class Player : public sfs::GameObject
{
public:
  /** Test runs: the way they walk on their own, as if a key were held
   *  (+X up the screen); zero for none. */
  glm::vec2 autoWalk{0.0f};

protected:
  void onProcessInput(const sfs::Input& input) override;
};

} // namespace rotgut
