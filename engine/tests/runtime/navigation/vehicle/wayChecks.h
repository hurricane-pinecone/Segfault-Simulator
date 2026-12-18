#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The way checks: what a planned way must hold to be a way a driver would
// take, judged one way at a time over what the planner itself offers (its
// final check, its price, its plans of the same request under other limits).
// Each check gives a verdict on one way and says where along it it fails:
//
// - collision: nothing touched along the whole way, by the final check;
// - trailer: the trailer's angle within its gear's limit at every point;
// - reverse: backing only where a way driven forward only takes more than
//   the request's Tunables::forwardSlack share longer, or there's none (the
//   check plans it);
// - wheel: curvature continuous but at a change of direction, and full lock
//   only turning round or where a gentler way is slower (the check plans it);
// - gap: a gap the rig fits through with a few centimetres each side found
//   at every angle (gateCases());
// - proof: a way not found is Blocked, saying why and what blocks it;
// - optimal: no other way of the same request (a witness: a way recorded
//   before, or one the checks planned) that's clear and cheaper under the
//   planner's own price by more than the bound the checks judge by.
namespace wayChecks
{

/** What a check made of a way. */
enum class Verdict
{
  /** It holds. */
  Pass,
  /** It fails: the way breaks the rule. */
  Fail,
  /** It couldn't be judged (a plan it needed wasn't settled in time). */
  Unknown,
};

/** One check's verdict on a way. */
struct Finding
{
  /** Metres along the way where it fails; below 0 for the way as a whole. */
  float at = -1.0f;
  /** The check's id, such as "S-COL". */
  std::string check;
  /** What it found, for a reader. */
  std::string detail;
  /** Where along the way it fails, when `at` is set. */
  sfs::nav::Pose2 pose;
  /** What it made of the way. */
  Verdict verdict = Verdict::Pass;
};

/** How the checks are run. */
struct Options
{
  /**
   * The bound the optimal check judges by: a witness cheaper than the way
   * found by more than this factor fails it. The planner takes the first way
   * its window searches find, weighted by Tunables::epsilon, so that's the
   * default; 1 holds a way to the quickest witness.
   */
  float epsilon = sfs::nav::vehicle::Tunables{}.epsilon;
  /** Whether the checks plan the alternatives (forward only, gentler). */
  bool planAlternatives = true;
  /** Real seconds each plan the checks make may take before it's stopped. */
  double planSeconds = 600.0;
  /** Seconds a way's time may differ by and count as the same. */
  float sameSeconds = 0.05f;
};

/** A way recorded for a request: where it starts and its segments. */
struct Witness
{
  /** Where it came from, for a reader ("recorded", "forward only", ...). */
  std::string source;
  /** Its segments from the request's start. */
  std::vector<sfs::nav::vehicle::Segment> segments;
  /** The trailer's angle at its start. */
  float startHitch = 0.0f;
  /** Where it starts. */
  sfs::nav::Pose2 start;
};

/**
 * The same request planned under other limits, as the checks judge a way by:
 * forward only, and with a gentler turn (GENTLER).
 */
struct Alternatives
{
  /** The request planned forward only; none when not planned. */
  std::optional<sfs::nav::vehicle::PlanResult> forwardOnly;
  /** The request planned with a gentler turn; none when not planned. */
  std::optional<sfs::nav::vehicle::PlanResult> gentler;
};

/** What the checks made of a way, and the plans they made to judge it. */
struct Report
{
  /** The alternatives planned. */
  Alternatives alternatives;
  /** Each check's verdict, in the order they ran. */
  std::vector<Finding> findings;
};

/** A request to check, as a corpus or a test builds it. */
struct Case
{
  /** Its kind: trip, yard, turn or towing for a corpus; a test's own. */
  std::string kind;
  /** The dump it was read from; empty for one made here. */
  std::string name;
  /** The plan. */
  sfs::nav::vehicle::PlanRequest q;
  /** The way recorded with it (a dump's result), when there was one. */
  std::optional<Witness> recorded;
};

/**
 * The alternatives a way's checks need, planned: forward only for a way that
 * backs up where it may come forward, gentler for one holding full lock
 * outside turning round (wheelLockOutside()), each with no budget cap, so
 * it's found or Blocked unless the checks' time limit stops it. What
 * `known` holds already isn't planned again.
 * @param q the request
 * @param r what the planner made of it
 * @param options how the checks are run
 * @param known alternatives planned before for the same request
 * @return the alternatives
 */
Alternatives alternativesFor(const sfs::nav::vehicle::PlanRequest& q,
                             const sfs::nav::vehicle::PlanResult& r,
                             const Options& options,
                             const Alternatives& known = {});

/**
 * The metres a way backs up.
 * @param segments the way
 * @return the metres
 */
float backingOf(std::span<const sfs::nav::vehicle::Segment> segments);

/**
 * Every way check on a plan's result: proof, collision, trailer, wheel,
 * forward, reverse and optimal, the alternatives planned once and shared.
 * @param q the request
 * @param r what the planner made of it
 * @param witnesses other ways of the same request, for the optimal check
 * @param options how the checks are run
 * @param known alternatives planned before for the same request
 * @return the verdicts and the alternatives planned
 */
Report checkWay(const sfs::nav::vehicle::PlanRequest& q,
                const sfs::nav::vehicle::PlanResult& r,
                std::span<const Witness> witnesses,
                const Options& options,
                const Alternatives& known = {});

/**
 * The collision check: the final check (touchesAlong()) along the whole way.
 * @param q the request
 * @param way the way, from the request's start
 * @return the verdict, failing where it first touches
 */
Finding collision(const sfs::nav::vehicle::PlanRequest& q,
                  const sfs::nav::vehicle::VehiclePath& way);

/**
 * A plan's corpus from a folder of route dumps (routeJson()), in their
 * numbered order, each put in a set: towing whatever has a trailer, else a
 * turn for tight work keeping no room, else a yard's within YARD_REACH of its
 * nearest goal, else a trip. The way each dump recorded is kept with it.
 * @param folder the folder
 * @param refused set to how many dumps couldn't be read or made again
 * @param regions set to how many were left out for a goal region whose
 * answers the dump doesn't hold
 * @return the cases
 */
std::vector<Case> corpus(const std::string& folder, int& refused, int& regions);

/**
 * How many times a way changes direction.
 * @param segments the way
 * @return the cusps
 */
int cuspsOf(std::span<const sfs::nav::vehicle::Segment> segments);

/**
 * The gate suite for a rig: a pen whose one way in is a gap in its wall the
 * rig's widest part fits through with `side` metres each side, the wall at
 * each angle from 0 to 90 degrees in 5 degree steps, entered from straight
 * ahead and from off to one side.
 * @param kind the rig's name, for the cases' kind
 * @param vehicle the rig
 * @param side metres each side of the rig in the gap
 * @return the cases, two an angle
 */
std::vector<Case> gateCases(const std::string& kind,
                            const sfs::nav::vehicle::VehicleModel& vehicle,
                            float side);

/**
 * The optimal check: each witness that reaches the request's goal as asked,
 * clear by the final check and within the trailer's limits, priced by the
 * planner's own price; one cheaper than the way found by more than the bound
 * fails it.
 * @param q the request
 * @param r the plan's result
 * @param witnesses the other ways
 * @param options how the checks are run
 * @return the verdict, naming the cheapest witness that beats it
 */
Finding optimal(const sfs::nav::vehicle::PlanRequest& q,
                const sfs::nav::vehicle::PlanResult& r,
                std::span<const Witness> witnesses,
                const Options& options);

/**
 * A plan made within a time limit: stopped through its cancel flag once
 * `seconds` real seconds have gone.
 * @param q the request
 * @param seconds the limit
 * @return the result; Partial, "cancelled", when it was stopped
 */
sfs::nav::vehicle::PlanResult planWithin(sfs::nav::vehicle::PlanRequest q,
                                         double seconds);

/**
 * The proof check: a way found passes; a way not found must be Blocked,
 * saying why ("no way: ...") and naming what blocks it.
 * @param r the plan's result
 * @return the verdict
 */
Finding proof(const sfs::nav::vehicle::PlanResult& r);

/**
 * The reverse check: a way that changes direction fails where a way of the
 * same request driven forward only is found and takes no more than the
 * request's Tunables::forwardSlack share longer, the planner's own slack;
 * backing is fine where going forward loses more than that, or there's no way
 * forward.
 * @param q the request
 * @param r the plan's result
 * @param forwardOnly the same request planned forward only; none when not
 * planned
 * @param options how the checks are run
 * @return the verdict, at the way's first change of direction
 */
Finding reverse(const sfs::nav::vehicle::PlanRequest& q,
                const sfs::nav::vehicle::PlanResult& r,
                const std::optional<sfs::nav::vehicle::PlanResult>& forwardOnly,
                const Options& options);

/**
 * A witness sampled into a path: its points laid and their speeds and times.
 * @param q the request it's of
 * @param w the witness
 * @return the path
 */
sfs::nav::vehicle::VehiclePath sampled(const sfs::nav::vehicle::PlanRequest& q,
                                       const Witness& w);

/**
 * A finding as JSON: check, verdict, where along and the pose, detail.
 * @param f the finding
 * @return the JSON
 */
nlohmann::json toJson(const Finding& f);

/**
 * A witness as JSON: source, start, startHitch, segments as [gear, length, k0,
 * k1].
 * @param w the witness
 * @return the JSON
 */
nlohmann::json toJson(const Witness& w);

/**
 * The trailer check: the trailer's angle on its hitch within its gear's limit
 * at every point of the way, and within the goal's tolerance at its end.
 * @param q the request
 * @param way the way, sampled
 * @return the verdict, failing at the first point past the limit
 */
Finding trailer(const sfs::nav::vehicle::PlanRequest& q,
                const sfs::nav::vehicle::VehiclePath& way);

/**
 * A verdict's name.
 * @param v the verdict
 * @return "pass", "fail", "flag" or "unknown"
 */
const char* verdictName(Verdict v);

/**
 * The wheel check: the curvature continuous at every join but a change of
 * direction, and full lock held only turning round or where the same request
 * planned with a gentler turn is slower or has no way.
 * @param q the request
 * @param way the way, sampled
 * @param gentler the same request planned at GENTLER times the turning
 * radius; none when not planned
 * @param options how the checks are run
 * @return the verdicts: continuity, then full lock
 */
std::vector<Finding>
wheel(const sfs::nav::vehicle::PlanRequest& q,
      const sfs::nav::vehicle::VehiclePath& way,
      const std::optional<sfs::nav::vehicle::PlanResult>& gentler,
      const Options& options);

/**
 * Whether a way holds full lock anywhere it isn't turning round or part of a
 * manoeuvre with a change of direction: what the wheel check plans a gentler
 * way for.
 * @param q the request
 * @param way the way, sampled
 * @return metres along it where it first does; none when it doesn't
 */
std::optional<float>
wheelLockOutside(const sfs::nav::vehicle::PlanRequest& q,
                 const sfs::nav::vehicle::VehiclePath& way);

/**
 * The alternatives' ways found, as witnesses.
 * @param alternatives the alternatives
 * @return their ways, named by what they are
 */
std::vector<Witness> witnessesOf(const Alternatives& alternatives);

/** The turning radius a gentler way is planned with, times the rig's. */
inline constexpr float GENTLER = 1.25f;
/** A curvature within this share of full lock is full lock. */
inline constexpr float LOCK_SHARE = 0.98f;
/**
 * A jump in curvature at a join larger than this share of full lock breaks
 * the wheel's continuity.
 */
inline constexpr float JUMP_SHARE = 0.02f;
/** Radians a manoeuvre turns, at least, to be turning round. */
inline constexpr float TURN_ROUND = 2.0f;
/** Metres from its start to its nearest goal a corpus trip is a yard's. */
inline constexpr float YARD_REACH = 40.0f;

} // namespace wayChecks
