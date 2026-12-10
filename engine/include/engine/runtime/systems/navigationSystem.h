#pragma once

#include "engine/core/components/navAgentComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/ecs/system.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/systems/collisionWorld3D.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <any>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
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
 * What's solid comes from PhysicsSystem3D: a frozen copy of the static
 * colliders, PhysicsSystem3D::snapshot(), taken again when its revision
 * changes, with the coarse graph long trips take their corridor from, built
 * on the scheduler. The colliders' heights are over the ground setGround()
 * gives; a new ground applies to the plans and checks after it with the same
 * frozen colliders and coarse graph. Agents leave themselves out. One with
 * nothing to do, or held by its game, is solid to the others' plans; one
 * moving never is, as they keep out of each other's reservations by rank
 * instead, through nav::Fleet and nav::Traffic. A game adds what ground
 * costs with setCostLayer(), the layers multiplying, and who goes first with
 * setPriorityProvider().
 *
 * An agent of kind "vehicle" also needs a VehicleComponent: its motion is
 * derived from that component's VehicleSpec and its rig, from
 * setRigProvider(): the mass it moves, the grip under it and a measured
 * wheelbase. Without one it's left out, with an error logged.
 *
 * Agent kinds come from nav::AgentKinds, "vehicle" built in, and path
 * searches from each kind's registry, the vehicle's nav::vehicle::searches()
 * with "hybridAStar" built in, picked by the component's fields.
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
   * Has a pair keep their own spacing, as a follower beside its leader does,
   * or stop.
   * @param a one agent's entity
   * @param b the other's
   * @param on whether they cooperate
   */
  void cooperate(const Entity& a, const Entity& b, bool on);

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
   * Whether a driver has the wheel, since takeWheel().
   * @param agent the agent's entity
   * @return true while it's driven by hand
   */
  bool handDriven(const Entity& agent) const;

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
   * @param ground the ground's height at a point; empty for level at 0
   */
  void setGround(std::function<float(glm::vec2)> ground);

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
   * Sets who goes first, asked per agent each update.
   * @param priority an agent's right of way; empty for the component's
   *   priority
   */
  void setPriorityProvider(std::function<int(const Entity&)> priority);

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
   * Whether an agent is a static obstacle in others' plans now, by the speed
   * cap on its NavAgentComponent now: one the game wrote this step counts at
   * once. It reads the component and changes nothing, and is for the main
   * thread only, as it reads the scene.
   * @param agent the agent's entity
   * @return true if it is
   */
  bool solid(const Entity& agent) const;

  /**
   * What an agent is doing.
   * @param agent the agent's entity
   * @return its state; Idle for one that isn't an agent
   */
  nav::Fleet::State state(const Entity& agent) const;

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

protected:
  void create() override;
  void onEntityRemoved(const Entity& entity) override;
  void update(double deltaTime) override;

private:
  struct Params;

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
   * The game's ground costs, all of them multiplied.
   * @return the cost; null with none
   */
  std::shared_ptr<const nav::CostLayer> combinedCost() const;

  /** Draws the debug views switched on in settings(). */
  void draw();

  /**
   * Calls fn(id, Tracked&) for every agent, from a list of them made first,
   * so fn may change the fleet, in a buffer kept between calls.
   * @param fn what to call
   */
  template <typename TFn>
  void forEachTracked(TFn&& fn) const;

  /**
   * What an agent plans by besides its boxes.
   * @param agent the agent
   * @return its parameters; none if it can't be an agent, with an error
   *   logged once
   */
  std::optional<Params> paramsOf(Tracked& agent);

  /**
   * Whether an entity is an agent or a part of one.
   * @param entity the entity
   * @return true if it is
   */
  bool partOfAgent(const Entity& entity) const;

  /**
   * The space over the frozen colliders, by the agents' layers and the ground
   * and its key as they are now.
   * @param statics the frozen colliders
   * @return the space
   */
  std::shared_ptr<const nav::Space>
  spaceOver(std::shared_ptr<const CollisionWorld3D> statics) const;

  /**
   * An agent's spec: `params` with its boxes, and its trailer's, from its
   * colliders.
   * @param agent the agent
   * @param params its parameters
   * @return the spec
   */
  nav::AgentSpec specOf(const Tracked& agent,
                        const nav::AgentSpec& params) const;

  /**
   * Builds the coarse graph on the scheduler, for the space there is now:
   * needed soon, not now.
   * @param label the job's name, for the log
   * @param build makes the graph, as a leg
   */
  void submitGraph(const char* label,
                   std::function<std::any(const std::atomic<bool>&)> build);

  /** Brings the fleet's agents up to date with their components. */
  void syncAgents();

  /**
   * Every agent's speed cap, from its component to the fleet: what an order
   * that plans reads, written by the game since the last update.
   */
  void syncSpeedCaps();

  /**
   * Freezes the colliders again when they've changed, builds the coarse graph
   * of them on the scheduler, and hands the fleet the world.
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

  std::vector<nav::CoarseGraph::Edge> m_coarseEdges;
  std::map<std::string, std::shared_ptr<const nav::CostLayer>> m_costs;
  bool m_drawBlocked = true;
  bool m_drawClaims = false;
  bool m_drawPaths = false;
  /** Whether the coarse graph has yet to take the game's edges. */
  bool m_edgesDirty = false;
  std::unique_ptr<nav::Fleet> m_fleet;
  std::shared_ptr<const nav::Space> m_givenSpace;
  /** The space the coarse graph being built is for. */
  std::shared_ptr<const nav::Space> m_graphFor;
  /** The coarse graph being built, a job on the scheduler; 0 for none. */
  nav::PlanScheduler::JobId m_graphJob = 0;
  std::function<float(glm::vec2)> m_ground;
  /** Names the ground, a new one each time it's set. */
  uint64_t m_groundKey = 0;
  std::map<std::string, std::shared_ptr<const nav::LaneGraph>> m_laneGraphs;
  /** The collider layers the agents use, as the statics were frozen with. */
  uint32_t m_layers = ~0u;
  std::function<int(const Entity&)> m_priority;
  /** The physics' revision the statics were frozen at. */
  uint64_t m_revision = ~0ull;
  std::function<nav::vehicle::Rig(const Entity&)> m_rig;
  /** Outlives m_fleet: the destructor lets the fleet go first. */
  std::shared_ptr<nav::PlanScheduler> m_scheduler;
  std::shared_ptr<const nav::Space> m_space;
  /** The frozen static colliders; null before the first or with a given space.
   */
  std::shared_ptr<const CollisionWorld3D> m_statics;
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
