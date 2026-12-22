#pragma once

#include "engine/core/components/navAgentComponent.h"
#include "engine/runtime/navigation/agentKind.h"

#include <optional>

namespace sfs
{
class Entity;
} // namespace sfs

namespace sfs::nav
{

/**
 * An agent's spec, its boxes measured from its colliders: THE measure of an
 * agent as NavigationSystem plans it, whatever its kind.
 *
 * Its own boxes are the solid colliders (box, sphere and capsule; triggers
 * left out) of its entity and everything below it, each bounded in its
 * reference point's level frame by mountedBox(), heights from its entity's
 * origin: whatever is held on it is a child of it, measured where it's held
 * now. What it tows on its hitch is its trailer: one box bounding the towed
 * entity's colliders, and those below it, in its axle's frame, with the
 * hitch's numbers. It walks the agent's and the towed
 * entity's hierarchies only, never the scene.
 * @param agent the agent's entity
 * @param params what it plans by besides its boxes
 * @param hitch what it tows, if anything
 * @return its spec: `params.spec` with its boxes and trailer
 */
AgentSpec specOf(const Entity& agent,
                 const AgentParams& params,
                 const std::optional<NavHitch>& hitch);

} // namespace sfs::nav
