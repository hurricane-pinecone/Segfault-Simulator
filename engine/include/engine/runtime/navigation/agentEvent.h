#pragma once

#include "engine/core/ecs/entityView.h"
#include "engine/runtime/navigation/costmap.h"

#include <cstdint>
#include <vector>

namespace sfs::nav
{

/**
 * News from NavigationSystem about one of its agents, sent with the agent's
 * entity as it happens during the system's update: it arrived, it's proven
 * blocked, it began giving way or went on, or its game's path can't go on
 * and needs planning again. Consumers read it with `read()` (every one, in
 * order); a newer one about the same agent makes the older stale for
 * `readLatest()`.
 */
struct [[sfs::event_entity_news]] AgentEvent
{
  /** What happened. */
  enum class Kind
  {
    /** It came to its goal. */
    Arrived,
    /** It was proven to have no way to its goal; `blockers` names what blocks
       it. */
    Blocked,
    /**
     * It began standing for `other`'s reservation or zone, or giving way to
     * it: sent to a wait spot off its way, then held by its body.
     */
    Yielding,
    /** It went on, no longer standing for `other`. */
    Resumed,
    /**
     * Its path was the game's, given with setPath(), and can't go on as it
     * was, because it went to a wait spot or a static obstacle is on it: the
     * game plans it again from where it stands.
     */
    NeedsPlan,
    /**
     * Its search ran out of its budget short of its goal, with no way found and
     * none proven not to be there: it stands till it's sent somewhere.
     */
    GaveUp,
  };

  /** For Blocked, what blocks it. */
  std::vector<Hit> blockers;
  /** What happened. */
  Kind kind = Kind::Arrived;
  /**
   * For Yielding, Resumed and NeedsPlan, the other agent it stands or gave
   * way for, to ask the navigation about (navigation().pose(other)):
   * read-only, as it's reached rather than handed over. Invalid when it names
   * none.
   */
  EntityView other;
  /** The goal request it happened under, as requestGoal() returned it. */
  uint64_t request = 0;
};

} // namespace sfs::nav
