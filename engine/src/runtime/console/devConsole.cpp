#include "engine/runtime/console/devConsole.h"

#include "engine/core/scripting/luaScripting.h"
#include "engine/runtime/ui/ui.h"

#include <SDL_events.h>
#include <SDL_keyboard.h>
#include <SDL_keycode.h>
#include <SDL_timer.h>

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
// Over every other UI layer.
constexpr int LAYER_ORDER = 1000;
// The most result lines shown, so a big table can't cover the screen.
constexpr std::size_t MOST_LINES = 24;
} // namespace

bool DevConsole::handleEvent(const SDL_Event& event)
{
  // The backtick is the toggle key from any state, never a typed character.
  if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_BACKQUOTE)
  {
    toggle();
    return true;
  }

  if (!m_open)
    return false;

  if (event.type == SDL_TEXTINPUT)
  {
    for (const char* c = event.text.text; *c != '\0'; ++c)
      if (*c != '`')
        m_input.insert(m_cursor++, 1, *c);

    // Editing leaves history recall.
    m_historyPos = m_history.size();
    return true;
  }

  if (event.type != SDL_KEYDOWN)
    return false;

  switch (event.key.keysym.sym)
  {
  case SDLK_BACKSPACE:
    if (m_cursor > 0)
      m_input.erase(--m_cursor, 1);

    m_historyPos = m_history.size();
    break;
  case SDLK_DELETE:
    if (m_cursor < m_input.size())
      m_input.erase(m_cursor, 1);

    m_historyPos = m_history.size();
    break;
  case SDLK_LEFT:
    if (m_cursor > 0)
      --m_cursor;

    break;
  case SDLK_RIGHT:
    if (m_cursor < m_input.size())
      ++m_cursor;

    break;
  case SDLK_HOME:
    m_cursor = 0;
    break;
  case SDLK_END:
    m_cursor = m_input.size();
    break;
  case SDLK_RETURN:
  case SDLK_KP_ENTER:
    submit();
    break;
  case SDLK_UP:
    recallOlder();
    break;
  case SDLK_DOWN:
    recallNewer();
    break;
  case SDLK_ESCAPE:
    toggle();
    break;
  default:
    break;
  }

  // Every key is the console's while it has the focus.
  return true;
}

void DevConsole::toggle()
{
  m_open = !m_open;
  m_layer.visible = m_open;

  if (m_open)
  {
    SDL_StartTextInput();
    return;
  }

  SDL_StopTextInput();
  m_input.clear();
  m_cursor = 0;
}

void DevConsole::recallNewer()
{
  if (m_historyPos >= m_history.size())
    return;

  ++m_historyPos;
  m_input =
      m_historyPos < m_history.size() ? m_history[m_historyPos] : std::string{};
  m_cursor = m_input.size();
}

void DevConsole::recallOlder()
{
  if (m_historyPos == 0)
    return;

  --m_historyPos;
  m_input = m_history[m_historyPos];
  m_cursor = m_input.size();
}

void DevConsole::submit()
{
  if (m_input.empty())
    return;

  // A straight repeat of the last command isn't kept twice.
  if (m_history.empty() || m_history.back() != m_input)
    m_history.push_back(m_input);

  m_historyPos = m_history.size();

  LuaScripting* lua = activeLua();
  m_output = lua ? lua->evalRepl(m_input) : "error: no Lua VM";

  m_input.clear();
  m_cursor = 0;
}

std::vector<std::string> DevConsole::toLines(const std::string& output)
{
  std::vector<std::string> lines;
  std::string current;

  for (const char c : output)
  {
    if (c == '\n')
    {
      lines.push_back(std::move(current));
      current.clear();
      continue;
    }

    if (c == '\t')
    {
      current += "  ";
      continue;
    }

    current.push_back(c);
  }

  if (!current.empty())
    lines.push_back(std::move(current));

  return lines;
}

ui::View DevConsole::view() const
{
  using namespace ui;
  // The result (or error) above the input, capped; then the prompt with a
  // blinking caret (one cell either way, so the text past it doesn't jump).
  std::vector<std::string> lines = toLines(m_output);

  if (lines.size() > MOST_LINES)
  {
    lines.resize(MOST_LINES);
    lines.back() = "...";
  }

  const bool blink = (SDL_GetTicks() / 500) % 2 == 0;
  std::vector<View> rows;
  rows.reserve(lines.size() + 1);

  for (const std::string& line : lines)
    rows.push_back(
        Text(line.empty() ? " " : line).color(Color::rgb(200, 200, 200)));

  rows.push_back(Text("> " + m_input.substr(0, m_cursor) + (blink ? "|" : " ") +
                      m_input.substr(m_cursor)));
  return HStack{VStack(std::move(rows), Alignment::Leading), Spacer()}
      .padding(8)
      .background(Color::rgb(12, 12, 16, 0.86f))
      .align(Alignment::BottomLeading);
}

DevConsole::Layer::Layer(DevConsole& console) : m_console(console)
{
  order = LAYER_ORDER;
  // Hidden until opened.
  visible = false;
}

ui::View DevConsole::Layer::body() { return m_console.view(); }

} // namespace sfs
