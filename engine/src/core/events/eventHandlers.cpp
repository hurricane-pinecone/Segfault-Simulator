#include "engine/core/events/eventHandlers.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/typeKey.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <typeinfo>
#include <vector>

namespace sfs::detail
{

void handlerOutsideSetUp(std::string_view type, const std::type_info& owner)
{
  // Main thread only, like every registration: no lock.
  static std::vector<std::string> logged;

  if (std::find(logged.begin(), logged.end(), type) != logged.end())
    return;

  logged.emplace_back(type);
  LOG_ERROR("Events: " + readableTypeName(owner) + " registered a " +
            std::string(type) +
            " handler outside its set-up, so it was refused. Register "
            "handlers in a system's or service's create(), or an object's "
            "onCreate.");
}

void handlerTwice(std::string_view type, const std::type_info& owner)
{
  LOG_WARN("Events: " + readableTypeName(owner) + " registered the same " +
           std::string(type) +
           " handler again, so the second was refused: each handler runs "
           "once per event.");
}

} // namespace sfs::detail
