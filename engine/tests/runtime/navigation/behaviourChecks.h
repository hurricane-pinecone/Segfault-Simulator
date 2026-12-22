#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "navBench.h"
#include "vehicle/wayChecks.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

// The behaviour checks: what a planned way must hold whichever planner laid
// it, each judged over the way found and, where the rule compares, the same
// scenario planned under other limits (forwardOnlyOf(), halfLockOf()):
//
// - B-TOUCH: nothing touched along the whole way, by the brute-force oracle:
//   the way sampled every ORACLE_STEP, each of the rig's boxes (its trailer
//   at its angle there) tested against every shape by the leaf tests of
//   footprintCheck.h, with no broad phase and nothing shared with a planner;
// - B-GATE: a gate scenario's way found and clear;
// - B-LOOP: the heading turned all told no more than the turn asked and a
//   full turn;
// - B-DETOUR: an open-ground way no longer than DETOUR_SHARE times the
//   longer of its 2D way round the solids and the gentlest clear line from
//   its start to its goal (detourReference());
// - B-CUSP: no change of direction where the forward-only way is within
//   FORWARD_LOSS of its time;
// - B-REVERSE: backing only as far as it has to, and only to come in: none
//   where the forward-only way is within FORWARD_LOSS of its time; once the
//   way has set off forward and backs, no more than SWING_SPANS rig spans
//   forward after; and a final leg backing no longer than BACK_IN_SPANS rig
//   spans past the shortest straight backing-in that fits (leastBackIn());
// - B-WHEEL: the curvature continuous within a gear;
// - B-LOCK: full lock only where the half-lock way is blocked or more than
//   LOCK_GAIN longer;
// - B-ARRIVE: the way ends on its goal within ARRIVE_METRES and
//   ARRIVE_RADIANS, the trailer within the goal's tolerance;
// - B-SAME: the same scenario planned again gives the same way, bit for bit.
namespace navBench
{

/** Metres a way's end may be off its goal. */
inline constexpr float ARRIVE_METRES = 0.001f;
/** Radians a way's end may face off its goal. */
inline constexpr float ARRIVE_RADIANS = 0.001f;
/**
 * Rig spans a final leg backing may be longer than the shortest straight
 * backing-in that fits.
 */
inline constexpr float BACK_IN_SPANS = 1.0f;
/** Metres between the straight backing-in lengths leastBackIn() tries. */
inline constexpr float BACK_IN_STEP = 1.0f;
/** How many times longer than its reference an open-ground way may be. */
inline constexpr float DETOUR_SHARE = 1.15f;
/** Metres between the poses the oracle tests along a reference line. */
inline constexpr float DETOUR_STEP = 0.05f;
/** The share of time a forward-only way may lose and still be preferred. */
inline constexpr float FORWARD_LOSS = 0.1f;
/** A jump in curvature larger than this share of full lock breaks it. */
inline constexpr float JUMP_SHARE = 0.02f;
/** The share longer a half-lock way must be for full lock to be needed. */
inline constexpr float LOCK_GAIN = 0.1f;
/** A curvature within this share of full lock is full lock. */
inline constexpr float LOCK_SHARE = 0.98f;
/** Metres between the poses the oracle tests along a way. */
inline constexpr float ORACLE_STEP = 0.01f;
/** Seconds two ways' times may differ by and count as the same. */
inline constexpr float SAME_SECONDS = 0.05f;
/**
 * Rig spans a way may drive forward after it first backs, once it has set
 * off forward: the swing before backing in.
 */
inline constexpr float SWING_SPANS = 2.0f;

/** What B-DETOUR holds an open-ground way to (detourReference()). */
struct DetourReference
{
  /**
   * The length a way is held to: the longer of the 2D way and the gentlest
   * clear line driven forward all the way for one that does, and of the 2D
   * way and the gentlest clear line in either gear for one that changes
   * direction.
   * @param reverses whether the way changes direction
   * @return metres; 0 when there is no reference
   */
  float of(bool reverses) const;

  /**
   * Metres of the gentlest clear line in either gear, cusps allowed (the
   * forward line for a rig that only goes forward); the shortest
   * Reeds-Shepp way at full lock when no line is clear.
   */
  float either = 0.0f;
  /** The share of full lock `either` was laid at; 0 for the fallback. */
  float eitherLevel = 0.0f;
  /**
   * Metres of the gentlest clear line driven forward all the way; the
   * shortest Dubins way at full lock when no line is clear.
   */
  float forward = 0.0f;
  /** The share of full lock `forward` was laid at; 0 for the fallback. */
  float forwardLevel = 0.0f;
  /**
   * Metres of the shortest 2D way round the solids, for a disc of the rig's
   * body half-width, pulled taut; 0 when the grid has no way.
   */
  float taut = 0.0f;
};

/** How a way backs, as B-REVERSE judges it (reversingOf()). */
struct Reversing
{
  /** Metres of the final leg when the way ends backing; 0 when it doesn't. */
  float finalLeg = 0.0f;
  /**
   * Metres along the way where it first backs after setting off forward;
   * below 0 when it never does.
   */
  float firstBack = -1.0f;
  /** Metres driven forward after firstBack. */
  float forwardAfter = 0.0f;
  /** Metres backing all told. */
  float reversed = 0.0f;
};

/** What the oracle found a rig touching. */
struct Touch
{
  /** Metres they overlap by, as the leaf test measures it. */
  float depth = 0.0f;
  /** The shape's entity. */
  uint64_t entity = 0;
  /** The shape's part. */
  uint32_t part = 0;
};

/**
 * B-ARRIVE: the way found ends on the goal it reached.
 * @param scenario the scenario
 * @param result what was planned
 * @return the finding
 */
wayChecks::Finding checkArrival(const Scenario& scenario,
                                const sfs::nav::vehicle::PlanResult& result);

/**
 * B-CUSP: a way that changes direction fails where the forward-only way is
 * found and takes no more than FORWARD_LOSS longer.
 * @param scenario the scenario
 * @param result what was planned
 * @param forwardOnly the scenario planned forward only; none when not planned
 * @return the finding, at the way's first change of direction
 */
wayChecks::Finding
checkCusps(const Scenario& scenario,
           const sfs::nav::vehicle::PlanResult& result,
           const std::optional<sfs::nav::vehicle::PlanResult>& forwardOnly);

/**
 * B-DETOUR: an open-ground way no longer than DETOUR_SHARE times its
 * reference; any other class passes.
 * @param scenario the scenario
 * @param result what was planned
 * @param reference detourReference() of the scenario
 * @return the finding
 */
wayChecks::Finding checkDetour(const Scenario& scenario,
                               const sfs::nav::vehicle::PlanResult& result,
                               const DetourReference& reference);

/**
 * B-GATE: a gate scenario's way found, and clear by the oracle.
 * @param result what was planned
 * @param touch the way's B-TOUCH finding
 * @return the finding
 */
wayChecks::Finding checkGate(const sfs::nav::vehicle::PlanResult& result,
                             const wayChecks::Finding& touch);

/**
 * B-LOCK: a way that holds full lock fails where the half-lock way is found
 * and no more than LOCK_GAIN longer.
 * @param scenario the scenario
 * @param result what was planned
 * @param halfLock the scenario planned at half lock; none when not planned
 * @return the finding, where full lock is first held
 */
wayChecks::Finding
checkLock(const Scenario& scenario,
          const sfs::nav::vehicle::PlanResult& result,
          const std::optional<sfs::nav::vehicle::PlanResult>& halfLock);

/**
 * B-LOOP: the heading a way turns all told, every bend counted whichever way
 * it turns, no more than the turn from its start to its end and a full turn.
 * @param result what was planned
 * @return the finding
 */
wayChecks::Finding checkLoops(const sfs::nav::vehicle::PlanResult& result);

/**
 * B-REVERSE: a way that backs fails where the forward-only way is found and
 * takes no more than FORWARD_LOSS longer; where, once it has set off forward
 * and backs, it drives more than SWING_SPANS rig spans forward after; and
 * where its final leg backing is more than BACK_IN_SPANS rig spans longer
 * than the shortest straight backing-in that fits. A rig span is its
 * tightest turning radius and its length.
 * @param scenario the scenario
 * @param result what was planned
 * @param forwardOnly the scenario planned forward only; none when not planned
 * @param backIn leastBackIn() of the way's goal; none when none was found
 *   within its final leg
 * @return the finding
 */
wayChecks::Finding
checkReverse(const Scenario& scenario,
             const sfs::nav::vehicle::PlanResult& result,
             const std::optional<sfs::nav::vehicle::PlanResult>& forwardOnly,
             std::optional<float> backIn);

/**
 * B-SAME: two plans of the same scenario lay the same way, bit for bit.
 * @param first the first plan
 * @param again the plan made again
 * @return the finding, naming the first difference
 */
wayChecks::Finding checkSame(const sfs::nav::vehicle::PlanResult& first,
                             const sfs::nav::vehicle::PlanResult& again);

/**
 * B-TOUCH: the oracle along a whole way: every ORACLE_STEP of it, each of
 * the rig's exact boxes, the trailer at its
 * angle there, against every shape of the scenario's world.
 * @param scenario the scenario
 * @param way the way, from the scenario's start
 * @return the finding, at the first touch
 */
wayChecks::Finding checkTouch(const Scenario& scenario,
                              const sfs::nav::vehicle::VehiclePath& way);

/**
 * B-WHEEL: the curvature continuous at every join within a gear.
 * @param scenario the scenario
 * @param result what was planned
 * @return the finding, at the first jump
 */
wayChecks::Finding checkWheel(const Scenario& scenario,
                              const sfs::nav::vehicle::PlanResult& result);

/**
 * The pose a straight backing-in into a scenario's goal starts from, when it
 * fits: `metres` ahead of the goal the way it faces, facing as it does,
 * the straight back from there to the goal clear by the oracle.
 * @param scenario the scenario
 * @param goal the goal's index
 * @param metres how long the straight is
 * @return the pose; none when the straight touches
 */
std::optional<sfs::nav::Pose2>
backInFrom(const Scenario& scenario, std::size_t goal, float metres);

/**
 * What B-DETOUR holds an open-ground way to: the scenario's shortest way in
 * 2D round its solids (a grid search over cells a disc of the rig's body
 * half-width at their middle keeps clear of, its path pulled taut), and the
 * gentlest clear line from the start to the first goal: of the steering's
 * continuous-curvature words (Steering, its sharpness the rig's wheel rate
 * at the speed of each curvature) at a quarter, half and full lock, gentlest
 * first, the shortest one the oracle finds clear sampled every
 * DETOUR_STEP, its trailer swung as driven, at the gentlest level with one
 * clear; driven forward all the way, and in either gear with cusps for a rig
 * that may back untowed. Where no line is clear at any level, the shortest
 * Dubins and Reeds-Shepp ways at full lock stand in.
 * @param scenario the scenario
 * @return the references
 */
DetourReference detourReference(const Scenario& scenario);

/**
 * The same scenario with the rig forward only.
 * @param scenario the scenario
 * @return the scenario
 */
Scenario forwardOnlyOf(const Scenario& scenario);

/**
 * The same scenario with the rig's tightest turn twice as wide: its wheel at
 * half lock at most.
 * @param scenario the scenario
 * @return the scenario
 */
Scenario halfLockOf(const Scenario& scenario);

/**
 * The same scenario forward only, to a pose: as leastBackIn() plans the way
 * to where a straight backing-in starts.
 * @param scenario the scenario
 * @param to the pose
 * @return the scenario
 */
Scenario forwardTo(const Scenario& scenario, sfs::nav::Pose2 to);

/**
 * Whether a way holds full lock anywhere, as B-LOCK plans the half-lock way
 * for.
 * @param scenario the scenario
 * @param result what was planned
 * @return true when it does
 */
bool holdsFullLock(const Scenario& scenario,
                   const sfs::nav::vehicle::PlanResult& result);

/**
 * How a way backs: its metres backing, where it first backs after setting
 * off forward and how far forward it drives after, and its final leg backing.
 * @param path the way
 * @return the measures
 */
Reversing reversingOf(const sfs::nav::vehicle::VehiclePath& path);

/**
 * A rig's span: its tightest turning radius and its length, its trailer's
 * included.
 * @param vehicle the rig
 * @return metres
 */
float spanOf(const sfs::nav::vehicle::VehicleModel& vehicle);

/**
 * The oracle at one pose: what the rig standing there touches, each of its
 * boxes grown by `keep` along the ground, its trailer at `hitch`, tested
 * against every shape.
 * @param shapes the world's shapes
 * @param vehicle the rig
 * @param pose where its reference point stands
 * @param hitch its trailer's angle on the hitch
 * @param keep metres added at each end and side of its boxes
 * @return the first shape touched; none when it stands clear
 */
std::optional<Touch> touchAt(std::span<const sfs::nav::Shape> shapes,
                             const sfs::nav::vehicle::VehicleModel& vehicle,
                             sfs::nav::Pose2 pose,
                             float hitch,
                             float keep);

} // namespace navBench
