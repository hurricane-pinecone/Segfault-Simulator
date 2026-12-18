#pragma once

#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/ecs/system.h"
#include "engine/core/util/flatHashMap.h"
#include "engine/core/util/functionRef.h"
#include "engine/runtime/facilities/debugDraw.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sfs
{

/**
 * Navigation for AI agents, the entities with a NavAgentComponent: it plans
 * their ways round the scene's colliders on its planning scheduler, a
 * nav::PlanScheduler with one worker pool, deadline first and a fair turn per
 * agent, drives them along and settles who gives way when they meet. A game
 * sends an agent somewhere with requestGoal() and hears how it went as
 * nav::AgentEvent news, sent with the agent as it happens; it never moves the
 * agent itself meanwhile: the system writes the agent's transform, and its
 * trailer's, each update.
 *
 * What's solid comes from PhysicsSystem3D: a frozen copy of the colliders
 * that aren't dynamic, PhysicsSystem3D::snapshot(), taken again when
 * PhysicsSystem3D::staticRevision() changes or an agent joins, leaves or
 * changes shape, and kept as it was when it holds the same bodies. The coarse
 * graph long trips take their corridor from is built over them on the
 * scheduler, again only when they hold other bodies, and plans go on with the
 * graph there was till the new one is in. The
 * colliders' heights are over the ground setGround() gives; a new ground
 * applies to the plans and checks after it with the same frozen colliders and
 * coarse graph. Agents leave themselves out. One with nothing to do, or held
 * by its game, is solid to the others' plans; one moving never is, as they
 * keep out of each other's reservations by rank instead, through nav::Fleet
 * and nav::Traffic. A game adds what ground costs with setCostLayer(), the
 * layers multiplying, and who goes first by writing each agent's
 * NavAgentComponent::priority, which the fleet reads live.
 *
 * What an agent plans by comes from its kind, nav::AgentKind::paramsOf(),
 * and its boxes from its colliders, nav::specOf(). An agent of kind
 * "vehicle" needs a VehicleComponent: its motion is derived from that
 * component's VehicleSpec and its rig, from setRigProvider(): the mass it
 * moves, the grip under it and a measured wheelbase. One whose kind can't
 * plan it is left out, with an error logged.
 *
 * Everything its plans share and keep between them is the scene's own
 * nav::PlanningState, planningState(): its agent kinds, "vehicle" built in,
 * and each kind's path searches, the vehicle's
 * nav::vehicle::searches(state) besides its built-in "hybridAStar", picked by
 * the component's fields; the clearance fields and probes kept over the
 * frozen colliders; and the searches left at their budget caps, kept for
 * PlanningState::Settings::keptSteps steps and let go by the step count.
 *
 * What the game keeps on an agent's NavAgentComponent it writes there: what
 * it tows, `hitch`, how fast it may go, `speedCap`, and whether it's an agent
 * now, `active`. The system reads them at its update and before every order
 * that plans. Game code gives orders and reads agents through its
 * navigation() facility, facility::Navigation, never by looking it up.
 *
 * Debug views of paths, claims and what blocks a way are drawn with
 * debugDraw() while debugFeatures::enabled(), switched on in settings(). A
 * scene lists it by name, "NavigationSystem", after "PhysicsSystem3D".
 *
 * Its sources are split by part: this file's orders and queries,
 * navigationAgents.cpp's mirror of the agents' components in the fleet,
 * navigationWorld.cpp's frozen colliders and coarse graph, and
 * navigationDebugDraw.cpp's debug views and settings.
 */
class NavigationSystem : public System
{
public:
  NavigationSystem() = default;
  NavigationSystem(const NavigationSystem&) = delete;
  ~NavigationSystem() override;
  NavigationSystem& operator=(const NavigationSystem&) = delete;

  /**
   * An agent's look-ahead plan, once it's finished; nav::Fleet::ahead().
   * @param agent the agent's entity
   * @return the plan; none while it's on the way, or with none asked
   */
  std::optional<nav::AgentPlan> ahead(const Entity& agent);

  /**
   * Stops an agent and forgets its goal.
   * @param agent the agent's entity
   */
  void cancel(const Entity& agent);

  /**
   * The game's own edges on the coarse graph, as setCoarseEdges() gave them.
   * @return the edges
   */
  inline const std::vector<nav::CoarseGraph::Edge>& coarseEdges() const
  {
    return m_coarseEdges;
  }

  /**
   * Everything about the agents: their paths, claims and counters.
   * @return the fleet
   */
  inline const nav::Fleet& fleet() const { return *m_fleet; }

  /**
   * Stands an agent driven by hand where it is and gives it back to the
   * navigation.
   * @param agent the agent's entity
   */
  void handBack(const Entity& agent);

  /**
   * A lane graph the game gave by setLaneGraph().
   * @param name its name
   * @return the graph; null for none by that name
   */
  std::shared_ptr<const nav::LaneGraph>
  laneGraph(const std::string& name) const;

  /**
   * Plans an agent's next way ahead; nav::Fleet::planAhead().
   * @param agent the agent's entity
   * @param ask what to plan
   * @return whether it was started
   */
  bool planAhead(const Entity& agent, nav::PlanAsk ask);

  /**
   * The scene's planning state: its agent kinds, and what its plans share and
   * keep between them. A game hands it to the plans it asks for itself, in
   * their requests, so they share the scene's fields, tables and kept
   * searches.
   * @return the state, shared
   */
  inline const std::shared_ptr<nav::PlanningState>& planningState() const
  {
    return m_planning;
  }

  /**
   * Plans now on this thread: only for a check that truly needs its answer
   * this frame; anything else goes through scheduler().
   * @param agent the agent's entity
   * @param ask what to plan
   * @return the plan
   */
  nav::AgentPlan planNow(const Entity& agent, nav::PlanAsk ask);

  /**
   * Reads an agent's colliders and fields again, after changing them.
   * @param agent the agent's entity
   */
  void refresh(const Entity& agent);

  /**
   * Sends an agent somewhere: a new request, the last one counting.
   * @param agent the agent's entity
   * @param goal where to
   * @return the request's id
   */
  uint64_t requestGoal(const Entity& agent, const nav::AgentGoal& goal);

  /**
   * Sends an agent to the nearest of several goals, or anywhere `goalTest`
   * accepts.
   * @param agent the agent's entity
   * @param goals where to
   * @param goalTest what else counts as there; empty for only the goals
   * @return the request's id
   */
  uint64_t requestGoals(const Entity& agent,
                        std::vector<nav::AgentGoal> goals,
                        std::function<bool(nav::Pose2)> goalTest = {});

  /**
   * THE planning scheduler: every path job of the scene, the agents', the
   * coarse graph's and a game's own, runs on its one pool.
   * @return the scheduler
   */
  inline nav::PlanScheduler& scheduler() { return *m_scheduler; }

  /**
   * The game's own edges on the coarse graph, such as its dirt paths,
   * cheaper to route along so long trips' corridors take them, replacing the
   * last ones. They're put on the graph as it is, and on every one built
   * after, on the scheduler by nav::CoarseGraph::withEdges(), which prices
   * only the cells round what came or went again. Plans holding the old
   * graph finish on it.
   * @param edges the edges
   */
  void setCoarseEdges(std::vector<nav::CoarseGraph::Edge> edges);

  /**
   * Steers an agent driven by hand since takeWheel().
   * @param agent the agent's entity
   * @param controls the driver's controls
   */
  void setControls(const Entity& agent, const nav::Controls& controls);

  /**
   * Sets a ground cost by name; all of them multiply.
   * @param name its name
   * @param layer the cost; null to remove it
   */
  void setCostLayer(const std::string& name,
                    std::shared_ptr<const nav::CostLayer> layer);

  /**
   * Sets the ground the colliders' heights are measured from; level at 0
   * until it's set. The space over the frozen colliders is made again over
   * the new ground, with a ground key of its own, so plans and checks started
   * after it go by it at once. The colliders aren't frozen again and the
   * coarse graph isn't built again, and every plan already under way keeps
   * the space, and so the ground, it started with. A space the game gave by
   * setSpace() has its own ground.
   * @param ground the ground, read from planning threads and never changed
   *   once given; null for level at 0
   */
  void setGround(std::shared_ptr<const nav::Ground> ground);

  /**
   * Sets a lane graph by name, the game's own, such as its roads or aisles:
   * long trips along it plan with vehicle::planLaneTrip(). It's replaced
   * whole when the game's lanes change; plans holding the old one finish on
   * it.
   * @param name its name
   * @param graph the graph; null to remove it
   */
  void setLaneGraph(const std::string& name,
                    std::shared_ptr<const nav::LaneGraph> graph);

  /**
   * Has an agent drive a path the game made, such as a patrol route, claimed
   * like any other; on the move, at its speed when the path goes on in the
   * gear it moves in, as nav::Fleet::setPath() does.
   * @param agent the agent's entity
   * @param path the path, starting where the agent is
   */
  void setPath(const Entity& agent, std::shared_ptr<const nav::AgentPath> path);

  /**
   * Says the game is planning an agent's next path, so it's never a static
   * obstacle meanwhile; nav::Fleet::setPlanning().
   * @param agent the agent's entity
   * @param planning whether it is
   */
  void setPlanning(const Entity& agent, bool planning);

  /**
   * Sets a vehicle agent's rig, asked each update: the mass it moves besides
   * its own, what it tows and carries, the grip under it from its tyres and
   * the surface, and its measured wheelbase, as nav::vehicle::Rig holds them.
   * Its effort is always its component's. The game's own planners derive
   * their spec from the same function, nav::vehicle::applySpec(), so planner
   * and driver go by one spec. Without one there's no load and the grip is
   * 0.6, firm dry ground.
   * @param rig an agent's rig
   */
  void setRigProvider(std::function<nav::vehicle::Rig(const Entity&)> rig);

  /**
   * Has the agents plan in this space instead of the physics' colliders, as
   * with no PhysicsSystem3D.
   * @param space the space; null for the colliders again
   */
  void setSpace(std::shared_ptr<const nav::Space> space);

  std::vector<ModuleSetting> settings() override;

  /**
   * The planning scheduler, shared, for a game's job handles that may
   * outlive this system: they're cancelled on the scheduler they were given,
   * never a dangling one.
   * @return the scheduler
   */
  inline std::shared_ptr<nav::PlanScheduler> sharedScheduler() const
  {
    return m_scheduler;
  }

  /**
   * THE stand-here check of an agent over the world as it stands now, to ask
   * on any thread (nav::Fleet::standCheck()).
   * @param agent the agent's entity
   * @param ask its trailer's angle, mode, spec and what's left out
   * @return the check
   */
  nav::StandCheck standCheck(const Entity& agent, nav::StandAsk ask) const;

  /**
   * What an agent touches standing at a pose now (nav::Fleet::standHit()).
   * @param agent the agent's entity
   * @param pose where it would stand, its reference point's pose
   * @param ask its trailer's angle, mode, spec and what's left out
   * @return what it touches; nothing when it stands clear, or it isn't an
   *   agent
   */
  std::optional<nav::Space::Hit> standHit(const Entity& agent,
                                          nav::Pose2 pose,
                                          const nav::StandAsk& ask) const;

  /**
   * A driver, such as a player, takes the wheel: the agent's goal or path is
   * dropped, and the system moves it each update by the controls last given,
   * by its kind's own motion from its spec, nav::Fleet::takeWheel() and for a
   * vehicle nav::vehicle::HandDrive, no faster than its speed cap. It writes
   * the agent's transform, and its trailer's, as for any agent, till
   * handBack() stands it where it is, and it's solid to the other agents
   * meanwhile.
   * @param agent the agent's entity
   * @return false if it isn't an agent, or its kind can't be driven by hand
   */
  bool takeWheel(const Entity& agent);

  /**
   * THE check of a way a game laid itself for a vehicle agent, over the
   * scene's solids (nav::vehicle::touchesAlong()).
   * @param agent the agent's entity
   * @param spec the spec it drives the way with; null for its own
   * @param mode the mode it drives the way in
   * @param from where the way starts, its reference point's pose
   * @param hitch its trailer's angle there
   * @param segments the way
   * @param endAgainst the solids its end is meant to meet
   * @return where it first touches, in metres along it; nothing when it's
   *   clear or it isn't a vehicle agent
   */
  std::optional<float>
  touchesAlong(const Entity& agent,
               const nav::AgentSpec* spec,
               int mode,
               nav::Pose2 from,
               float hitch,
               std::span<const nav::vehicle::Segment> segments,
               std::span<const uint64_t> endAgainst) const;

  /**
   * What the agents plan in: the scene's world, the physics' colliders that
   * aren't agents' parts (or the space setSpace() gave), what ground costs,
   * the coarse graph and the planning state, with no agent in it.
   * @return the world; one with no space before the first update
   */
  inline const nav::World& world() const { return m_fleet->world(); }

  /**
   * The world an agent's plans see (nav::Fleet::worldFor()): world() with the
   * other agents that stand in its way as solids, when `ask` wants them, and
   * the agents and colliders it leaves out left out.
   * @param agent the agent's entity
   * @param ask whether the others count and what's left out
   * @return the world, frozen: safe to plan in on any thread
   */
  nav::World worldFor(const Entity& agent, const nav::WorldAsk& ask) const;

protected:
  void create() override;
  void onEntityRemoved(const Entity& entity) override;
  void update(double deltaTime) override;

private:
  /**
   * An agent as it stands: a view of its NavAgentComponent, made when it's
   * looked at and never kept.
   */
  struct Tracked
  {
    /** Its reference point in its entity's own frame. */
    glm::vec3& axle;
    /** The last complaint logged about it, so each is logged once. */
    std::string& complaint;
    /** Its entity. */
    Entity entity;
    /** What it tows, as its plan was last made with. */
    std::optional<NavHitch>& hitch;
    /** Whether it's in the fleet. */
    bool inFleet = false;
    /** Its collider layers, as its plan was last made with. */
    uint32_t& layers;
  };

  /** An agent's id and its view, for forEachTracked(). */
  struct TrackedEntry
  {
    /** Its entity's id. */
    Entity::EntityId id;
    /** Its view. */
    std::optional<Tracked> t;
  };

  /**
   * Takes the coarse graph the scheduler finished, if one did.
   * @return the graph; null for none yet
   */
  std::shared_ptr<const nav::CoarseGraph> collectGraph();

  /**
   * The game's ground costs, all of them multiplied.
   * @return the cost; null with none
   */
  std::shared_ptr<const nav::CostLayer> combinedCost() const;

  /**
   * Tells the profiler which bodies changed when the statics were frozen
   * again: the counters `navigation/statics added`, `navigation/statics
   * removed` and `navigation/statics moved` (its pose or shapes changed).
   * @param was the statics frozen before; null for none
   * @param now the statics frozen now
   */
  static void countStaticChanges(const CollisionWorld3D* was,
                                 const CollisionWorld3D& now);

  /** Draws the debug views switched on in settings(). */
  void draw();

  /**
   * Draws an agent's footprint and what blocks it, while it's blocked.
   * @param lines where it's drawn
   * @param id the agent
   */
  void drawBlocked(facility::DebugDraw lines, Entity::EntityId id) const;

  /**
   * Draws an agent's claims: its footprint now and along its path ahead.
   * @param lines where it's drawn
   * @param id the agent
   */
  void drawClaims(facility::DebugDraw lines, Entity::EntityId id) const;

  /**
   * Draws an agent's path, by gear, and its goals.
   * @param lines where it's drawn
   * @param id the agent
   */
  void drawPaths(facility::DebugDraw lines, Entity::EntityId id) const;

  /**
   * A frozen world's fingerprint: the same for the same bodies, in any
   * order, and the same layers, and almost surely different otherwise.
   * @param world the world
   * @param layers the collider layers a space over it counts
   * @return the fingerprint
   */
  static uint64_t fingerprintOf(const CollisionWorld3D& world, uint32_t layers);

  /**
   * Calls fn(id, view) for every agent, from a list of them made first, so
   * fn may change the fleet, in a buffer kept between calls.
   * @param fn what to call
   */
  void forEachTracked(
      FunctionRef<void(Entity::EntityId, std::optional<Tracked>&)> fn) const;

  /**
   * The collider layers the agents in the fleet use, all of them.
   * @return the layers; every layer with no agent
   */
  uint32_t layersOfAgents() const;

  /** Lists the agents in the fleet and what they tow, for partOfAgent(). */
  void listAgentParts();

  /**
   * What an agent plans by besides its boxes, from its kind.
   * @param agent the agent
   * @return its parameters; none if it can't be an agent, with an error
   *   logged once
   */
  std::optional<nav::AgentParams> paramsOf(Tracked& agent);

  /**
   * Whether an entity is an agent, or what one tows, or a part of either, as
   * listAgentParts() last listed them.
   * @param entity the entity
   * @return true if it is
   */
  bool partOfAgent(const EntityView& entity) const;

  /**
   * Puts an agent with no path where its entity is, as when it was placed or
   * teleported, and its trailer at the angle it was left at.
   * @param id the agent
   * @param hitch what it tows
   * @param at where its reference point is
   * @param yaw which way its entity faces
   */
  void placeStanding(Entity::EntityId id,
                     const std::optional<NavHitch>& hitch,
                     glm::vec2 at,
                     float yaw);

  /**
   * The space over some frozen colliders, by the agents' layers and the
   * ground and its key as they are now.
   * @param statics the frozen colliders
   * @param ignore the colliders left out (their bodies' ids)
   * @return the space
   */
  std::shared_ptr<const nav::Space>
  spaceOver(std::shared_ptr<const CollisionWorld3D> statics,
            std::vector<uint64_t> ignore = {}) const;

  /**
   * Builds the coarse graph on the scheduler, needed soon, not now, in place
   * of one being built: over a space, or from the graph there is with the
   * game's edges as they are now. The game's edges go on either.
   * @param over the space to build it over; null for the edges alone
   */
  void submitGraph(std::shared_ptr<const nav::Space> over);

  /**
   * Brings one agent in the fleet up to date with its component: in or out,
   * its spec when what it plans by changed, and where it stands when it has
   * no path.
   * @param id the agent
   * @param t its view
   */
  void syncAgent(Entity::EntityId id, Tracked& t);

  /** Brings the fleet's agents up to date with their components. */
  void syncAgents();

  /**
   * Builds the coarse graph again when the frozen colliders it's built over
   * hold other bodies, or the game's space or edges changed, and takes a
   * finished one.
   * @return the graph that came; null for none
   */
  std::shared_ptr<const nav::CoarseGraph> syncGraph();

  /**
   * Freezes the colliders again when they may have changed, keeping them as
   * they were when they hold the same bodies.
   * @param agentsChanged whether what the statics leave out changed
   * @return whether the space changed
   */
  bool syncSpace(bool agentsChanged);

  /**
   * Freezes the colliders again and builds the coarse graph again when
   * they've changed, and hands the fleet the world.
   */
  void syncWorld();

  /**
   * An agent by its id.
   * @param id its entity's id
   * @return its view; none for one that isn't an agent
   */
  std::optional<Tracked> trackedById(Entity::EntityId id) const;

  /**
   * An agent by its entity.
   * @param agent the entity
   * @return its view; none for one that isn't an agent
   */
  std::optional<Tracked> trackedOf(const Entity& agent) const;

  /** Writes each moving agent's transform, and its trailer's. */
  void writeBack();

  /**
   * The agents in the fleet and what they tow, by entity id: what the
   * statics leave out, with everything below them.
   */
  FlatHashSet<Entity::EntityId> m_agentParts;
  /**
   * Whether an agent joined, left or changed shape since the statics were
   * last frozen: what they leave out changed.
   */
  bool m_agentsChanged = true;
  std::vector<nav::CoarseGraph::Edge> m_coarseEdges;
  std::map<std::string, std::shared_ptr<const nav::CostLayer>> m_costs;
  bool m_drawBlocked = true;
  bool m_drawClaims = false;
  bool m_drawPaths = false;
  /** Whether the coarse graph has yet to take the game's edges. */
  bool m_edgesDirty = false;
  /** update()'s scratch: the fleet's events, taken each update. */
  std::vector<nav::Fleet::Event> m_events;
  std::unique_ptr<nav::Fleet> m_fleet;
  std::shared_ptr<const nav::Space> m_givenSpace;
  /** The statics' fingerprint the coarse graph was last built over. */
  std::optional<uint64_t> m_graphFingerprint;
  /** The coarse graph being built, a job on the scheduler; 0 for none. */
  nav::PlanScheduler::JobId m_graphJob = 0;
  /** The game's space the coarse graph was last built over; null for none. */
  std::shared_ptr<const nav::Space> m_graphSpace;
  std::shared_ptr<const nav::Ground> m_ground;
  /** Names the ground, a new one each time it's set. */
  uint64_t m_groundKey = 0;
  std::map<std::string, std::shared_ptr<const nav::LaneGraph>> m_laneGraphs;
  /** The collider layers the agents use, as the statics were frozen with. */
  uint32_t m_layers = ~0u;
  /** The scene's planning state, shared with the fleet and its plans. */
  std::shared_ptr<nav::PlanningState> m_planning;
  /** The physics' static revision the statics were frozen at. */
  uint64_t m_revision = ~0ull;
  /** Outlives m_fleet: the destructor lets the fleet go first. */
  std::shared_ptr<nav::PlanScheduler> m_scheduler;
  std::shared_ptr<const nav::Space> m_space;
  /** The frozen colliders; null before the first or with a given space. */
  std::shared_ptr<const CollisionWorld3D> m_statics;
  /** m_statics' fingerprint with the agents' layers. */
  uint64_t m_staticsFingerprint = 0;
  /** forEachTracked()'s list, reused. */
  mutable std::vector<TrackedEntry> m_tracked;
  /**
   * Whether a walk over m_tracked is under way: one inside it, from a game's
   * callback, makes its own list.
   */
  mutable bool m_walkingTracked = false;
  bool m_worldDirty = true;
};

} // namespace sfs
