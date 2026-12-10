#include "engine/runtime/game/devTools.h"

#include "engine/core/assets/assetDatabase.h"
#include "engine/core/logger/logger.h"
#include "engine/core/scripting/luaScripting.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/graphics.h"
#include "engine/runtime/rendering/modules/uiModule.h"
#include "engine/runtime/rendering/visualStyles.h"
#include "engine/runtime/sceneManager/scene.h"

#include <SDL_events.h>
#include <SDL_keyboard.h>
#include <SDL_keycode.h>
#include <SDL_video.h>

#include <string>

namespace sfs
{

bool DevTools::consoleEnabled() const
{
  if (!debugFeatures::enabled())
    return false;

  const LuaScripting* lua = activeLua();
  return lua && lua->consoleEnabled();
}

bool DevTools::handleConsoleEvent(const SDL_Event& event, bool enabled)
{
  return enabled && m_console.handleEvent(event);
}

bool DevTools::handleKey(const SDL_Event& event,
                         Scene& scene,
                         SDL_Window* window)
{
  if (!debugFeatures::enabled() || event.type != SDL_KEYDOWN ||
      event.key.repeat ||
      (event.key.keysym.sym != SDLK_F8 && event.key.keysym.sym != SDLK_F9))
    return false;

  const facility::Graphics graphics = scene.graphics();

  if (!graphics.available())
    return false;

  if (event.key.keysym.sym == SDLK_F9)
  {
    const bool on = !graphics.temporalAntiAliasing();
    graphics.setTemporalAntiAliasing(on);
    LOG_INFO(std::string("Temporal anti-aliasing ") + (on ? "on" : "off"));

    if (!window)
      return true;

    std::string shown = SDL_GetWindowTitle(window);
    shown = shown.substr(0, shown.find(" [TAA"));
    shown += on ? " [TAA on]" : " [TAA off]";
    SDL_SetWindowTitle(window, shown.c_str());
    return true;
  }

  const AssetDatabase* assets = scene.assetStore().database();

  if (!assets)
    return false;

  const bool back = (event.key.keysym.mod & KMOD_SHIFT) != 0;
  cycleVisualStyle(graphics, *assets, back ? -1 : 1);
  return true;
}

void DevTools::showConsole(Scene& scene, bool enabled)
{
  if (UiModule* ui = scene.graphics().module<UiModule>())
    ui->setOverlay(enabled ? &m_console.layer() : nullptr);
}

} // namespace sfs
