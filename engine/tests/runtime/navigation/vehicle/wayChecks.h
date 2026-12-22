#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <span>
#include <string>
#include <vector>

// The way checks: what a planned way must hold, judged one way at a time
// over a plan request, as a corpus of route dumps or a test builds it. Each
// check gives a verdict on one way and says where along it it fails:
//
// - collision (S-COL): nothing touched along the whole way, by the
//   brute-force oracle (behaviourChecks' B-TOUCH);
// - trailer (S-HITCH): the trailer's angle within its gear's limit at every
//   point, and within the goal's tolerance at its end;
// - gap (S-GAP): a gap the rig fits through with a few centimetres each side
//   found at every angle (gateCases()).
//
// How a way drives (its wheel, its cusps, its detours) is judged by
// behaviourChecks over navBench's scenarios.
namespace wayChecks
{

/** What a check made of a way. */
enum class Verdict
{
  /** It holds. */
  Pass,
  /** It fails: the way breaks the rule. */
  Fail,
  /** It couldn't be judged (its plan wasn't settled in time). */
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

/** A request to check, as a corpus or a test builds it. */
struct Case
{
  /** Its kind: trip, yard, turn or towing for a corpus; a test's own. */
  std::string kind;
  /** The dump it was read from, or the scenario it was made from. */
  std::string name;
  /** The plan. */
  sfs::nav::vehicle::PlanRequest q;
};

/**
 * The metres a way backs up.
 * @param segments the way
 * @return the metres
 */
float backingOf(std::span<const sfs::nav::vehicle::Segment> segments);

/**
 * Every way check on a plan's result: collision and trailer. A way not found
 * has nothing to check.
 * @param q the request
 * @param r what the planner made of it
 * @return the verdicts, in the order they ran; empty for a way not found
 */
std::vector<Finding> checkWay(const sfs::nav::vehicle::PlanRequest& q,
                              const sfs::nav::vehicle::PlanResult& r);

/**
 * The collision check: the brute-force oracle (behaviourChecks'
 * checkTouch()) along the whole way, against every shape of the request's
 * costmap and overlay.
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
 * nearest goal, else a trip.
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
 * A check's finding, with where along the way it is.
 * @param check the check's id
 * @param verdict its verdict
 * @param detail what it found
 * @param way the way; null for none
 * @param at metres along it; below 0 for the way as a whole
 * @return the finding, its pose the way's first point at or past `at`
 */
Finding findingOf(const char* check,
                  Verdict verdict,
                  std::string detail,
                  const sfs::nav::vehicle::VehiclePath* way = nullptr,
                  float at = -1.0f);

/**
 * The gate suite for a rig, navBench's (navBench::gateScenarios()): a pen
 * whose one way in is a gap in its wall the rig's widest part fits through
 * with `side` metres each side, the wall at each angle from 0 to 90 degrees
 * in 5 degree steps, entered from straight ahead and from off to one side,
 * each planned over a costmap of the pen's walls.
 * @param kind the rig's name, for the cases' kind
 * @param vehicle the rig
 * @param side metres each side of the rig in the gap
 * @return the cases, two an angle
 */
std::vector<Case> gateCases(const std::string& kind,
                            const sfs::nav::vehicle::VehicleModel& vehicle,
                            float side);

/**
 * Text with numbers put in, as std::snprintf does, up to 511 characters.
 * @param format the format
 * @param args what's put in
 * @return the text
 */
template <typename... Args>
std::string text(const char* format, Args... args)
{
  char out[512];
  std::snprintf(out, sizeof(out), format, args...);
  return out;
}

/**
 * A finding as JSON: check, verdict, where along and the pose, detail.
 * @param f the finding
 * @return the JSON
 */
nlohmann::json toJson(const Finding& f);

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
 * @return "pass", "fail" or "unknown"
 */
const char* verdictName(Verdict v);

/** Metres from its start to its nearest goal a corpus trip is a yard's. */
inline constexpr float YARD_REACH = 40.0f;

} // namespace wayChecks
