#include "engine/runtime/game/inputPump.h"

#include "engine/runtime/input/keyboardInput.h"
#include "engine/runtime/input/mouseInput.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <SDL_events.h>

#include <cmath>

namespace sfs
{

void InputPump::beginFrame(const SceneView& view, glm::vec2 scale, bool mouse)
{
  m_view = view;
  m_scale = scale;
  m_mouse = mouse;
  m_input.mouse().beginFrame();
  m_input.keyboard().beginFrame();
  m_input.gamepads().beginFrame();
  m_input.mouse().setViewSize(
      static_cast<int>(std::lround(static_cast<float>(view.rect.w) * scale.x)),
      static_cast<int>(std::lround(static_cast<float>(view.rect.h) * scale.y)));
}

void InputPump::endFrame() { m_input.update(); }

void InputPump::pump(const SDL_Event& event)
{
  if (event.type == SDL_MOUSEMOTION)
  {
    if (event.motion.windowID == m_view.windowId)
      setMouse(event.motion.x, event.motion.y);

    return;
  }

  const bool inView = event.button.windowID == m_view.windowId;

  if (event.type == SDL_MOUSEBUTTONDOWN)
  {
    if (!inView || !m_mouse)
      return;

    setMouse(event.button.x, event.button.y);
    m_input.mouse().pressButton(static_cast<MouseButton>(event.button.button));
    return;
  }

  // A release anywhere is the game's: a drag that ends over another window
  // mustn't leave the button held.
  if (event.type == SDL_MOUSEBUTTONUP)
  {
    if (inView)
      setMouse(event.button.x, event.button.y);

    m_input.mouse().releaseButton(
        static_cast<MouseButton>(event.button.button));
    return;
  }

  if (event.type == SDL_MOUSEWHEEL && m_mouse)
  {
    m_input.mouse().addScroll(event.wheel.x, event.wheel.y);
    return;
  }

  // Seen as events too, so a tap shorter than a frame still registers.
  if (event.type == SDL_KEYDOWN && !event.key.repeat)
  {
    m_input.keyboard().pressKey(event.key.keysym.scancode);
    return;
  }

  if (event.type == SDL_CONTROLLERDEVICEADDED)
    m_input.gamepads().add(event.cdevice.which);
  else if (event.type == SDL_CONTROLLERDEVICEREMOVED)
    m_input.gamepads().remove(event.cdevice.which);
  else if (event.type == SDL_CONTROLLERBUTTONDOWN)
    m_input.gamepads().pressButton(
        event.cbutton.which, static_cast<GamepadButton>(event.cbutton.button));
}

void InputPump::setMouse(int x, int y)
{
  m_input.mouse().setPosition(
      static_cast<int>(
          std::lround(static_cast<float>(x - m_view.rect.x) * m_scale.x)),
      static_cast<int>(
          std::lround(static_cast<float>(y - m_view.rect.y) * m_scale.y)));
}

} // namespace sfs
