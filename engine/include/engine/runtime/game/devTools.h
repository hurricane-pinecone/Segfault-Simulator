#pragma once

#include "engine/runtime/console/devConsole.h"

#include <SDL_events.h>
#include <SDL_video.h>

namespace sfs
{

class Scene;

/**
 * What helps while a game is made, as Game runs it: the Lua console
 * (backtick), the development keys (F8: the next visual style, Shift+F8: the
 * one before, F9: temporal anti-aliasing on or off) and the debug overlay's
 * visibility. Like every debug feature they work only while
 * debugFeatures::enabled() (the editor, debug builds, development exports),
 * so a shipped game has none of them.
 */
class DevTools
{
public:
  /**
   * Whether the console works: debug features are enabled, and the active
   * Lua VM opted in (LuaScripting::setConsoleEnabled()).
   * @return whether it's on
   */
  bool consoleEnabled() const;

  /** @return whether the console is open (it then has the keyboard) */
  inline bool consoleOpen() const { return m_console.isOpen(); }

  /** @return whether the debug overlay shows (native debug builds only) */
  inline bool debugUiVisible() const { return m_debugUiVisible; }

  /**
   * Offers the console an SDL event, first: while open it owns the keyboard,
   * so typing a command doesn't leak through to ImGui or the game.
   * @param event the event
   * @param enabled consoleEnabled(), asked once a frame
   * @return whether the console took it
   */
  bool handleConsoleEvent(const SDL_Event& event, bool enabled);

  /**
   * Acts on a development key, while debug features are enabled.
   * @param event the event
   * @param scene the scene it acts on
   * @param window the game's own window, whose title says whether temporal
   *        anti-aliasing is on (null: none)
   * @return whether it was a development key
   */
  bool handleKey(const SDL_Event& event, Scene& scene, SDL_Window* window);

  /** @param visible whether the debug overlay shows */
  inline void setDebugUiVisible(bool visible) { m_debugUiVisible = visible; }

  /**
   * Shows the console over the scene's UI, where it has one, as the frame
   * draws.
   * @param scene the scene drawn
   * @param enabled consoleEnabled(), asked once a frame
   */
  void showConsole(Scene& scene, bool enabled);

private:
  DevConsole m_console;
  bool m_debugUiVisible = true;
};

} // namespace sfs
