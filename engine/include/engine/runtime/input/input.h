#pragma once

#include "engine/runtime/input/gamepadInput.h"
#include "engine/runtime/input/keyboardInput.h"
#include "engine/runtime/input/mouseInput.h"

namespace sfs
{

class Input
{
public:
  /**
   * The gamepad used last, or an empty slot that reads as untouched when none
   * is plugged in: gamepads().current(), for a game with one player.
   * @return the pad
   */
  const Gamepad& gamepad() const;

  /** @return every gamepad plugged in, by slot */
  const GamepadInput& gamepads() const;

  /** @return every gamepad plugged in, to feed them (the engine's input) */
  GamepadInput& gamepads();

  const KeyboardInput& keyboard() const;
  KeyboardInput& keyboard();
  MouseInput& mouse();
  const MouseInput& mouse() const;

  /** Reads the keyboard's and the gamepads' state (once a frame, after its
   * events). */
  void update();

private:
  GamepadInput gamepadInput;
  KeyboardInput keyboardInput;
  MouseInput mouseInput;
};

} // namespace sfs
