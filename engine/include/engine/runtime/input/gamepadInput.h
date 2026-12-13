#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <SDL_gamecontroller.h>
#include <SDL_joystick.h>

#include <array>
#include <cstddef>
#include <string_view>

namespace sfs
{

/**
 * A gamepad's buttons, named by where they are rather than what's printed on
 * them, so one binding means the same on every make of pad: South is Xbox's A,
 * PlayStation's cross and Nintendo's B.
 */
enum class GamepadButton : int
{
  South = SDL_CONTROLLER_BUTTON_A,
  East = SDL_CONTROLLER_BUTTON_B,
  West = SDL_CONTROLLER_BUTTON_X,
  North = SDL_CONTROLLER_BUTTON_Y,
  Back = SDL_CONTROLLER_BUTTON_BACK,
  Guide = SDL_CONTROLLER_BUTTON_GUIDE,
  Start = SDL_CONTROLLER_BUTTON_START,
  LeftStick = SDL_CONTROLLER_BUTTON_LEFTSTICK,
  RightStick = SDL_CONTROLLER_BUTTON_RIGHTSTICK,
  LeftShoulder = SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
  RightShoulder = SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
  DPadUp = SDL_CONTROLLER_BUTTON_DPAD_UP,
  DPadDown = SDL_CONTROLLER_BUTTON_DPAD_DOWN,
  DPadLeft = SDL_CONTROLLER_BUTTON_DPAD_LEFT,
  DPadRight = SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
  Misc = SDL_CONTROLLER_BUTTON_MISC1,
  Paddle1 = SDL_CONTROLLER_BUTTON_PADDLE1,
  Paddle2 = SDL_CONTROLLER_BUTTON_PADDLE2,
  Paddle3 = SDL_CONTROLLER_BUTTON_PADDLE3,
  Paddle4 = SDL_CONTROLLER_BUTTON_PADDLE4,
  Touchpad = SDL_CONTROLLER_BUTTON_TOUCHPAD,
};

/** A gamepad's analogue axes, as SDL's game controller API names them. */
enum class GamepadAxis : int
{
  LeftX = SDL_CONTROLLER_AXIS_LEFTX,
  LeftY = SDL_CONTROLLER_AXIS_LEFTY,
  RightX = SDL_CONTROLLER_AXIS_RIGHTX,
  RightY = SDL_CONTROLLER_AXIS_RIGHTY,
  LeftTrigger = SDL_CONTROLLER_AXIS_TRIGGERLEFT,
  RightTrigger = SDL_CONTROLLER_AXIS_TRIGGERRIGHT,
};

/**
 * One gamepad's state this frame: its buttons (held, pressed and released,
 * with a press shorter than a frame still counted), its sticks with a dead
 * zone, and its triggers. A slot with nothing plugged in reads as untouched.
 */
class Gamepad
{
public:
  /**
   * Starts a frame: the last frame's press events forgotten, and the held
   * state kept as the previous one, for pressed and released.
   */
  void beginFrame();

  /**
   * Whether a button is down now.
   * @param button the button
   * @return true while it's held
   */
  bool buttonHeld(GamepadButton button) const;

  /**
   * Whether a button went down this frame, even if it came up again before
   * the frame's state was read.
   * @param button the button
   * @return true on the frame it was pressed
   */
  bool buttonPressed(GamepadButton button) const;

  /**
   * Whether a button came up this frame.
   * @param button the button
   * @return true on the frame it was let go
   */
  bool buttonReleased(GamepadButton button) const;

  /** @return whether a pad is plugged in to this slot */
  bool connected() const { return m_connected; }

  /**
   * The left stick, with the dead zone taken out: each axis -1 to 1, +x
   * right and +y up (away from the player), no longer than 1.
   * @return the stick's position
   */
  glm::vec2 leftStick() const;

  /** @return the left trigger, 0 (let go) to 1 (pulled all the way) */
  float leftTrigger() const;

  /** @return the pad's name, as its driver gives it (empty when none) */
  std::string_view name() const { return m_name.data(); }

  /**
   * Marks a button as pressed this frame, from its press event, so a tap
   * that ends before the state is read still counts.
   * @param button the button
   */
  void pressButton(GamepadButton button);

  /**
   * The right stick, with the dead zone taken out: each axis -1 to 1, +x
   * right and +y up, no longer than 1.
   * @return the stick's position
   */
  glm::vec2 rightStick() const;

  /** @return the right trigger, 0 (let go) to 1 (pulled all the way) */
  float rightTrigger() const;

  /**
   * Shakes the pad, where it can: its heavy (low-frequency) and light
   * (high-frequency) motors at these strengths for a while. A new call
   * replaces the one running. Nothing happens on a pad without motors, or in
   * an empty slot.
   * @param low the heavy motor's strength, 0 to 1
   * @param high the light motor's strength, 0 to 1
   * @param seconds how long it shakes
   */
  void rumble(float low, float high, float seconds) const;

  /** @return the SDL joystick instance id of the pad in this slot (-1: none) */
  SDL_JoystickID sdlId() const { return m_id; }

  /**
   * Sets an axis's raw value, as the pad reads it.
   * @param axis the axis
   * @param value -1 to 1 for a stick (+y down, as pads report it), 0 to 1 for
   *        a trigger
   */
  void setAxis(GamepadAxis axis, float value);

  /**
   * Sets whether a button is down now.
   * @param button the button
   * @param held whether it's down
   */
  void setButton(GamepadButton button, bool held);

  /**
   * Sets the sticks' dead zone: below the inner radius a stick reads as
   * centred, beyond the outer it reads as all the way, and between the two
   * it's scaled to run smoothly from 0 to 1.
   * @param inner the inner radius, 0 to 1
   * @param outer the outer radius, above inner, up to 1
   */
  void setDeadZone(float inner, float outer);

  /**
   * Puts a pad in this slot, or empties it.
   * @param device the open SDL controller (null in tests, or to empty it)
   * @param id its SDL joystick instance id
   * @param name its name
   * @param connected whether the slot now holds a pad
   */
  void setDevice(SDL_GameController* device,
                 SDL_JoystickID id,
                 std::string_view name,
                 bool connected);

  /** @return whether any button is down or a stick or trigger is moved */
  bool touched() const;

  /** Reads the pad's buttons and axes from SDL (a slot with a device only). */
  void update();

  /** How many buttons a pad can have (GamepadButton's range). */
  static constexpr std::size_t BUTTON_COUNT = SDL_CONTROLLER_BUTTON_MAX;
  /** How many axes a pad can have (GamepadAxis's range). */
  static constexpr std::size_t AXIS_COUNT = SDL_CONTROLLER_AXIS_MAX;

private:
  // A stick's raw axes, dead zone taken out and +y turned up.
  glm::vec2 stick(GamepadAxis x, GamepadAxis y) const;

  std::array<float, AXIS_COUNT> m_axes{};
  bool m_connected = false;
  std::array<bool, BUTTON_COUNT> m_current{};
  SDL_GameController* m_device = nullptr;
  std::array<bool, BUTTON_COUNT> m_downThisFrame{};
  SDL_JoystickID m_id = -1;
  float m_innerDeadZone = 0.125f;
  std::array<char, 64> m_name{};
  float m_outerDeadZone = 0.925f;
  std::array<bool, BUTTON_COUNT> m_previous{};
};

/**
 * The gamepads plugged in: up to four, each in the slot it took when it was
 * plugged in (the first free one) until it's unplugged, so player two stays
 * player two. current() is the pad used last, for a game with one player.
 */
class GamepadInput
{
public:
  /**
   * Opens a pad SDL says was plugged in, into the first free slot.
   * @param deviceIndex SDL's device index, from its "added" event
   */
  void add(int deviceIndex);

  /**
   * Puts a pad in the first free slot (open() does this for a real one).
   * @param device the open SDL controller (null in tests)
   * @param id its SDL joystick instance id
   * @param name its name
   * @return the slot it took, or -1 when all are taken
   */
  int attach(SDL_GameController* device,
             SDL_JoystickID id,
             std::string_view name);

  /** Starts a frame for every pad: see Gamepad::beginFrame(). */
  void beginFrame();

  /** @return how many pads are plugged in */
  std::size_t count() const;

  /**
   * The pad used last (a button pressed or a stick or trigger moved), or the
   * first one plugged in until one is; an empty slot (reading as untouched)
   * when none is.
   * @return the pad
   */
  const Gamepad& current() const;

  /**
   * The pad in a slot.
   * @param slot 0 to MAX_GAMEPADS - 1; past that, an empty slot
   * @return the pad, which reads as untouched when the slot is empty
   */
  const Gamepad& operator[](std::size_t slot) const;

  /**
   * The pad in a slot, to feed it (the engine's input, or a test).
   * @param slot 0 to MAX_GAMEPADS - 1; past that, an empty slot
   * @return the pad
   */
  Gamepad& pad(std::size_t slot);

  /**
   * Marks a button pressed this frame on the pad with this SDL id.
   * @param id the SDL joystick instance id, from the press event
   * @param button the button
   */
  void pressButton(SDL_JoystickID id, GamepadButton button);

  /**
   * Closes and empties the slot of a pad SDL says was unplugged.
   * @param id its SDL joystick instance id, from the "removed" event
   */
  void remove(SDL_JoystickID id);

  /**
   * Sets every slot's sticks' dead zone (see Gamepad::setDeadZone()).
   * @param inner the inner radius, 0 to 1
   * @param outer the outer radius, above inner, up to 1
   */
  void setDeadZone(float inner, float outer);

  /** Reads every pad's state, and notes the one used last. */
  void update();

  /** How many pads are kept at once. */
  static constexpr std::size_t MAX_GAMEPADS = 4;

private:
  // The slot of the pad with this SDL id, or -1.
  int slotOf(SDL_JoystickID id) const;

  int m_current = -1;
  Gamepad m_empty;
  std::array<Gamepad, MAX_GAMEPADS> m_pads{};
};

} // namespace sfs
