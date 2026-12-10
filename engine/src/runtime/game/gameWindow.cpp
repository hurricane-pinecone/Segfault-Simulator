#include "engine/runtime/game/gameWindow.h"

#include "engine/core/logger/logger.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <SDL_events.h>
#include <SDL_video.h>

#include <string>

namespace sfs
{

void GameWindow::attach(SDL_Window* window, int width, int height, bool owned)
{
  m_window = window;
  m_width = width;
  m_height = height;
  m_owned = owned;
  updatePixelSize();
}

void GameWindow::detach() { m_window = nullptr; }

bool GameWindow::handleResize(const SDL_Event& event)
{
  if (!m_window || event.type != SDL_WINDOWEVENT ||
      event.window.windowID != SDL_GetWindowID(m_window))
    return false;

  if (event.window.event != SDL_WINDOWEVENT_SIZE_CHANGED &&
      event.window.event != SDL_WINDOWEVENT_DISPLAY_CHANGED)
    return false;

  int width = m_width;
  int height = m_height;
  SDL_GetWindowSize(m_window, &width, &height);

  if (width <= 0 || height <= 0)
    return false;

  m_width = width;
  m_height = height;
  updatePixelSize();
  return m_pixelWidth > 0 && m_pixelHeight > 0;
}

bool GameWindow::isClose(const SDL_Event& event) const
{
  return m_window && event.type == SDL_WINDOWEVENT &&
         event.window.event == SDL_WINDOWEVENT_CLOSE &&
         event.window.windowID == SDL_GetWindowID(m_window);
}

bool GameWindow::isFullscreen() const
{
  return m_window && m_owned &&
         (SDL_GetWindowFlags(m_window) & SDL_WINDOW_FULLSCREEN) != 0;
}

bool GameWindow::minimized() const
{
  return m_window && m_owned &&
         (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MINIMIZED) != 0;
}

glm::vec2 GameWindow::pixelScale() const
{
  if (!m_owned || m_width <= 0 || m_height <= 0)
    return glm::vec2(1.0f);

  return {static_cast<float>(m_pixelWidth) / static_cast<float>(m_width),
          static_cast<float>(m_pixelHeight) / static_cast<float>(m_height)};
}

void GameWindow::setFullscreen(bool fullscreen)
{
  if (canChange())
    SDL_SetWindowFullscreen(
        m_window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

void GameWindow::setSize(int width, int height)
{
  // The resize event that follows updates the sizes and the backend.
  if (width > 0 && height > 0 && canChange())
    SDL_SetWindowSize(m_window, width, height);
}

void GameWindow::setTitle(const std::string& title)
{
  if (canChange())
    SDL_SetWindowTitle(m_window, title.c_str());
}

bool GameWindow::waitForEvent()
{
  return SDL_WaitEventTimeout(nullptr, 100) == 1;
}

bool GameWindow::canChange()
{
  // A headless game has no window to change.
  if (!m_window)
    return false;

  if (m_owned)
    return true;

  if (!m_changeLogged)
    LOG_INFO("The game changed its window (title, size or fullscreen); that's "
             "ignored in the editor and applies in the exported game");

  m_changeLogged = true;
  return false;
}

void GameWindow::updatePixelSize()
{
  m_pixelWidth = m_width;
  m_pixelHeight = m_height;

  if (m_window)
    SDL_GetWindowSizeInPixels(m_window, &m_pixelWidth, &m_pixelHeight);
}

} // namespace sfs
