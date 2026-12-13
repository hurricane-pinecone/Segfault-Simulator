#pragma once

#include "engine/runtime/input/input.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <SDL_events.h>
#include <SDL_rect.h>
#include <SDL_stdinc.h>

namespace sfs
{

/**
 * Where a scene is drawn: an OS window (by SDL window id) and a rectangle in
 * it, in window points. Mouse positions given to the scene are relative to the
 * rectangle's top-left corner.
 */
struct SceneView
{
  /** The window's rectangle the scene is drawn in. */
  SDL_Rect rect{0, 0, 0, 0};
  /** The SDL id of the window it's drawn in (0: none). */
  Uint32 windowId = 0;
};

/**
 * Turns the platform's mouse, keyboard and gamepad events into a frame's Input,
 * as Game polls them: mouse positions relative to where the scene is drawn and
 * in the pixels it's drawn in, presses that happen between frames kept. Game
 * owns one.
 */
class InputPump
{
public:
  /**
   * Starts a frame's input: the last frame's presses, releases and scroll
   * cleared, and the view the mouse is measured in.
   * @param view where the scene is drawn
   * @param scale pixels per point each way in that window
   * @param mouse whether the scene gets mouse presses and the wheel (releases
   *        always get through, so a drag that ends elsewhere doesn't leave a
   *        button held)
   */
  void beginFrame(const SceneView& view, glm::vec2 scale, bool mouse);

  /** Ends the frame's polling: the keyboard's and gamepads' state is read. */
  void endFrame();

  /** @return the frame's input */
  inline Input& input() { return m_input; }

  /**
   * Puts a mouse, keyboard or gamepad event into the frame's input: a pad
   * plugged in or out, a button's press. Only the view's window gives mouse
   * positions and presses.
   * @param event the event (others are ignored)
   */
  void pump(const SDL_Event& event);

private:
  // The mouse at a point of the view's window, in the scene's pixels.
  void setMouse(int x, int y);

  Input m_input;
  bool m_mouse = true;
  glm::vec2 m_scale{1.0f};
  SceneView m_view;
};

} // namespace sfs
