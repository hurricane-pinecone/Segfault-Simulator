#pragma once

#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/logger/logger.h"

#include <type_traits>

namespace sfs
{

template <typename T>
T& Service::requireSceneData()
{
  if (!m_registry)
  {
    // Only before it's added to a registry (from its constructor): there's no
    // scene to hold one, so a stand-in at the defaults.
    LOG_ERROR("A service read scene data before it was added to a registry: "
              "read it from create() or a handler");
    static std::remove_cv_t<T> standIn{};
    return standIn;
  }

  return m_registry->template requireSceneData<T>();
}

} // namespace sfs
