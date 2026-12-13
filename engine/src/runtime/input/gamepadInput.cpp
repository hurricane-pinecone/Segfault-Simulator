#include "engine/runtime/input/gamepadInput.h"

#include "engine/core/logger/logger.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <SDL_error.h>
#include <SDL_gamecontroller.h>
#include <SDL_joystick.h>
#include <SDL_stdinc.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>

namespace sfs
{

namespace
{
// A trigger reading past this counts as moved, for current().
constexpr float TRIGGER_TOUCH = 0.1f;

// An SDL axis reading, -1 to 1 for sticks and 0 to 1 for triggers.
float normalised(Sint16 raw)
{
  return std::clamp(static_cast<float>(raw) / 32767.0f, -1.0f, 1.0f);
}

std::size_t indexOf(GamepadButton button)
{
  return static_cast<std::size_t>(button);
}

bool inRange(GamepadButton button)
{
  const int index = static_cast<int>(button);
  return index >= 0 && index < static_cast<int>(Gamepad::BUTTON_COUNT);
}
} // namespace

void Gamepad::beginFrame()
{
  m_previous = m_current;
  m_downThisFrame.fill(false);
}

bool Gamepad::buttonHeld(GamepadButton button) const
{
  return inRange(button) && m_current[indexOf(button)];
}

bool Gamepad::buttonPressed(GamepadButton button) const
{
  if (!inRange(button))
    return false;

  const std::size_t i = indexOf(button);
  return m_downThisFrame[i] || (m_current[i] && !m_previous[i]);
}

bool Gamepad::buttonReleased(GamepadButton button) const
{
  if (!inRange(button))
    return false;

  const std::size_t i = indexOf(button);
  return !m_current[i] && m_previous[i];
}

glm::vec2 Gamepad::leftStick() const
{
  return stick(GamepadAxis::LeftX, GamepadAxis::LeftY);
}

float Gamepad::leftTrigger() const
{
  return m_axes[static_cast<std::size_t>(GamepadAxis::LeftTrigger)];
}

void Gamepad::pressButton(GamepadButton button)
{
  if (inRange(button))
    m_downThisFrame[indexOf(button)] = true;
}

glm::vec2 Gamepad::rightStick() const
{
  return stick(GamepadAxis::RightX, GamepadAxis::RightY);
}

float Gamepad::rightTrigger() const
{
  return m_axes[static_cast<std::size_t>(GamepadAxis::RightTrigger)];
}

void Gamepad::rumble(float low, float high, float seconds) const
{
  if (!m_device)
    return;

  const auto strength = [](float share)
  { return static_cast<Uint16>(std::clamp(share, 0.0f, 1.0f) * 65535.0f); };
  const auto millis = static_cast<Uint32>(std::max(seconds, 0.0f) * 1000.0f);
  SDL_GameControllerRumble(m_device, strength(low), strength(high), millis);
}

void Gamepad::setAxis(GamepadAxis axis, float value)
{
  const int index = static_cast<int>(axis);

  if (index < 0 || index >= static_cast<int>(AXIS_COUNT))
    return;

  m_axes[static_cast<std::size_t>(index)] = std::clamp(value, -1.0f, 1.0f);
}

void Gamepad::setButton(GamepadButton button, bool held)
{
  if (inRange(button))
    m_current[indexOf(button)] = held;
}

void Gamepad::setDeadZone(float inner, float outer)
{
  m_innerDeadZone = std::clamp(inner, 0.0f, 0.99f);
  m_outerDeadZone = std::clamp(outer, m_innerDeadZone + 0.01f, 1.0f);
}

void Gamepad::setDevice(SDL_GameController* device,
                        SDL_JoystickID id,
                        std::string_view name,
                        bool connected)
{
  m_device = device;
  m_id = id;
  m_connected = connected;
  m_name.fill('\0');
  std::copy_n(
      name.begin(), std::min(name.size(), m_name.size() - 1), m_name.begin());
  m_axes.fill(0.0f);
  m_current.fill(false);
  m_previous.fill(false);
  m_downThisFrame.fill(false);
}

bool Gamepad::touched() const
{
  const bool button =
      std::any_of(
          m_current.begin(), m_current.end(), [](bool b) { return b; }) ||
      std::any_of(m_downThisFrame.begin(),
                  m_downThisFrame.end(),
                  [](bool b) { return b; });
  return button || leftStick() != glm::vec2(0.0f) ||
         rightStick() != glm::vec2(0.0f) || leftTrigger() > TRIGGER_TOUCH ||
         rightTrigger() > TRIGGER_TOUCH;
}

void Gamepad::update()
{
  if (!m_device)
    return;

  for (std::size_t b = 0; b < BUTTON_COUNT; ++b)
    m_current[b] = SDL_GameControllerGetButton(
                       m_device, static_cast<SDL_GameControllerButton>(b)) != 0;

  for (std::size_t a = 0; a < AXIS_COUNT; ++a)
    m_axes[a] = normalised(SDL_GameControllerGetAxis(
        m_device, static_cast<SDL_GameControllerAxis>(a)));
}

glm::vec2 Gamepad::stick(GamepadAxis x, GamepadAxis y) const
{
  // Pads report +y down; the game's stick is +y up (away from the player).
  const glm::vec2 raw(m_axes[static_cast<std::size_t>(x)],
                      -m_axes[static_cast<std::size_t>(y)]);
  const float length = std::sqrt(raw.x * raw.x + raw.y * raw.y);

  if (length <= m_innerDeadZone)
    return glm::vec2(0.0f);

  // Radial: the direction kept, the length rescaled from the dead zone's
  // edge, so a stick just past it moves slowly rather than jumping.
  const float scaled = std::min(
      (length - m_innerDeadZone) / (m_outerDeadZone - m_innerDeadZone), 1.0f);
  return raw * (scaled / length);
}

void GamepadInput::add(int deviceIndex)
{
  if (!SDL_IsGameController(deviceIndex))
    return;

  SDL_GameController* device = SDL_GameControllerOpen(deviceIndex);

  if (!device)
  {
    LOG_WARN(std::string("A gamepad was plugged in but couldn't be opened: ") +
             SDL_GetError());
    return;
  }

  const SDL_JoystickID id =
      SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(device));

  // SDL sends "added" for a pad it already gave us (one there at start).
  if (slotOf(id) >= 0)
  {
    SDL_GameControllerClose(device);
    return;
  }

  const char* name = SDL_GameControllerName(device);
  const int slot = attach(device, id, name ? name : "");

  if (slot < 0)
  {
    LOG_WARN("A gamepad was plugged in, but " + std::to_string(MAX_GAMEPADS) +
             " are already in use");
    SDL_GameControllerClose(device);
    return;
  }

  LOG_INFO("Gamepad " + std::to_string(slot + 1) +
           " plugged in: " + std::string(name ? name : "(no name)"));
}

int GamepadInput::attach(SDL_GameController* device,
                         SDL_JoystickID id,
                         std::string_view name)
{
  for (std::size_t slot = 0; slot < MAX_GAMEPADS; ++slot)
    if (!m_pads[slot].connected())
    {
      m_pads[slot].setDevice(device, id, name, true);

      if (m_current < 0)
        m_current = static_cast<int>(slot);

      return static_cast<int>(slot);
    }

  return -1;
}

void GamepadInput::beginFrame()
{
  for (Gamepad& pad : m_pads)
    pad.beginFrame();
}

std::size_t GamepadInput::count() const
{
  return static_cast<std::size_t>(std::count_if(m_pads.begin(),
                                                m_pads.end(),
                                                [](const Gamepad& pad)
                                                { return pad.connected(); }));
}

const Gamepad& GamepadInput::current() const
{
  return m_current >= 0 ? m_pads[static_cast<std::size_t>(m_current)] : m_empty;
}

const Gamepad& GamepadInput::operator[](std::size_t slot) const
{
  return slot < MAX_GAMEPADS ? m_pads[slot] : m_empty;
}

Gamepad& GamepadInput::pad(std::size_t slot)
{
  return slot < MAX_GAMEPADS ? m_pads[slot] : m_empty;
}

void GamepadInput::pressButton(SDL_JoystickID id, GamepadButton button)
{
  const int slot = slotOf(id);

  if (slot < 0)
    return;

  m_pads[static_cast<std::size_t>(slot)].pressButton(button);
  m_current = slot;
}

void GamepadInput::remove(SDL_JoystickID id)
{
  const int slot = slotOf(id);

  if (slot < 0)
    return;

  Gamepad& pad = m_pads[static_cast<std::size_t>(slot)];

  if (SDL_GameController* device =
          SDL_GameControllerFromInstanceID(pad.sdlId()))
    SDL_GameControllerClose(device);

  pad.setDevice(nullptr, -1, "", false);
  LOG_INFO("Gamepad " + std::to_string(slot + 1) + " unplugged");

  if (m_current == slot)
  {
    m_current = -1;

    for (std::size_t other = 0; other < MAX_GAMEPADS; ++other)
      if (m_pads[other].connected())
      {
        m_current = static_cast<int>(other);
        break;
      }
  }
}

void GamepadInput::setDeadZone(float inner, float outer)
{
  for (Gamepad& pad : m_pads)
    pad.setDeadZone(inner, outer);
}

void GamepadInput::update()
{
  for (std::size_t slot = 0; slot < MAX_GAMEPADS; ++slot)
  {
    Gamepad& pad = m_pads[slot];

    if (!pad.connected())
      continue;

    pad.update();

    if (pad.touched())
      m_current = static_cast<int>(slot);
  }
}

int GamepadInput::slotOf(SDL_JoystickID id) const
{
  if (id < 0)
    return -1;

  for (std::size_t slot = 0; slot < MAX_GAMEPADS; ++slot)
    if (m_pads[slot].connected() && m_pads[slot].sdlId() == id)
      return static_cast<int>(slot);

  return -1;
}

} // namespace sfs
