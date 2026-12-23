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
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/fleet.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/ground.h"
#include "engine/runtime/navigation/laneGraph.h"
#include "engine/runtime/navigation/obstacleState.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/vehicleKind.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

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

struct BoxCollider3DComponent;
struct CapsuleCollider3DComponent;
struct RigidBody3DComponent;
struct SphereCollider3DComponent;
struct WorldTransformComponent;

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
 * What's solid is its own costmap (nav::CostmapSnapshot), built from the
 * scene's collider components, never from a physics engine: every box,
 * sphere and capsule collider that isn't a trigger, is on a layer the agents
 * use, and is static or kinematic, but not the agents' own, nor what they
 * tow, nor anything under either. Each such entity carries a hidden
 * NavObstacleState; each update the system compares its cached world
 * transform's version and its colliders' hash with what it last read, reads
 * the changed ones' shapes again, and has the changes built into the next
 * costmap on the scheduler (nav::Costmap::update()), only the tiles round
 * them made again; the agents go on planning over the costmap there is till
 * the next is in. The first is built at the first update, before any plan.
 * Shapes' heights are over the ground setGround() gives. One agent with
 * nothing to do, or held by its game, is solid to the others' plans, in their
 * overlay; one moving never is, as they keep out of each other's
 * reservations by rank instead, through nav::Fleet and nav::Traffic. A moving
 * agent's way is checked again where the costmap changes under it. A game
 * adds what ground costs with setCostLayer(), the layers multiplying, and who
 * goes first by writing each agent's NavAgentComponent::priority, which the
 * fleet reads live.
 *
 * What an agent plans by comes from its kind, nav::AgentKind::paramsOf(),
 * and its boxes from its colliders, nav::specOf(). An agent of kind
 * "vehicle" needs a VehicleComponent: its motion is derived from that
 * component's VehicleSpec and its rig, from setRigProvider(): the mass it
 * moves and the grip under it; its wheelbase is the component's, its weight
 * from the scene's Gravity. One whose kind can't plan it is left out, with an
 * error logged.
 *
 * Everything its plans share and keep between them is the scene's own
 * nav::PlanningState, planningState(): its agent kinds, "vehicle" built in,
 * and each kind's path searches, the vehicle's
 * nav::vehicle::searches(state) besides its built-in "hybridAStar", picked by
 * the component's fields; and the searches left at their budget caps, kept
 * for PlanningState::Settings::keptSteps steps and let go by the step count.
 *
 * What the game keeps on an agent's NavAgentComponent it writes there: what
 * it tows, `hitch`, how fast it may go, `speedCap`, and whether it's an agent
 * now, `active`. The system reads them at its update and before every order
 * that plans. Game code gives orders and reads agents through its
 * navigation() facility, facility::Navigation, never by looking it up.
 *
 * Debug views of paths, claims, what blocks a way and the costmap are drawn
 * with debugDraw() while debugFeatures::enabled(), switched on in settings().
 * A scene lists it by name, "sfs::NavigationSystem".
 *
 * Its sources are split by part: this file's orders and queries,
 * navigationAgents.cpp's mirror of the agents' components in the fleet,
 * navigationWorld.cpp's obstacles and costmap, and navigationDebugDraw.cpp's
 * debug views and settings.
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
   * costmap's and a game's own, runs on its one pool.
   * @return the scheduler
   */
  inline nav::PlanScheduler& scheduler() { return *m_scheduler; }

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
   * until it's set. Every obstacle's shapes are read again over it at the
   * next update and built into the next costmap; plans go on over the
   * costmap there is till it's in, and each plan under way keeps the costmap,
   * and so the ground, it started with.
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
   * its own, what it tows and carries, and the grip under it from its tyres and
   * the surface, as nav::vehicle::Rig holds them.
   * Its effort is always its component's. The game's own planners derive
   * their spec from the same function, nav::vehicle::applySpec(), so planner
   * and driver go by one spec. Without one there's no load and the grip is
   * 0.6, firm dry ground.
   * @param rig an agent's rig
   */
  void setRigProvider(std::function<nav::vehicle::Rig(const Entity&)> rig);

  std::vector<ModuleSetting> settings() override;

  /**
   * The obstacle shapes of the costmap whose footprints meet an area, with
   * their height bands: what's solid there to the agents' plans.
   * @param area the area
   * @return the shapes, by entity and part; none before the first costmap
   */
  std::vector<nav::Shape> shapes(const nav::Rect& area) const;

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
  std::optional<nav::Hit> standHit(const Entity& agent,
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
   * What the agents plan in: the costmap of the scene's colliders that
   * aren't agents' parts, what ground costs and the planning state, with no
   * agent in it.
   * @return the world; one with no costmap before the first update
   */
  inline const nav::World& world() const { return m_fleet->world(); }

  /**
   * The world an agent's plans see (nav::Fleet::worldFor()): world() with the
   * other agents that stand in its way in its overlay, when `ask` wants them,
   * and the agents and colliders it leaves out left out: the agents out of
   * the overlay, the colliders out of a costmap made from the scene's for it
   * (nav::Costmap::update(), the tiles round them made again on this thread).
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
   * How often an entity gained or lost each component the obstacle scan
   * reads (Registry::componentChanges()): while none has moved, the scan's
   * watches stand.
   */
  struct ObstacleParts
  {
    bool operator==(const ObstacleParts&) const = default;

    /** RigidBody3DComponent's. */
    uint64_t body = ~0ull;
    /** BoxCollider3DComponent's. */
    uint64_t box = ~0ull;
    /** WorldTransformComponent's. */
    uint64_t cache = ~0ull;
    /** CapsuleCollider3DComponent's. */
    uint64_t capsule = ~0ull;
    /** NavObstacleState's. */
    uint64_t obstacle = ~0ull;
    /** SphereCollider3DComponent's. */
    uint64_t sphere = ~0ull;
  };

  /**
   * An obstacle's components the per-update scan reads, found once while no
   * entity gains or loses one (ObstacleParts): they stay where they are in
   * the registry's pools till then, as physics' watches do.
   */
  struct ObstacleWatch
  {
    /** Its body; null for none. */
    const RigidBody3DComponent* body = nullptr;
    /** Its box collider; null for none. */
    const BoxCollider3DComponent* box = nullptr;
    /** Its cached world transform; null for none. */
    const WorldTransformComponent* cache = nullptr;
    /** Its capsule collider; null for none. */
    const CapsuleCollider3DComponent* capsule = nullptr;
    /** Its entity. */
    Entity entity;
    /** Its state. */
    NavObstacleState* obstacle = nullptr;
    /** Its sphere collider; null for none. */
    const SphereCollider3DComponent* sphere = nullptr;
  };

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
   * The agent an entity is part of: itself or above it in the hierarchy, or
   * towing it.
   * @param entity an entity partOfAgent() finds one for
   * @return the agent; nullopt for none
   */
  std::optional<nav::AgentId> agentWith(const EntityView& entity) const;

  /**
   * The hash of an obstacle's colliders, each one's fields in THE fixed order
   * (collision::forEachColliderShape()), and its body's kind: what tells
   * whether its shapes may have changed besides its transform.
   * @param watch the obstacle's components
   * @return the hash
   */
  static uint64_t colliderHashOf(const ObstacleWatch& watch);

  /**
   * The game's ground costs, all of them multiplied.
   * @return the cost; null with none
   */
  std::shared_ptr<const nav::CostLayer> combinedCost() const;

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
   * Draws the costmap round an agent: the distances its cells keep from the
   * shapes near it, those shapes, and the overlay its last trip was planned
   * with.
   * @param lines where it's drawn
   * @param id the agent
   */
  void drawCostmap(facility::DebugDraw lines, Entity::EntityId id) const;

  /**
   * Draws an agent's path, by gear, and its goals.
   * @param lines where it's drawn
   * @param id the agent
   */
  void drawPaths(facility::DebugDraw lines, Entity::EntityId id) const;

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
   * The costmap the agents plan in with some colliders left out, made from
   * it on this thread: only the tiles round them are made again.
   * @param ignore the entities left out
   * @return the costmap; the agents' own when none of them is in it, null
   *   before the first
   */
  std::shared_ptr<const nav::CostmapSnapshot>
  mapWithout(std::span<const uint64_t> ignore) const;

  /**
   * An agent's spec, its boxes and trailer measured from its colliders now
   * and what its kind works out from them.
   * @param agent the agent
   * @param params what it plans by besides its boxes
   * @param hitch what it tows
   * @return its spec
   */
  nav::AgentSpec measured(const Entity& agent,
                          const nav::AgentParams& params,
                          const std::optional<NavHitch>& hitch) const;

  /**
   * An entity left the obstacles, its colliders gone or it destroyed: its
   * shapes leave the costmap.
   * @param entity the entity
   */
  void onObstacleGone(const Entity& entity);

  /**
   * What an agent plans by besides its boxes, from its kind.
   * @param agent the agent
   * @return its parameters; none if it can't be an agent, with an error
   *   logged once
   */
  std::optional<nav::AgentParams> paramsOf(Tracked& agent);

  /**
   * Whether an entity is an agent, or what one tows, or a part of either, as
   * listAgentParts() last listed them: never an obstacle.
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
   * Reads an obstacle's shapes again, and puts a change in the next costmap
   * when they're not what it holds.
   * @param entity the obstacle's entity
   * @param obstacle its state, written
   * @param version its cached world transform's version now; 0 for none
   * @param hash its colliders' hash now (colliderHashOf())
   */
  void readObstacle(const Entity& entity,
                    NavObstacleState& obstacle,
                    uint32_t version,
                    uint64_t hash);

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
   * Takes the costmap the scheduler finished, if one did, and has the
   * obstacles' changes built into the next one: on the scheduler, one at a
   * time, and on this thread for the first, so there's one before any plan.
   * @return whether a new costmap came
   */
  bool syncMap();

  /**
   * Finds the obstacles whose shapes may have changed, their transforms' or
   * colliders', or what's an agent's part, and reads them again: one compare
   * of each one's transform version and colliders' hash through its watch,
   * the watches found again only when an entity gained or lost a component
   * they read.
   */
  void syncObstacles();

  /**
   * Brings the obstacles and the costmap up to date and hands the fleet the
   * world when it changed.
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
   * costmap leaves out, with everything below them.
   */
  FlatHashSet<Entity::EntityId> m_agentParts;
  /**
   * Whether an agent joined, left or changed shape since the obstacles were
   * last read for it: what the costmap leaves out changed.
   */
  bool m_agentsChanged = true;
  /**
   * The obstacles' changes not yet in a costmap, built into the next one;
   * an entity may be in it more than once, its last one counting.
   */
  std::vector<nav::ObstacleChange> m_changes;
  std::map<std::string, std::shared_ptr<const nav::CostLayer>> m_costs;
  bool m_drawBlocked = true;
  bool m_drawClaims = false;
  bool m_drawCostmap = false;
  bool m_drawPaths = false;
  /** update()'s scratch: the fleet's events, taken each update. */
  std::vector<nav::Fleet::Event> m_events;
  std::unique_ptr<nav::Fleet> m_fleet;
  std::shared_ptr<const nav::Ground> m_ground;
  /** How many costmaps have been handed to be built, the first included. */
  uint64_t m_builds = 0;
  /** The last of `m_builds` that has come. */
  uint64_t m_buildsCome = 0;
  /** The costmap being built, a job on the scheduler; 0 for none. */
  nav::PlanScheduler::JobId m_job = 0;
  /** The ground the costmap being built is built over. */
  std::shared_ptr<const nav::Ground> m_jobGround;
  std::map<std::string, std::shared_ptr<const nav::LaneGraph>> m_laneGraphs;
  /** The collider layers the agents use, the obstacles' shapes read with. */
  uint32_t m_layers = ~0u;
  /**
   * The hierarchy's link version (HierarchyLinks::linkVersion) when each
   * obstacle was last checked for being part of an agent.
   */
  uint64_t m_linkVersion = 0;
  /**
   * The last costmap built, the next one's base; null before the first, and
   * after a failed update till it's built again whole.
   */
  std::shared_ptr<const nav::CostmapSnapshot> m_map;
  /** The ground m_map was built over. */
  std::shared_ptr<const nav::Ground> m_mapGround;
  /** The component changes the obstacle scan's watches were found at. */
  ObstacleParts m_obstacleParts;
  /** The obstacle scan's watches, one an obstacle (ObstacleWatch). */
  std::vector<ObstacleWatch> m_obstacleWatches;
  /** The scene's planning state, shared with the fleet and its plans. */
  std::shared_ptr<nav::PlanningState> m_planning;
  /** Outlives m_fleet: the destructor lets the fleet go first. */
  std::shared_ptr<nav::PlanScheduler> m_scheduler;
  /** readObstacle()'s scratch: an obstacle's shapes as they are now. */
  std::vector<nav::Shape> m_shapes;
  /** forEachTracked()'s list, reused. */
  mutable std::vector<TrackedEntry> m_tracked;
  /**
   * Whether a walk over m_tracked is under way: one inside it, from a game's
   * callback, makes its own list.
   */
  mutable bool m_walkingTracked = false;
  /**
   * update()'s scratch: the agents that took on something solid as the
   * obstacles were read, whose plans wait for a costmap without it.
   */
  std::vector<nav::AgentId> m_tookOn;
  /** Whether the fleet's world is to be made again: its costs changed. */
  bool m_worldDirty = true;
};

} // namespace sfs
