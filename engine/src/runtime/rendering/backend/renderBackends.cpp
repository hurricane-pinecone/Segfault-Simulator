#include "engine/runtime/rendering/backend/renderBackends.h"

#include "engine/core/logger/logger.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"

#include <SDL.h>
#include <SDL_error.h>

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
// A backend offered: its name and how one is made.
struct Offered
{
  std::string name;
  RenderBackends::Factory make;
};

// Every backend offered, in the order added.
std::vector<Offered>& offered()
{
  static std::vector<Offered> backends;
  return backends;
}
} // namespace

void RenderBackends::add(std::string name, Factory make)
{
  std::vector<Offered>& backends = offered();
  const auto it = std::find_if(backends.begin(),
                               backends.end(),
                               [&](const Offered& backend)
                               { return backend.name == name; });

  if (it != backends.end())
  {
    it->make = std::move(make);
    return;
  }

  backends.push_back({std::move(name), std::move(make)});
}

std::unique_ptr<IRenderBackend> RenderBackends::make(std::string_view name)
{
  for (const Offered& backend : offered())
    if (backend.name == name)
      return backend.make();

  return nullptr;
}

std::vector<std::string> RenderBackends::names()
{
  const std::vector<Offered>& backends = offered();
  std::vector<std::string> names;
  names.reserve(backends.size());

  for (const Offered& backend : backends)
    names.push_back(backend.name);

  return names;
}

std::unique_ptr<IRenderBackend>
RenderBackends::start(std::unique_ptr<IRenderBackend> preferred,
                      const char* title,
                      int width,
                      int height)
{
  if (preferred && startOne(*preferred, title, width, height))
  {
    LOG_INFO("Rendering with " + (preferred->name().empty()
                                      ? std::string("a custom backend")
                                      : std::string(preferred->name())));
    return preferred;
  }

  const std::string failed(preferred ? preferred->name() : "");
  const bool headless = preferred && preferred->headless();

  if (preferred)
    preferred->shutdown();

  if (headless)
  {
    LOG_ERROR("The " + failed + " backend couldn't start");
    return nullptr;
  }

  for (const Offered& offer : offered())
  {
    if (offer.name == failed)
      continue;

    std::unique_ptr<IRenderBackend> backend = offer.make();

    if (!backend || backend->headless())
      continue;

    LOG_INFO("Trying the " + offer.name + " renderer instead");

    if (startOne(*backend, title, width, height))
    {
      LOG_INFO("Rendering with " + offer.name);
      return backend;
    }

    backend->shutdown();
  }

  LOG_ERROR("Failed to initialize render backend");
  return nullptr;
}

bool RenderBackends::startOne(IRenderBackend& backend,
                              const char* title,
                              int width,
                              int height)
{
  if (!backend.headless() && SDL_WasInit(SDL_INIT_VIDEO) == 0 &&
      SDL_InitSubSystem(SDL_INIT_VIDEO) != 0)
  {
    LOG_ERROR(std::string("Error initializing SDL's video: ") + SDL_GetError());
    return false;
  }

  return backend.init(title, width, height);
}

} // namespace sfs
