#include "engine/runtime/systems/navigationSystem.h"

#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/navAgentComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/components/vehicleComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/facilities/debugDraw.h"
#include "engine/runtime/facilities/physics3D.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/navigation/agentEvent.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/collisionSpace.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/traffic.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/navigation/vehicle/vehicleSpec.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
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

// How soon a new coarse graph is needed, in real seconds: soon, not now, as
// nobody stands for it.
constexpr std::chrono::seconds GRAPH_NEEDED_IN{3};

/**
 * An agent's frame: its reference point, the axle, on the ground, facing the
 * entity's +X.
 * @param e The agent's entity.
 * @param axle Its reference point in the entity's own frame.
 * @return The frame, in the world.
 */
glm::mat4 frameOf(const Entity& e, const glm::vec3& axle)
{
  return hierarchy::worldMatrix(e) * glm::translate(glm::mat4(1.0f), axle);
}

/**
 * A box collider's corners in a frame, as a Box3 bounding them there.
 * @param frameInverse The inverse of the frame's world matrix.
 * @param e The collider's entity.
 * @param c The collider.
 * @param heightOffset Metres added to its bottom and top.
 * @return The box; none when it has no extent on the ground.
 */
std::optional<nav::Box3> boxIn(const glm::mat4& frameInverse,
                               const Entity& e,
                               const BoxCollider3DComponent& c,
                               float heightOffset)
{
  const glm::mat4 m = frameInverse * hierarchy::worldMatrix(e);
  glm::vec3 lo(1e9f);
  glm::vec3 hi(-1e9f);

  for (int i = 0; i < 8; ++i)
  {
    const glm::vec3 corner = c.offset + 0.5f * c.size *
                                            glm::vec3(i & 1 ? 1.0f : -1.0f,
                                                      i & 2 ? 1.0f : -1.0f,
                                                      i & 4 ? 1.0f : -1.0f);
    const glm::vec3 p = glm::vec3(m * glm::vec4(corner, 1.0f));
    lo = glm::min(lo, p);
    hi = glm::max(hi, p);
  }

  if (hi.x <= lo.x || hi.y <= lo.y)
    return std::nullopt;

  nav::Box3 b;
  b.back = lo.x;
  b.front = hi.x;
  b.half = 0.5f * (hi.y - lo.y);
  b.shift = 0.5f * (hi.y + lo.y);
  b.bottom = lo.z + heightOffset;
  b.top = hi.z + heightOffset;
  return b;
}

/**
 * Whether two agents plan the same: everything their spec gives but their
 * boxes and trailer, which specOf() makes from their parts.
 * @param a One agent's spec.
 * @param b The other's.
 * @return True when they plan the same.
 */
bool sameParams(const nav::AgentSpec& a, const nav::AgentSpec& b)
{
  const auto tie = [](const nav::AgentSpec& c)
  {
    return std::tie(c.kind,
                    c.search,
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
                    c.modes,
                    c.room);
  };
  return tie(a) == tie(b);
}

/**
 * Whether two hitches tow the same the same way.
 * @param a One hitch; none for nothing towed.
 * @param b The other.
 * @return True when they're the same.
 */
bool sameHitch(const std::optional<NavHitch>& a,
               const std::optional<NavHitch>& b)
{
  if (!a || !b)
    return !a && !b;

  return a->towed == b->towed && a->hitchBehind == b->hitchBehind &&
         a->drawbar == b->drawbar && a->axle == b->axle &&
         a->forwardLimit == b->forwardLimit &&
         a->reverseLimit == b->reverseLimit && a->rigid == b->rigid &&
         a->mount == b->mount;
}

/**
 * A debug line colour.
 * @param r Red, 0 to 1.
 * @param g Green, 0 to 1.
 * @param b Blue, 0 to 1.
 * @param a Opacity, 0 to 1.
 * @return The colour, packed for debugDraw().
 */
uint32_t color(float r, float g, float b, float a = 1.0f)
{
  return facility::DebugDraw::pack({r, g, b, a});
}

/**
 * Draws a footprint's outline.
 * @param lines Where it's drawn.
 * @param f The footprint.
 * @param z The height it's drawn at.
 * @param c Its colour.
 */
void drawFootprint(facility::DebugDraw lines,
                   const nav::Footprint& f,
                   float z,
                   uint32_t c)
{
  const glm::vec2 fw = math::directionOf(f.heading);
  const glm::vec2 l = math::leftOf(fw);
  std::array<glm::vec2, 4> p{f.centre + fw * f.half.x + l * f.half.y,
                             f.centre - fw * f.half.x + l * f.half.y,
                             f.centre - fw * f.half.x - l * f.half.y,
                             f.centre + fw * f.half.x - l * f.half.y};

  for (int i = 0; i < 4; ++i)
    lines.line(glm::vec3(p[i], z), glm::vec3(p[(i + 1) % 4], z), c);
}

} // namespace

// What an agent plans by, besides its boxes.
struct NavigationSystem::Params
{
  /** Its reference point in its entity's own frame. */
  glm::vec3 axle{0.0f};
  /** Its spec, its boxes and trailer left to specOf(). */
  nav::AgentSpec spec;
};

NavigationSystem::~NavigationSystem()
{
  // The fleet goes first, cancelling its jobs on the scheduler.
  m_fleet.reset();
  m_scheduler.reset();
}

void NavigationSystem::create()
{
  registerComponent<NavAgentComponent>();
  registerComponent<TransformComponent>();
  nav::vehicle::addKind();
  // Its tasks run on the scene's workers, in lockstep when the scene is, on
  // the scene's real-time clock (virtual under fixed frames).
  nav::PlanScheduler::Settings scheduling;
  scheduling.jobs = detail::HostAccess::jobs(*registry);
  scheduling.now = [clock = registry]
  { return facility::Time::in(clock).realNow(); };
  scheduling.pace = [clock = registry]
  { return facility::Time::in(clock).pace(); };
  m_scheduler = std::make_shared<nav::PlanScheduler>(std::move(scheduling));
  m_fleet = std::make_unique<nav::Fleet>(nav::Fleet::Settings{}, m_scheduler);
  // Its log lines name agents by their entities' names.
  m_fleet->setNamer(
      [this](uint64_t id)
      {
        const std::optional<Tracked> t =
            registry ? trackedById(static_cast<Entity::EntityId>(id))
                     : std::nullopt;

        if (const NameComponent* name =
                t ? registry->getComponent<NameComponent>(t->entity) : nullptr)
          return name->name;

        return std::string();
      });
}

void NavigationSystem::update(double deltaTime)
{
  if (!registry)
    return;

  {
    SFS_PROFILE_SCOPE("navigation/sync agents");
    syncAgents();
  }
  {
    SFS_PROFILE_SCOPE("navigation/sync world");
    syncWorld();
  }
  m_fleet->update(deltaTime);

  for (nav::Fleet::Event& e : m_fleet->takeEvents())
  {
    const std::optional<Tracked> t =
        trackedById(static_cast<Entity::EntityId>(e.agent));

    if (!t)
      continue;

    // The fleet's 0 is no other agent.
    const std::optional<Tracked> other =
        e.other != 0 ? trackedById(static_cast<Entity::EntityId>(e.other))
                     : std::nullopt;
    send(t->entity,
         nav::AgentEvent{std::move(e), other ? other->entity : Entity{}});
  }

  writeBack();
  draw();
}

void NavigationSystem::onEntityRemoved(const Entity& entity)
{
  const auto id = static_cast<nav::Fleet::AgentId>(entity.getId());

  if (m_fleet->has(id))
  {
    m_fleet->remove(id);
    // Its parts are back among the statics.
    m_revision = ~0ull;
  }
}

std::vector<ModuleSetting> NavigationSystem::settings()
{
  std::vector<ModuleSetting> out;
  const bool debug = debugFeatures::enabled();
  const auto toggle = [&](const char* label, bool& value)
  {
    ModuleSetting s;
    s.label = label;
    s.type = ModuleSetting::Type::Bool;
    s.enabled = debug;
    s.getBool = [&value] { return value; };
    s.setBool = [&value](bool v) { value = v; };
    out.push_back(std::move(s));
  };
  toggle("Draw paths", m_drawPaths);
  toggle("Draw claims", m_drawClaims);
  toggle("Draw blocked ways", m_drawBlocked);
  {
    ModuleSetting s;
    s.label = "Agents";
    s.type = ModuleSetting::Type::Text;
    s.getText = [this]
    {
      using State = nav::Fleet::State;
      // How many are in each state, Blocked being the last.
      std::array<int, static_cast<std::size_t>(State::Blocked) + 1> n{};
      int agents = 0;

      forEachTracked(
          [&](Entity::EntityId id, const std::optional<Tracked>& t)
          {
            if (t->inFleet)
            {
              ++n[static_cast<std::size_t>(m_fleet->state(id))];
              ++agents;
            }
          });

      const auto count = [&](State state)
      { return std::to_string(n[static_cast<std::size_t>(state)]); };
      return std::to_string(agents) + " (" + count(State::Moving) +
             " moving, " + count(State::Planning) + " planning, " +
             count(State::Yielding) + " giving way, " + count(State::Blocked) +
             " blocked)";
    };
    out.push_back(std::move(s));
  }
  forEachTracked(
      [&](Entity::EntityId id, const std::optional<Tracked>& t)
      {
        if (!t->inFleet)
          return;

        ModuleSetting s;
        s.label = "Agent " + std::to_string(id);
        s.type = ModuleSetting::Type::Text;
        s.getText = [this, id = id]
        {
          const nav::Fleet::Counters c = m_fleet->counters(id);
          char buf[160];
          std::snprintf(buf,
                        sizeof buf,
                        "%s, %.1f m/s, plans %d (for traffic %d)",
                        nav::toString(m_fleet->state(id)),
                        std::abs(m_fleet->speed(id)),
                        c.plans,
                        c.replans);
          return std::string(buf);
        };
        out.push_back(std::move(s));
      });

  return out;
}

std::optional<nav::AgentPlan> NavigationSystem::ahead(const Entity& agent)
{
  return m_fleet->ahead(agent.getId());
}

void NavigationSystem::cancel(const Entity& agent)
{
  m_fleet->cancel(agent.getId());
}

void NavigationSystem::cooperate(const Entity& a, const Entity& b, bool on)
{
  m_fleet->cooperate(a.getId(), b.getId(), on);
}

void NavigationSystem::handBack(const Entity& agent)
{
  m_fleet->handBack(agent.getId());
}

bool NavigationSystem::handDriven(const Entity& agent) const
{
  return m_fleet->handDriven(agent.getId());
}

std::shared_ptr<const nav::LaneGraph>
NavigationSystem::laneGraph(const std::string& name) const
{
  const auto it = m_laneGraphs.find(name);
  return it == m_laneGraphs.end() ? nullptr : it->second;
}

bool NavigationSystem::planAhead(const Entity& agent, nav::PlanAsk ask)
{
  syncSpeedCaps();
  return m_fleet->planAhead(agent.getId(), std::move(ask));
}

nav::AgentPlan NavigationSystem::planNow(const Entity& agent, nav::PlanAsk ask)
{
  syncSpeedCaps();
  return m_fleet->planNow(agent.getId(), std::move(ask));
}

void NavigationSystem::refresh(const Entity& agent)
{
  const std::optional<Tracked> t = trackedOf(agent);
  const nav::AgentSpec* given =
      t && t->inFleet ? m_fleet->spec(agent.getId()) : nullptr;

  if (given)
    m_fleet->setSpec(agent.getId(), specOf(*t, *given));
}

uint64_t NavigationSystem::requestGoal(const Entity& agent,
                                       const nav::AgentGoal& goal)
{
  return requestGoals(agent, {goal});
}

uint64_t NavigationSystem::requestGoals(const Entity& agent,
                                        std::vector<nav::AgentGoal> goals,
                                        std::function<bool(nav::Pose2)> test)
{
  syncAgents();
  return m_fleet->requestGoals(
      agent.getId(), std::move(goals), std::move(test));
}

void NavigationSystem::setCoarseEdges(std::vector<nav::CoarseGraph::Edge> edges)
{
  if (edges == m_coarseEdges)
    return;

  m_coarseEdges = std::move(edges);
  m_edgesDirty = true;
}

void NavigationSystem::setControls(const Entity& agent,
                                   const nav::Controls& controls)
{
  m_fleet->setControls(agent.getId(), controls);
}

void NavigationSystem::setCostLayer(const std::string& name,
                                    std::shared_ptr<const nav::CostLayer> layer)
{
  if (layer)
    m_costs[name] = std::move(layer);
  else
    m_costs.erase(name);

  m_worldDirty = true;
}

void NavigationSystem::setGround(std::function<float(glm::vec2)> ground)
{
  m_ground = std::move(ground);
  ++m_groundKey;

  if (m_givenSpace || !m_statics)
    return;

  // The coarse graph is a corridor only, so it stays as it was made, and one
  // being made for the old space is taken for the new one.
  const std::shared_ptr<const nav::Space> old = m_space;
  m_space = spaceOver(m_statics);

  if (m_graphFor == old)
    m_graphFor = m_space;

  m_worldDirty = true;
}

void NavigationSystem::setLaneGraph(const std::string& name,
                                    std::shared_ptr<const nav::LaneGraph> graph)
{
  if (graph)
    m_laneGraphs[name] = std::move(graph);
  else
    m_laneGraphs.erase(name);
}

void NavigationSystem::setPath(const Entity& agent,
                               std::shared_ptr<const nav::AgentPath> path)
{
  syncAgents();
  m_fleet->setPath(agent.getId(), std::move(path));
}

void NavigationSystem::setPlanning(const Entity& agent, bool planning)
{
  m_fleet->setPlanning(agent.getId(), planning);
}

void NavigationSystem::setPriorityProvider(
    std::function<int(const Entity&)> priority)
{
  m_priority = std::move(priority);
}

void NavigationSystem::setRigProvider(
    std::function<nav::vehicle::Rig(const Entity&)> rig)
{
  m_rig = std::move(rig);
}

void NavigationSystem::setSpace(std::shared_ptr<const nav::Space> space)
{
  m_givenSpace = std::move(space);
  m_revision = ~0ull;
}

bool NavigationSystem::solid(const Entity& agent) const
{
  const auto id = static_cast<nav::Fleet::AgentId>(agent.getId());
  const NavAgentComponent* component =
      agent.getComponent<const NavAgentComponent>();
  return component ? m_fleet->solid(id, component->speedCap)
                   : m_fleet->solid(id);
}

nav::Fleet::State NavigationSystem::state(const Entity& agent) const
{
  return m_fleet->state(agent.getId());
}

bool NavigationSystem::takeWheel(const Entity& agent)
{
  // Driven from where it stands now, even when put somewhere since the last
  // update.
  if (const std::optional<Tracked> t = trackedOf(agent);
      t && t->inFleet && !m_fleet->path(agent.getId()) &&
      !m_fleet->handDriven(agent.getId()))
  {
    const TransformComponent world = hierarchy::worldTransform(agent);
    const glm::vec3 axle = t->axle;
    const glm::vec2 at =
        glm::vec2(world.position) +
        glm::vec2(glm::vec3(world.rotation * glm::vec3(axle.x, axle.y, 0)));
    m_fleet->place(agent.getId(), {at, world.yaw()});
  }

  return m_fleet->takeWheel(agent.getId());
}

std::shared_ptr<const nav::CostLayer> NavigationSystem::combinedCost() const
{
  if (m_costs.empty())
    return nullptr;

  std::vector<std::shared_ptr<const nav::CostLayer>> layers;

  for (const auto& [name, layer] : m_costs)
    layers.push_back(layer);

  return std::make_shared<nav::CombinedCost>(std::move(layers));
}

void NavigationSystem::draw()
{
  if (!debugFeatures::enabled() ||
      !(m_drawPaths || m_drawClaims || m_drawBlocked))
    return;

  const facility::DebugDraw lines = debugDraw();

  if (!lines.enabled())
    return;

  const float z = 0.15f;

  forEachTracked(
      [&](Entity::EntityId id, const std::optional<Tracked>& t)
      {
        if (!t->inFleet)
          return;

        const nav::Fleet::State st = m_fleet->state(id);

        if (m_drawPaths)
        {
          const uint32_t forward = color(0.2f, 0.9f, 0.3f);
          const uint32_t back = color(1.0f, 0.55f, 0.1f);

          if (const nav::AgentPath* path = m_fleet->path(id))
          {
            const auto& s = path->samples;
            float last = -1.0f;
            std::size_t from = 0;

            for (std::size_t k = 1; k < s.size(); ++k)
              if (s[k].s - last >= 0.5f || k + 1 == s.size())
              {
                lines.line(glm::vec3(s[from].pose.position, z),
                           glm::vec3(s[k].pose.position, z),
                           s[k].gear < 0 ? back : forward);
                from = k;
                last = s[k].s;
              }
          }

          for (const nav::AgentGoal& g : m_fleet->goals(id))
          {
            const glm::vec2 f = math::directionOf(g.pose.heading);
            lines.line(glm::vec3(g.pose.position, z),
                       glm::vec3(g.pose.position + 2.0f * f, z),
                       color(0.3f, 0.6f, 1.0f));
          }
        }

        if (m_drawClaims)
        {
          const uint32_t mine = st == nav::Fleet::State::Yielding
                                    ? color(1.0f, 0.9f, 0.1f)
                                    : color(0.6f, 0.6f, 1.0f, 0.6f);

          for (const nav::Footprint& f : m_fleet->footprint(id))
            drawFootprint(lines, f, z, mine);

          if (const nav::AgentPath* path = m_fleet->path(id))
          {
            const float s0 = m_fleet->along(id);
            float last = -1e9f;
            const nav::AgentSpec* spec = m_fleet->spec(id);
            const auto kind =
                spec ? nav::AgentKinds::find(spec->kind) : nullptr;

            for (const auto& p : path->samples)
              if (kind && p.s > s0 && p.s - last >= 2.0f &&
                  p.s - s0 <
                      8.0f * std::max(1.0f, std::abs(m_fleet->speed(id))))
              {
                last = p.s;

                for (const nav::Footprint& f :
                     kind->footprint(*spec, p.pose, p.hitch))
                  drawFootprint(lines, f, z, color(0.6f, 0.6f, 1.0f, 0.3f));
              }
          }
        }

        if (m_drawBlocked && st == nav::Fleet::State::Blocked)
        {
          const uint32_t red = color(1.0f, 0.1f, 0.1f);

          for (const nav::Footprint& f : m_fleet->footprint(id))
            drawFootprint(lines, f, z + 0.05f, red);

          for (const nav::Space::Hit& h : m_fleet->blockers(id))
          {
            lines.line(glm::vec3(h.point + glm::vec2(-0.5f, -0.5f), z),
                       glm::vec3(h.point + glm::vec2(0.5f, 0.5f), z),
                       red);
            lines.line(glm::vec3(h.point + glm::vec2(-0.5f, 0.5f), z),
                       glm::vec3(h.point + glm::vec2(0.5f, -0.5f), z),
                       red);
            lines.line(glm::vec3(h.point, 0.0f), glm::vec3(h.point, 3.0f), red);
          }
        }
      });
}

template <typename TFn>
void NavigationSystem::forEachTracked(TFn&& fn) const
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

std::optional<NavigationSystem::Params> NavigationSystem::paramsOf(Tracked& t)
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

  const auto complain = [&](const std::string& why) -> std::optional<Params>
  {
    std::string& said = t.complaint;

    if (said != why)
      LOG_ERROR("NavigationSystem: " + m_fleet->nameOf(agent.getId()) + " " +
                why + ": left out");

    said = why;
    return std::nullopt;
  };
  Params p;
  p.spec.kind = c->kind;
  p.spec.search = c->search;
  p.spec.room = c->room;

  if (c->kind == "vehicle")
  {
    // A vehicle moves as its VehicleSpec says, with what it tows and
    // carries and the grip under it.
    const VehicleComponent* v =
        registry->getComponent<const VehicleComponent>(agent);

    if (!v)
      return complain("is a vehicle with no VehicleComponent");

    const VehicleSpec* spec = v->spec.get();

    if (!spec)
      return complain(v->spec.empty()
                          ? "has a VehicleComponent with no spec"
                          : "has a VehicleComponent whose spec " +
                                v->spec.asset().reference() + " can't be read");

    nav::vehicle::Rig rig = m_rig ? m_rig(agent) : nav::vehicle::Rig{};
    rig.effort = c->effort;
    nav::vehicle::applySpec(p.spec, *spec, rig);
    // Its reference point is the spec's, else the rig's measured axle.
    p.axle = spec->axle != glm::vec3(0.0f) ? spec->axle
                                           : glm::vec3(rig.axle, 0.0f, 0.0f);
  }
  else if (!nav::AgentKinds::find(c->kind))
    return complain("has an unknown kind '" + c->kind + "'");

  t.complaint.clear();
  return p;
}

bool NavigationSystem::partOfAgent(const Entity& e) const
{
  bool part = false;

  forEachTracked(
      [&](Entity::EntityId, const std::optional<Tracked>& t)
      {
        if (part || !t->inFleet)
          return;

        part = e == t->entity || hierarchy::isAncestor(t->entity, e) ||
               (t->hitch && registry->isValid(t->hitch->towed) &&
                (e == t->hitch->towed ||
                 hierarchy::isAncestor(t->hitch->towed, e)));
      });

  return part;
}

std::shared_ptr<const nav::Space> NavigationSystem::spaceOver(
    std::shared_ptr<const CollisionWorld3D> statics) const
{
  nav::CollisionSpace::Options o;
  o.ground = m_ground;
  o.groundKey = m_groundKey;
  o.layers = m_layers;
  return std::make_shared<nav::CollisionSpace>(
      std::vector<std::shared_ptr<const CollisionWorld3D>>{std::move(statics)},
      std::move(o));
}

nav::AgentSpec NavigationSystem::specOf(const Tracked& t,
                                        const nav::AgentSpec& params) const
{
  const Entity& agent = t.entity;
  nav::AgentSpec s = params;
  s.boxes.clear();
  s.trailer.reset();

  Entity towed;

  if (t.hitch)
    towed = t.hitch->towed;

  const bool tows = t.hitch && registry->isValid(towed);
  const glm::mat4 frame = frameOf(agent, t.axle);
  const glm::mat4 own = glm::inverse(frame);
  // Rotation and position only: a part's scale stays in its own corners.
  const auto unscaled = [](glm::mat4 m)
  {
    for (int k = 0; k < 3; ++k)
      m[k] = glm::vec4(glm::normalize(glm::vec3(m[k])), 0.0f);

    return m;
  };
  const glm::mat4 agentOwn =
      glm::inverse(unscaled(hierarchy::worldMatrix(agent)));
  const glm::mat4 towedOwn =
      tows ? glm::inverse(unscaled(hierarchy::worldMatrix(towed)))
           : glm::mat4(1.0f);
  const glm::mat4 trailerFrame =
      tows ? glm::inverse(hierarchy::worldMatrix(towed)) : glm::mat4(1.0f);
  std::optional<nav::Box3> trailerBox;
  const auto addBox = [&](const Entity& e, const BoxCollider3DComponent& box)
  {
    if (box.trigger)
      return;

    if (tows && t.hitch->rigid &&
        (e == towed || hierarchy::isAncestor(towed, e)))
    {
      // Mounted: one of its own boxes in the agent's own level frame, from
      // the reference point, measured by nav::mountedBox(). It's placed as
      // NavHitch::mount holds it, else where it's held now relative to the
      // agent.
      const glm::mat4 part =
          t.hitch->mount
              ? *t.hitch->mount * towedOwn * hierarchy::worldMatrix(e)
              : agentOwn * hierarchy::worldMatrix(e);
      s.boxes.push_back(nav::mountedBox(
          glm::translate(
              glm::mat4(1.0f), glm::vec3(-t.axle.x, -t.axle.y, 0.0f)) *
              part,
          box.offset - 0.5f * box.size,
          box.offset + 0.5f * box.size));
      return;
    }

    if (tows && (e == towed || hierarchy::isAncestor(towed, e)))
    {
      if (auto b = boxIn(trailerFrame, e, box, 0.0f))
      {
        // From its axle, Towed's frame, as the trailer swings on it.
        b->back -= t.hitch->axle;
        b->front -= t.hitch->axle;

        if (!trailerBox)
          trailerBox = *b;
        else
        {
          // One box for the trailer, the bounds of its colliders.
          nav::Box3& tb = *trailerBox;
          const float lo = std::min(tb.shift - tb.half, b->shift - b->half);
          const float hi = std::max(tb.shift + tb.half, b->shift + b->half);
          tb.back = std::min(tb.back, b->back);
          tb.front = std::max(tb.front, b->front);
          tb.half = 0.5f * (hi - lo);
          tb.shift = 0.5f * (hi + lo);
          tb.bottom = std::min(tb.bottom, b->bottom);
          tb.top = std::max(tb.top, b->top);
        }
      }

      return;
    }

    if (e == agent || hierarchy::isAncestor(agent, e))
      if (const auto b = boxIn(own, e, box, t.axle.z))
        s.boxes.push_back(*b);
  };

  for (auto [e, boxCollider3D] : registry->query<BoxCollider3DComponent>())
    addBox(e, boxCollider3D);

  if (tows && !t.hitch->rigid && trailerBox)
  {
    nav::AgentSpec::Towed tw;
    tw.hitchBehind = t.hitch->hitchBehind;
    tw.drawbar = t.hitch->drawbar;
    tw.box = *trailerBox;
    tw.forwardLimit = glm::radians(t.hitch->forwardLimit);
    tw.reverseLimit = glm::radians(t.hitch->reverseLimit);
    s.trailer = tw;
  }

  return s;
}

void NavigationSystem::submitGraph(
    const char* label,
    std::function<std::any(const std::atomic<bool>&)> build)
{
  m_graphFor = m_space;
  m_graphJob = m_scheduler->submitOne(
      0, label, time().realNow() + GRAPH_NEEDED_IN, std::move(build));
  m_edgesDirty = false;
}

void NavigationSystem::syncAgents()
{
  if (!registry)
    return;

  forEachTracked(
      [&](Entity::EntityId id, std::optional<Tracked>& tracked)
      {
        Tracked& t = *tracked;
        const Entity& e = t.entity;
        const NavAgentComponent* c =
            registry->getComponent<const NavAgentComponent>(e);

        if (!c)
        {
          LOG_ERROR("NavigationSystem: " + m_fleet->nameOf(id) +
                    " has no NavAgentComponent at its sync: skipped");
          return;
        }

        // Left out, or with nothing it can plan by, which is logged: out of
        // the fleet.
        const std::optional<Params> params =
            c->active ? paramsOf(t) : std::optional<Params>{};

        if (!params)
        {
          if (t.inFleet)
          {
            m_fleet->remove(id);
            t.inFleet = false;
            m_revision = ~0ull;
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
          m_fleet->add(id, specOf(t, params->spec), {at, yaw});
          t.inFleet = true;
          // Its parts leave the statics.
          m_revision = ~0ull;
        }
        else
        {
          const bool reshaped = t.axle != axle || !sameHitch(t.hitch, hitch) ||
                                t.layers != c->layers;

          const nav::AgentSpec* given = m_fleet->spec(id);

          if (reshaped || !given || !sameParams(*given, params->spec))
          {
            // Re-derived when a hitch, a load, the grip, its spec or its fields
            // changed.
            SFS_PROFILE_SCOPE("navigation/spec");
            t.layers = c->layers;
            t.axle = axle;
            t.hitch = hitch;
            m_fleet->setSpec(id, specOf(t, params->spec));

            if (reshaped)
              m_revision = ~0ull;
          }
        }

        m_fleet->setPriority(id, m_priority ? m_priority(e) : c->priority);

        // Moved by something else while it has no path, as when placed or
        // teleported: it is where it is now.
        if (!m_fleet->path(id) && !m_fleet->handDriven(id))
        {
          // Its trailer as it was left: the angle between the two.
          float swung = 0.0f;

          if (hitch && !hitch->rigid && registry->isValid(hitch->towed) &&
              registry->hasComponent<TransformComponent>(hitch->towed))
            swung = math::wrapAngle(
                yaw - hierarchy::worldTransform(hitch->towed).yaw());

          const nav::Pose2 p = m_fleet->pose(id);

          if (glm::length(p.position - at) > 0.01f ||
              std::abs(math::wrapAngle(p.heading - yaw)) > 0.002f)
            m_fleet->place(id, {at, yaw}, swung);
          else
            m_fleet->setHitch(id, swung);
        }
      });
  syncSpeedCaps();
}

void NavigationSystem::syncSpeedCaps()
{
  for (auto [entity, agent] : getEntities<NavAgentComponent>())
    m_fleet->setSpeedCap(
        static_cast<nav::Fleet::AgentId>(entity.getId()), agent.speedCap);
}

void NavigationSystem::syncWorld()
{
  const facility::Physics3D solids = physics();
  bool rebuilt = false;

  if (m_givenSpace)
  {
    if (m_space != m_givenSpace)
    {
      m_space = m_givenSpace;
      rebuilt = true;
    }
  }
  else if (solids.available() && solids.revision() != m_revision)
  {
    m_revision = solids.revision();
    uint32_t layers = 0;
    bool any = false;

    forEachTracked(
        [&](Entity::EntityId id, const std::optional<Tracked>& t)
        {
          if (t->inFleet)
          {
            layers |= t->layers;
            any = true;
          }
        });

    m_layers = any ? layers : ~0u;
    m_statics =
        solids.snapshot([this](const EntityView& e)
                        { return !partOfAgent(registry->getEntity(e)); });
    m_space = spaceOver(m_statics);
    rebuilt = true;
  }

  if (rebuilt && m_space)
  {
    // The coarse graph of the new statics. Long trips plan without a corridor
    // till it's in.
    if (m_graphJob)
      m_scheduler->cancel(m_graphJob);

    submitGraph(
        "coarse graph",
        [space = m_space, edges = m_coarseEdges](const std::atomic<bool>&)
        {
          auto built = nav::CoarseGraph::build(*space, space->bounds());

          for (const nav::CoarseGraph::Edge& e : edges)
            built->addEdge(e.a, e.b, e.factor, e.width);

          return std::any(std::shared_ptr<const nav::CoarseGraph>(built));
        });
    m_worldDirty = true;
  }

  // The game's edges changed: the graph is made again with them, from the
  // one there is, once no graph's being made.
  if (m_edgesDirty && !m_graphJob && m_space && m_fleet->world().graph)
    submitGraph("coarse graph edges",
                [graph = m_fleet->world().graph,
                 edges = m_coarseEdges](const std::atomic<bool>&)
                {
                  return std::any(std::shared_ptr<const nav::CoarseGraph>(
                      graph->withEdges(edges)));
                });

  std::shared_ptr<const nav::CoarseGraph> graph = m_fleet->world().graph;

  if (m_graphJob)
  {
    const nav::PlanScheduler::Collected c = m_scheduler->collect(m_graphJob);

    for (const std::any& leg : c.legs)
      if (const auto* built =
              std::any_cast<std::shared_ptr<const nav::CoarseGraph>>(&leg);
          built && m_graphFor == m_space)
      {
        graph = *built;
        m_worldDirty = true;
      }

    if (c.state != nav::PlanScheduler::State::Queued &&
        c.state != nav::PlanScheduler::State::Running)
      m_graphJob = 0;
  }

  if (m_worldDirty && m_space)
  {
    // The old graph is of the old statics.
    if (rebuilt)
      graph = nullptr;

    m_fleet->setWorld(
        {.cost = combinedCost(), .graph = graph, .space = m_space});
    m_worldDirty = false;
  }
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
  t.inFleet = m_fleet->has(static_cast<nav::Fleet::AgentId>(agent.getId()));
  return t;
}

void NavigationSystem::writeBack()
{
  forEachTracked(
      [&](Entity::EntityId id, const std::optional<Tracked>& t)
      {
        if (!t->inFleet || (!m_fleet->path(id) && !m_fleet->handDriven(id)))
          return;

        const Entity& e = t->entity;
        const nav::Pose2 p = m_fleet->pose(id);
        TransformComponent world = hierarchy::worldTransform(e);
        world.setYaw(p.heading);
        const glm::vec3 axle =
            world.rotation * glm::vec3(t->axle.x, t->axle.y, 0.0f);
        world.position.x = p.position.x - axle.x;
        world.position.y = p.position.y - axle.y;
        hierarchy::setWorldTransform(e, world);

        // A mounted one is held where it's mounted by the game.
        if (!t->hitch || t->hitch->rigid)
          return;

        const Entity towed = t->hitch->towed;
        const std::optional<nav::Pose2> tp = m_fleet->towedPose(id);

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
