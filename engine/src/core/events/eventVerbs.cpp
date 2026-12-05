#include "engine/core/events/eventVerbs.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/typeKey.h"

#include <string>
#include <string_view>

namespace sfs
{

bool EventVerbs::hasUnconsumedEvents() const
{
  return detail::EventHost::owner(*this).hasUnconsumed();
}

Events& EventVerbs::events()
{
  if (Events* events = eventsOrLog()) [[likely]]
    return *events;

  // Main thread only, like every event call: no lock.
  static Events none;
  return none;
}

void EventVerbs::madeOutsideCreate(std::string_view type, const char* kind)
{
  if (m_warnedOutside)
    return;

  m_warnedOutside = true;
  LOG_ERROR("Events: " + detail::readableTypeName(typeid(*this)) + " made a " +
            kind + " of " + std::string(type) +
            " outside create(), so it receives nothing. Make it in "
            "create() and keep it as a member.");
}

void EventVerbs::noEvents() const
{
  if (m_warnedNoEvents)
    return;

  m_warnedNoEvents = true;
  LOG_ERROR("Events: " + detail::readableTypeName(typeid(*this)) +
            " used events before it had them (a system gets them as it's "
            "added to a registry), so the call did nothing.");
}

} // namespace sfs
