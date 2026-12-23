#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sfs
{
class Entity;
struct NavAgentComponent;
} // namespace sfs

namespace sfs::nav
{

class LaneGraph;
class PlanningState;

/**
 * What an agent plans in: the costmap saying what's solid, the overlay of the
 * other agents standing about, and the CostLayer saying what ground costs.
 * Immutable while plans use it: a change makes a new World.
 */
struct World
{
  /** What ground costs; null for ordinary ground everywhere. */
  std::shared_ptr<const CostLayer> cost;
  /**
   * The game's lanes, such as its roads, which trips go by where that's
   * quicker; null for none.
   */
  std::shared_ptr<const LaneGraph> lanes;
  /**
   * What's solid: the costmap navigation builds from the scene's colliders
   * that aren't agents' parts; null before the first is built.
   */
  std::shared_ptr<const CostmapSnapshot> map;
  /**
   * The other agents standing in the way, on top of the costmap
   * (facility::Navigation::worldFor()); null for none.
   */
  std::shared_ptr<const Overlay> overlay;
  /**
   * The scene's planning state: its agent kinds, and what its plans share
   * and keep between them. Null: no kinds, nothing kept.
   */
  std::shared_ptr<PlanningState> state;
};

/**
 * What a kind keeps between one agent's plans for the next to reuse, such as
 * a vehicle's obstacle heuristic: made by AgentKind::makeKeep(), held on the
 * agent's NavAgentState and handed to its plans (PlanAsk::keep), read only
 * by its kind. Two of an agent's plans may hold it at once, one cancelled
 * and still finishing, so a kind guards its own.
 */
struct PlanKeep
{
  virtual ~PlanKeep() = default;
};

/**
 * Which world an agent's plans see (facility::Navigation::worldFor()): the
 * scene's, with the others standing about or not, and some solids left out.
 */
struct WorldAsk
{
  /**
   * The solids left out (Hit::id): an agent's own id leaves its
   * footprint out, a collider's id that collider, such as a box about to be
   * carried off or a door about to open.
   */
  std::vector<uint64_t> ignore;
  /**
   * Whether the other agents that won't move count as solid, as they do to
   * the agent's own plans.
   */
  bool others = true;
  /**
   * With `others`, whether those on the move count too, where they are now and
   * over the next seconds of their ways.
   */
  bool moving = false;
};

/** Where an agent is sent. */
struct AgentGoal
{
  /**
   * How it comes to the goal, as a vehicle's last stretch: 0 either way, 1
   * forward, -1 backing, as into a parking spot it's reversed into.
   */
  int arriveGear = 0;
  /** A trailer's angle there, if it matters. */
  std::optional<float> hitch;
  /** The mode it's driven in there; 0 is travel. */
  int mode = 0;
  /** Where it ends up. */
  Pose2 pose;
  /** The most it may be driven at on its way, in m/s. */
  float speedCap = std::numeric_limits<float>::infinity();
};

/**
 * An agent as its kind plans it: its kind and search, and its vehicle numbers
 * (VehicleParams): its boxes, from its colliders in its reference point's
 * frame, and how it moves. Every kind reads what it needs and ignores the
 * rest: a walker has no wheelbase.
 */
struct AgentSpec : VehicleParams
{
  /** Its agent kind, by name. */
  std::string kind = "vehicle";
  /** m/s: the most it goes along a lane; topSpeed is the most off them. */
  float laneSpeed = 7.0f;
  /**
   * Metres it keeps off solids where there's room, in every plan made for it,
   * in place of its kind's, such as a vehicle's vehicle::Tunables::room.
   * Nothing for the kind's default; 0 for none kept, tight passes priced as
   * any other way.
   */
  std::optional<float> room;
  /** Its path search, by name. */
  std::string search = "hybridAStar";
};

/**
 * What a stand-here check asks of an agent besides where it stands
 * (facility::Navigation::standsClear()).
 */
struct StandAsk
{
  /**
   * Its trailer's angle on its hitch there; none to check it without its
   * trailer.
   */
  std::optional<float> hitch;
  /**
   * The solids left out (Hit::id), such as what it's to hitch on to,
   * which it stands against.
   */
  std::vector<uint64_t> ignore;
  /** The mode it stands in: 0 travel, 1 and up its modes. */
  int mode = 0;
  /**
   * Whether the other agents standing about count as solid, as they do to
   * its plans; off for a look ahead along its way, which traffic keeps clear
   * of the others.
   */
  bool others = true;
  /**
   * With `others`, whether those on the move count too, where they are now
   * and over the next seconds of their ways: for a body about to change shape
   * where it stands, such as raising a mast.
   */
  bool moving = false;
  /**
   * The agent as it would stand, in place of its own spec, such as with
   * something it's still to hitch on; none for its own.
   */
  std::optional<AgentSpec> spec;
};

/**
 * THE stand-here check of one agent over a world frozen when it was made,
 * safe on any thread (facility::Navigation::standCheck()).
 */
using StandCheck = std::function<bool(Pose2)>;

/**
 * What an agent plans by besides its boxes, read from its entity by its kind
 * each update: compared with what it planned by before, to tell when its boxes
 * must be measured again.
 */
struct AgentParams
{
  /** Its reference point in its entity's own frame. */
  glm::vec3 axle{0.0f};
  /**
   * m/s^2 its scene's gravity pulls with, set by whoever asks before its kind
   * fills the rest: what its grip and braking derive from. 0: none to grip
   * with, and a kind that needs it says so.
   */
  float gravity = 0.0f;
  /** Its spec, its boxes and trailer left to be measured from its colliders. */
  AgentSpec spec;
};

/**
 * A planned way, any kind's: samples every few centimetres along it, which
 * Traffic claims and the debug view draws, with the kind's own form in a
 * derived class.
 */
class AgentPath
{
public:
  /** One sample along a way. */
  struct Sample
  {
    /** The gear it's driven in there: 1 forward, -1 backing up. */
    int gear = 1;
    /** Its trailer's angle on the hitch there, in radians. */
    float hitch = 0.0f;
    /** Where it is. */
    Pose2 pose;
    /** Metres along the way. */
    float s = 0.0f;
    /** Seconds from the way's start, by its speed profile. */
    float time = 0.0f;
  };

  virtual ~AgentPath() = default;

  /**
   * How long the way takes, by its speed profile.
   * @return seconds; 0 for an empty way
   */
  inline float duration() const
  {
    return samples.empty() ? 0.0f : samples.back().time;
  }

  /**
   * How long the way is.
   * @return metres; 0 for an empty way
   */
  inline float length() const
  {
    return samples.empty() ? 0.0f : samples.back().s;
  }

  /** The samples, in order along the way. */
  std::vector<Sample> samples;
};

/** What a plan is asked. */
struct PlanAsk
{
  /**
   * The most nodes a search's budget is doubled up to before it gives a
   * partial way.
   */
  uint32_t budgetCap = 1u << 20;
  /** Set to stop the plan early; null: it can't be cancelled. */
  const std::atomic<bool>* cancel = nullptr;
  /** Where it starts. */
  Pose2 from;
  /** A goal region, besides `goals`; empty for none. */
  std::function<bool(Pose2)> goalTest;
  /** The goals, any one of which will do. */
  std::vector<AgentGoal> goals;
  /** Its trailer's angle at the start, in radians. */
  float hitch = 0.0f;
  /**
   * What the agent's kind keeps between its plans (AgentKind::makeKeep()),
   * for this plan to reuse and leave its own in; null for nothing kept.
   */
  std::shared_ptr<PlanKeep> keep;
  /** The mode it's driven in. */
  int mode = 0;
  /**
   * Times a search kept at its budget cap has its cap doubled by being asked
   * again with its `resumeKey`, past which it isn't grown.
   */
  uint32_t mostDoublings = 6;
  /**
   * The nodes the first search may grow. Out of budget it hands back the
   * clear way so far and goes on with twice the budget, up to `budgetCap`.
   */
  uint32_t nodeBudget = 20000;
  /** Who asks, such as the agent's id, whose searches kept are its own. */
  uint64_t requester = 0;
  /**
   * Names the search so one left at its budget cap goes on, grown, when it's
   * asked again with the same key and the same world; 0, the default, for
   * one that always starts over. Whoever sets it vouches that the world is
   * the same when it asks again, and gives a new key when it isn't. Kept only
   * in a world with a planning state.
   */
  uint64_t resumeKey = 0;
  /**
   * The shapes, with their depths, an earlier plan's way out of a touch was
   * held to where it started, AgentPlan::startIn: a plan from a stand after
   * it is held to them as deep as they were, so restarts never creep in.
   * Null for none.
   */
  std::shared_ptr<const std::vector<Overlap>> startIn;
  /**
   * The engine's step count it's asked at: a search left at its budget cap
   * is kept from then.
   */
  uint64_t step = 0;
  /** What it plans in. */
  World world;
};

/**
 * What a plan answers. Its state has PlanState's meanings: Blocked only when
 * proven.
 */
struct AgentPlan
{
  /** What it found in the way, when blocked. */
  std::vector<Hit> blockers;
  /** The goal it reached, by index into the ask's goals; -1 for none. */
  int goal = -1;
  /**
   * The costmap it was planned over, as the fleet sets it on the plans it
   * runs: its way needs checking again only where the costmap changed since
   * (CostmapSnapshot::changedSince()). Null for none known.
   */
  std::shared_ptr<const CostmapSnapshot> map;
  /**
   * When short of its goal at its budget cap: whether the same ask again,
   * with its resume key, grows the search on (PlanAsk::resumeKey).
   */
  bool mayGrow = false;
  /** The way found; null for none. */
  std::shared_ptr<const AgentPath> path;
  /** How long the way takes, in seconds. */
  float seconds = 0.0f;
  /**
   * The shapes, with their depths, its way out of a touch was held to where
   * it started, to hand on as PlanAsk::startIn; null when it started clear.
   */
  std::shared_ptr<const std::vector<Overlap>> startIn;
  /** How the plan stands. */
  PlanState state = PlanState::Pending;
  /** What the plan cost. */
  PlanStats stats;
  /** Why it failed, for logs. */
  std::string why;
};

/**
 * A driver's controls each frame, as a player at the wheel gives them. How
 * they move it is the agent kind's own motion, from the same spec its paths
 * are driven by.
 */
struct Controls
{
  /** The brake, 0 to 1. */
  float brake = 0.0f;
  /** The gear it's driven in: 1 forward, -1 backing up. */
  int gear = 1;
  /** The steering, -1 to 1 of full lock, positive to the left. */
  float steer = 0.0f;
  /** The throttle, 0 to 1. */
  float throttle = 0.0f;
};

/** The speed in m/s below which an agent counts as standing, one value for the
 * engine and its games alike. */
constexpr float STILL = 0.01f;

/** One agent driving its path, on the main thread. */
class AgentMotion
{
public:
  /** What one step() did. */
  struct Step
  {
    /** Whether it is at its path's end. */
    bool done = false;
    /**
     * The speed in m/s it stood at once from, at a stop named nearer than its
     * brakes reach: a hard stop nothing priced. 0 for none.
     */
    float hardStopFrom = 0.0f;
    /** Whether it is standing to change gear. */
    bool waiting = false;
  };

  virtual ~AgentMotion() = default;
  /**
   * How sharply it is turning.
   * @return curvature in 1/m, positive to the left
   */
  virtual float curvature() const = 0;
  /** Ends driving by hand begun by takeWheel(), standing where it is. */
  virtual void handBack();
  /**
   * Whether it is driven by hand since takeWheel() rather than along a path.
   * @return true while driven by hand
   */
  virtual bool handDriven() const;
  /**
   * Its trailer's angle on the hitch.
   * @return radians; 0 with no trailer
   */
  virtual float hitch() const = 0;
  /**
   * The index of its path's sample at or before s().
   * @return the index; 0 with no path
   */
  virtual std::size_t index() const = 0;
  /**
   * The path it follows.
   * @return the path; null for none
   */
  virtual const AgentPath* path() const = 0;
  /**
   * Where it is.
   * @return its pose
   */
  virtual Pose2 pose() const = 0;
  /**
   * How far along its path it is.
   * @return metres from the path's start
   */
  virtual float s() const = 0;
  /**
   * The controls it is driven by while driven by hand.
   * @param controls this frame's controls
   */
  virtual void setControls(const Controls& controls);
  /**
   * Follow a path from some way along it, already moving.
   * @param path the path; null to stand
   * @param speed its speed now, in m/s
   * @param fromS metres along the path to start from; 0 for its start
   */
  virtual void setPath(std::shared_ptr<const AgentPath> path,
                       float speed,
                       float fromS = 0.0f) = 0;
  /**
   * Its spec changed, as with a load or the grip: how it moves from now on.
   * @param spec the new spec
   */
  virtual void setSpec(const AgentSpec& spec);
  /**
   * How fast it is going.
   * @return m/s, below 0 backing up
   */
  virtual float speed() const = 0;
  /**
   * Moves it on by a frame.
   * @param deltaTime the frame's seconds
   * @param speedCap the most it may go, in m/s
   * @param stopAt metres along its path by which it must stand
   * @return what the step did
   */
  virtual Step step(float deltaTime, float speedCap, float stopAt) = 0;
  /**
   * How far it goes on along its path before it can stand, braking now: its
   * kind's own stopping distance, after a frame at its speed.
   * @param deltaTime the frame's seconds, driven before the brakes bite
   * @return metres; 0 when it stands at once
   */
  virtual float stoppingDistance(float deltaTime) const;
  /**
   * Starts driving it by hand from `pose`, dropping its path: each step()
   * after this moves it by the last controls setControls() gave.
   * handBack() ends it, standing where it is.
   * @param pose where it is
   * @param hitch its trailer's angle on the hitch, in radians
   * @param speed its speed now, in m/s
   * @return false when its kind can't be driven by hand
   */
  virtual bool takeWheel(Pose2 pose, float hitch, float speed);
};

/**
 * An agent kind, such as "vehicle", and "walker" later: how agents of it
 * plan, move and take up room. One object serves every agent of the kind, and
 * plan() is called from several worker threads at once.
 */
class AgentKind
{
public:
  virtual ~AgentKind() = default;
  /**
   * Metres its planner lets a way out of a touch off what it touches, from
   * the way's start: traffic doesn't hold such a way there either.
   * @return the reach
   */
  virtual float escapeReach() const = 0;
  /**
   * Its boxes on the ground at a pose, its trailer's too, in a list of their
   * own: for an answer that's kept. A caller asking again and again uses
   * footprintInto() with a list it keeps.
   * @param agent the agent's spec
   * @param pose where it stands
   * @param hitch its trailer's angle on the hitch, in radians
   * @return one footprint per box
   */
  std::vector<Footprint>
  footprint(const AgentSpec& agent, Pose2 pose, float hitch) const;

  /**
   * Its boxes on the ground at a pose, its trailer's too, added to a list,
   * so a caller keeping the list allocates nothing once it has room.
   * @param agent the agent's spec
   * @param pose where it stands
   * @param hitch its trailer's angle on the hitch, in radians
   * @param out the list, one footprint per box added
   */
  virtual void footprintInto(const AgentSpec& agent,
                             Pose2 pose,
                             float hitch,
                             std::vector<Footprint>& out) const = 0;
  /**
   * A new motion that drives an agent of this kind along its paths.
   * @param agent the agent's spec
   * @return the motion
   */
  virtual std::unique_ptr<AgentMotion>
  makeFollower(const AgentSpec& agent) const = 0;
  /**
   * What an agent of the kind keeps between its plans for the next to
   * reuse, made once when it joins and held on its NavAgentState.
   * @return the keep; null, the default, for a kind that keeps nothing
   */
  virtual std::shared_ptr<PlanKeep> makeKeep() const;
  /**
   * What an agent of the kind plans by besides its boxes, read from its
   * entity's components: called on the main thread for every agent each
   * update, so it reads and derives, and never measures its colliders.
   * @param agent the agent's entity
   * @param component its NavAgentComponent
   * @param state the scene's planning state, the kind's own part in it
   * @param params its parameters, the component's kind, search and room
   *   already in its spec, filled with the kind's own
   * @return why it can't be an agent of the kind, for the log; empty when it
   *   can
   */
  virtual std::string paramsOf(const Entity& agent,
                               const NavAgentComponent& component,
                               PlanningState& state,
                               AgentParams& params) const = 0;
  /**
   * Plans a way, safe on worker threads. Out of budget it calls `onPartial`
   * with the clear way so far and searches on, as its search's contract says.
   * @param agent the agent's spec
   * @param ask what the plan is asked
   * @param onPartial called with each partial way
   * @return the plan
   */
  virtual AgentPlan
  plan(const AgentSpec& agent,
       const PlanAsk& ask,
       const std::function<void(const AgentPlan&)>& onPartial) const = 0;
  /**
   * What an agent of the kind plans by that follows from its shape, worked out
   * each time its boxes are measured (specOf()): such as how far a trailer may
   * fold. The default works out nothing.
   * @param spec the agent's spec, its boxes and trailer measured, filled in
   */
  virtual void shaped(AgentSpec& spec) const;
  /**
   * THE stand-here check, safe on worker threads: what an agent of the kind
   * touches standing at a pose in a world, its exact boxes (its planner's own
   * check), the world's ignored solids and the ask's let off.
   * @param agent the agent's spec
   * @param world what's solid
   * @param pose where it would stand
   * @param ask its trailer's angle, mode and what's left out
   * @return what it touches; nothing when it stands clear
   */
  virtual std::optional<Hit> standHit(const AgentSpec& agent,
                                      const World& world,
                                      Pose2 pose,
                                      const StandAsk& ask) const = 0;

  /**
   * Where its towed thing's axle is.
   * @param agent the agent's spec
   * @param pose where the agent stands
   * @param hitch its trailer's angle on the hitch, in radians
   * @return the axle's pose; nothing when it tows nothing
   */
  virtual std::optional<Pose2>
  towedPose(const AgentSpec& agent, Pose2 pose, float hitch) const;
};

} // namespace sfs::nav
