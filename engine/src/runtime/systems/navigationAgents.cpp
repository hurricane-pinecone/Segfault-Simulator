#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/sceneData/gravity.h"
#include "engine/core/util/functionRef.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/navigation/agentColliders.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/systems/navigationSystem.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

/**
 * Whether two agents plan the same: everything their spec gives but their
 * boxes and trailer, which are measured from their colliders.
 * @param a one agent's spec
 * @param b the other's
 * @return true when they plan the same
 */
bool sameParams(const nav::AgentSpec& a, const nav::AgentSpec& b)
{
  const auto tie = [](const nav::AgentSpec& c)
  {
    return std::tie(c.kind,
                    c.search,
                    c.laneSpeed,
                    c.minRadius,
                    c.wheelbase,
                    c.steerRate,
                    c.topSpeed,
                    c.reverseSpeed,
                    c.accel,
                    c.brake,
                    c.lateralAccel,
                    c.shuttleSeconds,
                    c.mayReverse,
                    c.reversePenalty,
                    c.modes,
                    c.room);
  };
  return tie(a) == tie(b);
}

} // namespace

void NavigationSystem::forEachTracked(
    FunctionRef<void(Entity::EntityId, std::optional<Tracked>&)> fn) const
{
  // One walk inside another, as when a game's callback gives an order, lists
  // the agents in a list of its own, so the outer walk's stays as it was.
  std::vector<TrackedEntry> own;
  const bool nested = m_walkingTracked;
  std::vector<TrackedEntry>& list = nested ? own : m_tracked;
  m_walkingTracked = true;
  list.clear();

  for (const Entity& e : getEntities())
    if (std::optional<Tracked> t = trackedOf(e))
      list.push_back({e.getId(), std::move(t)});

  for (TrackedEntry& entry : list)
    fn(entry.id, entry.t);

  m_walkingTracked = nested;
}

nav::AgentSpec
NavigationSystem::measured(const Entity& agent,
                           const nav::AgentParams& params,
                           const std::optional<NavHitch>& hitch) const
{
  nav::AgentSpec spec = nav::specOf(agent, params, hitch);

  if (const std::shared_ptr<const nav::AgentKind> kind =
          m_planning->kinds().find(spec.kind))
    kind->shaped(spec);

  return spec;
}

std::optional<nav::AgentParams> NavigationSystem::paramsOf(Tracked& t)
{
  const Entity& agent = t.entity;
  const NavAgentComponent* c =
      registry->getComponent<const NavAgentComponent>(agent);

  if (!c)
  {
    LOG_ERROR("NavigationSystem: " + m_fleet->nameOf(agent.getId()) +
              " has no NavAgentComponent for its parameters: left out");
    return std::nullopt;
  }

  const auto complain = [&](const std::string& why)
  {
    if (t.complaint != why)
      LOG_ERROR("NavigationSystem: " + m_fleet->nameOf(agent.getId()) + " " +
                why + ": left out");

    t.complaint = why;
    return std::optional<nav::AgentParams>();
  };
  const std::shared_ptr<const nav::AgentKind> kind =
      m_planning->kinds().find(c->kind);

  if (!kind)
    return complain("has an unknown kind '" + c->kind + "'");

  nav::AgentParams p;
  p.gravity =
      glm::length(registry->requireSceneData<const Gravity>().acceleration);
  p.spec.kind = c->kind;
  p.spec.search = c->search;
  p.spec.room = c->room;

  if (const std::string why = kind->paramsOf(agent, *c, *m_planning, p);
      !why.empty())
    return complain(why);

  if (c->reversePenalty)
    p.spec.reversePenalty = std::max(*c->reversePenalty, 1.0f);

  t.complaint.clear();
  return p;
}

void NavigationSystem::placeStanding(Entity::EntityId id,
                                     const std::optional<NavHitch>& hitch,
                                     glm::vec2 at,
                                     float yaw)
{
  // Its trailer as it was left: the angle between the two.
  float swung = 0.0f;

  if (hitch && registry->isValid(hitch->towed) &&
      registry->hasComponent<TransformComponent>(hitch->towed))
    swung =
        math::wrapAngle(yaw - hierarchy::worldTransform(hitch->towed).yaw());

  const NavAgentState* state =
      registry->getComponent<const NavAgentState>(registry->getEntity(id));
  const nav::Pose2 p = state ? state->where() : nav::Pose2{};

  if (glm::length(p.position - at) > 0.01f ||
      std::abs(math::wrapAngle(p.heading - yaw)) > 0.002f)
  {
    m_fleet->place(id, {at, yaw}, swung);
    return;
  }

  m_fleet->setHitch(id, swung);
}

void NavigationSystem::syncAgent(Entity::EntityId id, Tracked& t)
{
  const Entity& e = t.entity;
  const NavAgentComponent* c =
      registry->getComponent<const NavAgentComponent>(e);

  if (!c)
  {
    LOG_ERROR("NavigationSystem: " + m_fleet->nameOf(id) +
              " has no NavAgentComponent at its sync: skipped");
    return;
  }

  // Left out, or with nothing it can plan by, which is logged: out of the
  // fleet.
  const std::optional<nav::AgentParams> params =
      c->active ? paramsOf(t) : std::optional<nav::AgentParams>{};

  if (!params)
  {
    if (t.inFleet)
    {
      m_fleet->remove(id);
      t.inFleet = false;
      m_agentsChanged = true;
    }

    return;
  }

  const std::optional<NavHitch>& hitch = c->hitch;
  const TransformComponent world = hierarchy::worldTransform(e);
  const float yaw = world.yaw();
  const glm::vec3 axle = params->axle;
  const glm::vec2 at =
      glm::vec2(world.position) +
      glm::vec2(glm::vec3(world.rotation * glm::vec3(axle.x, axle.y, 0)));

  if (!t.inFleet)
  {
    t.layers = c->layers;
    t.axle = axle;
    t.hitch = hitch;
    m_fleet->add(id, measured(e, *params, hitch), {at, yaw});
    t.inFleet = true;
    // Its parts leave the costmap.
    m_agentsChanged = true;
  }
  else
  {
    const bool reshaped =
        t.axle != axle || t.hitch != hitch || t.layers != c->layers;
    const NavAgentState* state = e.getComponent<const NavAgentState>();

    if (reshaped || !state || !sameParams(state->spec, params->spec))
    {
      // Measured again when a hitch, a load, the grip, its spec or its
      // component's fields changed.
      SFS_PROFILE_SCOPE("navigation/spec");
      t.layers = c->layers;
      t.axle = axle;
      t.hitch = hitch;
      m_fleet->setSpec(id, measured(e, *params, hitch));
      m_agentsChanged = m_agentsChanged || reshaped;
    }
  }

  // Moved by something else while it has no path, as when placed or
  // teleported: it is where it is now.
  const NavAgentState* state = e.getComponent<const NavAgentState>();

  if (state && !state->path() && !state->handDriven())
    placeStanding(id, hitch, at, yaw);
}

void NavigationSystem::syncAgents()
{
  if (!registry)
    return;

  forEachTracked([&](Entity::EntityId id, std::optional<Tracked>& t)
                 { syncAgent(id, *t); });
}

std::optional<NavigationSystem::Tracked>
NavigationSystem::trackedById(Entity::EntityId id) const
{
  return registry ? trackedOf(registry->getEntity(id)) : std::nullopt;
}

std::optional<NavigationSystem::Tracked>
NavigationSystem::trackedOf(const Entity& agent) const
{
  NavAgentComponent* c =
      registry ? registry->getComponent<NavAgentComponent>(agent) : nullptr;

  if (!c)
    return std::nullopt;

  Tracked t{.axle = c->givenAxle,
            .complaint = c->complaint,
            .entity = agent,
            .hitch = c->givenHitch,
            .layers = c->givenLayers};
  t.inFleet = m_fleet->has(agent.getId());
  return t;
}

void NavigationSystem::writeBack()
{
  forEachTracked(
      [&](Entity::EntityId, const std::optional<Tracked>& t)
      {
        const Entity& e = t->entity;
        const NavAgentState* state = e.getComponent<const NavAgentState>();

        if (!t->inFleet || !state || (!state->path() && !state->handDriven()))
          return;

        const nav::Pose2 p = state->where();
        TransformComponent world = hierarchy::worldTransform(e);
        world.setYaw(p.heading);
        const glm::vec3 axle =
            world.rotation * glm::vec3(t->axle.x, t->axle.y, 0.0f);
        world.position.x = p.position.x - axle.x;
        world.position.y = p.position.y - axle.y;
        hierarchy::setWorldTransform(e, world);

        if (!t->hitch)
          return;

        const Entity towed = t->hitch->towed;
        const std::optional<nav::Pose2> tp = state->towedPose();

        if (!tp || !registry->isValid(towed) ||
            !registry->hasComponent<TransformComponent>(towed))
          return;

        TransformComponent tw = hierarchy::worldTransform(towed);
        tw.setYaw(tp->heading);
        // Its pose is its axle's; its origin is NavHitch::axle behind that.
        const glm::vec2 origin =
            tp->position - math::directionOf(tp->heading) * t->hitch->axle;
        tw.position.x = origin.x;
        tw.position.y = origin.y;
        hierarchy::setWorldTransform(towed, tw);
      });
}

} // namespace sfs
