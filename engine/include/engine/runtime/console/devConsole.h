#pragma once

#include "engine/runtime/ui/layer.h"
#include "engine/runtime/ui/ui.h"

#include <SDL_events.h>

#include <cstddef>
#include <string>
#include <vector>

namespace sfs
{

/**
 * In-app developer console: a single-line input with multi-line output. Toggle
 * with the backtick key, type a Lua statement, and press Enter to run it
 * against the live VM (sfs::activeLua). A table result prints pretty, one key
 * per line.
 *
 * It draws as game UI (layer(): a ui::Layer the host shows over the scene),
 * so it needs no ImGui; on the web it shares the VM the on-page editor
 * drives. It's a debug feature: a game runs it only while
 * debugFeatures::enabled() and the game's Lua VM opted in
 * (LuaScripting::setConsoleEnabled()), so a shipped game has none. Input is
 * fed from the host's SDL event stream; while the console is open the host
 * withholds input from the game (keyboard state is polled, so swallowing
 * events alone wouldn't stop the player moving as you type).
 */
class DevConsole
{
public:
  /**
   * Feeds one SDL event. Backtick toggles from any state; while open, the
   * console takes typing, Backspace/Delete, Left/Right/Home/End (move the
   * caret), Enter (runs the line), Up/Down (recall earlier commands) and
   * Escape (closes).
   * @param event the event
   * @return whether the console took it, so the host skips its own handling
   */
  bool handleEvent(const SDL_Event& event);

  /** @return whether the console is open */
  inline bool isOpen() const { return m_open; }

  /**
   * The console bar (last result, prompt and input) along the bottom of the
   * screen, as UI to draw over the scene: hidden while closed.
   * @return the layer
   */
  inline ui::Layer& layer() { return m_layer; }

  /** Opens or closes the console, starting or stopping SDL text input. */
  void toggle();

private:
  // Shows the console's view, over everything else.
  class Layer : public ui::Layer
  {
  public:
    explicit Layer(DevConsole& console);

    ui::View body() override;

  private:
    DevConsole& m_console;
  };

  // Walk the submitted-command history into the input line.
  void recallNewer();
  void recallOlder();
  // Run the current line against the live VM and keep its result or error.
  void submit();
  // Output as screen lines: each '\n' starts one, and tabs become spaces,
  // since the single-line text renderer draws neither.
  static std::vector<std::string> toLines(const std::string& output);
  ui::View view() const;

  // The caret's place in m_input.
  std::size_t m_cursor = 0;
  // Submitted commands, oldest first.
  std::vector<std::string> m_history;
  // The recall cursor in m_history: its size while not browsing (the live,
  // editable line).
  std::size_t m_historyPos = 0;
  std::string m_input;
  Layer m_layer{*this};
  bool m_open = false;
  // The last result or error, shown above the input line.
  std::string m_output;
};

} // namespace sfs
