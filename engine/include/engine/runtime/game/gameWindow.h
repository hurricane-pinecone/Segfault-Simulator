#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <SDL_events.h>
#include <SDL_video.h>

#include <string>

namespace sfs
{

/**
 * The game's window, as Game uses it: its size in points and in pixels, and
 * what game code changes of it (title, size, fullscreen). The render backend
 * makes the window. A host that embeds the game (the editor) keeps the window
 * its own: changes game code asks for are then ignored, logged once, and they
 * apply in the exported game. A headless game has no window: its sizes are
 * the ones it was started with, and changes are ignored.
 */
class GameWindow
{
public:
  /**
   * Takes on the backend's window.
   * @param window the window (null: none)
   * @param width its width, in points
   * @param height its height, in points
   * @param owned whether it belongs to the game (not the editor's)
   */
  void attach(SDL_Window* window, int width, int height, bool owned);

  /** Lets go of the window, as the backend that made it shuts down. */
  void detach();

  /**
   * Follows a resize, or a move to a screen of another density, of this
   * window (never to 0 by 0: a window shrunk to nothing keeps its last size).
   * @param event an SDL event
   * @return whether the size in pixels changed, so the backend's surface
   *         follows it
   */
  bool handleResize(const SDL_Event& event);

  /**
   * @param event an SDL event
   * @return whether it asks to close this window (its close button)
   */
  bool isClose(const SDL_Event& event) const;

  /** @return whether the game's own window is fullscreen */
  bool isFullscreen() const;

  /** @return whether the game's own window is minimized */
  bool minimized() const;

  /** @return whether the window belongs to the game */
  inline bool owned() const { return m_owned; }

  /**
   * @return pixels per point each way: (1, 1) but on a high-DPI screen, and
   *         for a window that isn't the game's own
   */
  glm::vec2 pixelScale() const;

  /**
   * The window's size in pixels: size() on most screens, more on a high-DPI
   * one where the system counts window sizes in points. What the scene draws
   * at, and what its mouse positions are in.
   * @return the size
   */
  inline glm::ivec2 pixelSize() const { return {m_pixelWidth, m_pixelHeight}; }

  /**
   * Makes the game's own window fullscreen (on the desktop's resolution) or
   * windowed.
   * @param fullscreen whether it's fullscreen
   */
  void setFullscreen(bool fullscreen);

  /**
   * Resizes the game's own window; a size below 1 is ignored.
   * @param width its width, in points
   * @param height its height, in points
   */
  void setSize(int width, int height);

  /** @param title the game's own window's title */
  void setTitle(const std::string& title);

  /** @return the window's size, in points */
  inline glm::ivec2 size() const { return {m_width, m_height}; }

  /**
   * Waits for something to happen (left queued: a frame handles it as usual,
   * e.g. the window coming back, or quitting), or a tenth of a second: what
   * the loop does instead of drawing frames no one sees while minimized.
   * @return whether something happened
   */
  static bool waitForEvent();

  /** @return the SDL window; null without one */
  inline SDL_Window* window() const { return m_window; }

private:
  // True if game code may change the window; else logged, once, unless
  // there's no window at all.
  bool canChange();
  // Reads the window's size in pixels after it changed.
  void updatePixelSize();

  bool m_changeLogged = false;
  int m_height = 0;
  bool m_owned = true;
  int m_pixelHeight = 0;
  int m_pixelWidth = 0;
  int m_width = 0;
  // Owned by the render backend.
  SDL_Window* m_window = nullptr;
};

} // namespace sfs
