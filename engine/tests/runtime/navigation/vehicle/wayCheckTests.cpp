#include "../../../testHarness.h"
#include "../benchPlanner.h"
#include "../navBench.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/speedProfile.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "wayChecks.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// The way checks (wayChecks.h): first each check shown to catch a way that
// breaks its rule and pass one that keeps it, then the gate suite, a gap the
// rig fits through with a few centimetres each side at every angle, for a
// car, a rig with a wide tool and a towing rig. Given a folder of route dumps
// in SFS_ROUTE_REPLAY it's the corpus checker instead: each dump planned
// again and every check run on the way found, each verdict written as a line
// of JSON for the reports to read.
//
// SFS_WAY_CHECK_PARTS picks what runs, a list of: self (the checks' own
// tests), gates (the gate suite), corpus (the dumps), corpus-gates (the gate
// suite for every rig the dumps hold); the default is self and gates, or
// corpus with a folder given. The corpus's settings:
// - SFS_WAY_CHECK_OUT: the folder its lines go to (verdicts-<label>.jsonl,
//   gates-<label>.jsonl); none: printed only;
// - SFS_WAY_CHECK_LABEL: the corpus's name in its lines and files;
// - SFS_WAY_CHECK_SHARD=<i>/<n>: only every n-th case from the i-th, so
//   several processes share a corpus;
// - SFS_WAY_CHECK_SECONDS: real seconds a plan may take before it's stopped
//   (none: a plan ends by its own limits, the same on any machine).

using namespace sfs::nav;
using namespace sfs::nav::vehicle;
using namespace wayChecks;

namespace
{

/** Metres each side of a rig in the gate suite's gaps: a few centimetres. */
constexpr float GATE_SIDE = 0.05f;

/** Where a corpus's lines go: a file each, or nowhere. */
struct Outputs
{
  /** The gate suite's lines. */
  std::ofstream gates;
  /** The verdicts' lines. */
  std::ofstream verdicts;
};

/**
 * The first finding of a check among some.
 * @param findings the findings
 * @param check the check's id
 * @return the finding; a pass when the check didn't run
 */
Finding of(const std::vector<Finding>& findings, const std::string& check)
{
  for (const Finding& f : findings)
    if (f.check == check)
      return f;

  return {.check = check};
}

/**
 * Whether a part was picked to run (SFS_WAY_CHECK_PARTS).
 * @param part the part's name
 * @return true when it runs
 */
bool runs(const std::string& part)
{
  const char* parts = std::getenv("SFS_WAY_CHECK_PARTS");
  std::string list = parts ? parts : "";

  if (list.empty())
    list = std::getenv("SFS_ROUTE_REPLAY") ? "corpus" : "self,gates";

  std::stringstream in(list);
  std::string each;

  while (std::getline(in, each, ','))
    if (each == part)
      return true;

  return false;
}

/**
 * A setting from the environment as a number.
 * @param name its name
 * @param fallback its value when it isn't set
 * @return its value
 */
double setting(const char* name, double fallback)
{
  const char* value = std::getenv(name);
  return value ? std::atof(value) : fallback;
}

/**
 * The rig's name in a corpus line: what it is and its sizes.
 * @param v the rig
 * @return the name
 */
std::string rigName(const VehicleModel& v)
{
  float front = 0.0f;
  float back = 0.0f;

  for (const Box3& b : v.boxes)
  {
    front = std::max(front, b.front);
    back = std::min(back, b.back);
  }

  std::string name = text("%s %.1f m long, %.2f m wide, radius %.1f m",
                          v.trailer ? "towing" : "solo",
                          front - back,
                          2.0f * v.halfWidth(),
                          v.minRadius);

  if (v.trailer)
    name +=
        text(", trailer %.1f m on a %.1f m drawbar",
             boundsOf(v.trailer->boxes).front - boundsOf(v.trailer->boxes).back,
             v.trailer->drawbar);

  return name;
}

/**
 * The files a corpus's lines go to in SFS_WAY_CHECK_OUT, named with its label
 * and shard.
 * @param label the corpus's label
 * @param shard the shard's suffix; empty for none
 * @return the files; none open without the setting
 */
Outputs outputsFor(const std::string& label, const std::string& shard)
{
  Outputs out;
  const char* folder = std::getenv("SFS_WAY_CHECK_OUT");

  if (!folder)
    return out;

  std::filesystem::create_directories(folder);
  std::string file = label;
  std::replace(file.begin(), file.end(), '/', '-');
  const std::filesystem::path base(folder);
  out.gates.open(base / ("gates-" + file + shard + ".jsonl"));
  out.verdicts.open(base / ("verdicts-" + file + shard + ".jsonl"));
  return out;
}

/**
 * Findings as JSON, and how many failed.
 * @param findings the findings
 * @param failed set to how many failed
 * @return the JSON array
 */
nlohmann::json findingsJson(const std::vector<Finding>& findings, int& failed)
{
  nlohmann::json out = nlohmann::json::array();
  failed = 0;

  for (const Finding& f : findings)
  {
    out.push_back(toJson(f));
    failed += f.verdict == Verdict::Fail;
  }

  return out;
}

/**
 * Prints the findings that don't pass, a line each under a heading.
 * @param heading what was checked
 * @param findings the findings
 */
void printFindings(const std::string& heading,
                   const std::vector<Finding>& findings)
{
  for (const Finding& f : findings)
    if (f.verdict != Verdict::Pass)
      std::printf("    %s: %s %s: %s\n",
                  heading.c_str(),
                  f.check.c_str(),
                  verdictName(f.verdict),
                  f.detail.c_str());
}

/**
 * A way laid by hand from a request's start, sampled and its speeds laid as
 * a planned way's are.
 * @param q the request: its start, vehicle and speed cap
 * @param segments the way
 * @param startHitch the trailer's angle at its start
 * @return the way
 */
VehiclePath wayOf(const PlanRequest& q,
                  std::vector<Segment> segments,
                  float startHitch = 0.0f)
{
  VehiclePath path;
  path.start = q.from;
  path.startHitch = startHitch;
  path.segments = std::move(segments);
  sample(path,
         q.tunables.sampleStep,
         q.vehicle.trailer ? &*q.vehicle.trailer : nullptr);
  profile(path, q.vehicle, q.speedCap);
  return path;
}

/**
 * A wall from one point to another, 0.3 m thick and 1.4 m high.
 * @param a one end of its middle line
 * @param b the other end
 * @param id its entity
 * @return the wall
 */
Shape wall(glm::vec2 a, glm::vec2 b, uint64_t id)
{
  const glm::vec2 d = b - a;
  return {.centre = {0.5f * (a + b), 0.7f},
          .entity = id,
          .half = {0.5f * glm::length(d), 0.15f, 0.7f},
          .rotation = sfs::math::yawRotation(std::atan2(d.y, d.x)),
          .top = 1.4f};
}

/**
 * The gate suite over some rigs: each case planned and checked, a line of
 * JSON each to `out` when it's open, its gap verdict whether a clear way was
 * found through, and judged: that, and no other check failed.
 * @param rigs the rigs by name
 * @param seconds real seconds each plan may take
 * @param out where the lines go; may be closed
 * @param assert whether a case not found or failing is a test failure
 */
void gateSuite(const std::vector<std::pair<std::string, VehicleModel>>& rigs,
               double seconds,
               std::ofstream& out,
               bool assert)
{
  int found = 0;
  int cases = 0;

  for (const auto& [name, vehicle] : rigs)
    for (const Case& c : gateCases(name, vehicle, GATE_SIDE))
    {
      ++cases;
      const PlanResult r = navBench::planWithin(c.q, seconds);
      const std::vector<Finding> checked = checkWay(c.q, r);
      int failed = 0;
      const nlohmann::json findings = findingsJson(checked, failed);
      // The gap is the pen's one way in, so a way found clear went through it.
      const bool through = r.state == PlanState::Found &&
                           of(checked, "S-COL").verdict == Verdict::Pass;
      const bool ok = through && failed == 0;
      found += r.state == PlanState::Found;
      std::printf("  %s %s: state %d, %.2f s, %u nodes, %.0f ms\n",
                  ok ? "ok  " : "FAIL",
                  c.name.c_str(),
                  static_cast<int>(r.state),
                  r.seconds,
                  r.stats.nodes,
                  r.stats.ms);
      printFindings(c.name, checked);

      if (out.is_open())
        out << nlohmann::json{{"check", "S-GAP"},
                              {"case", c.name},
                              {"kind", c.kind},
                              {"rig", rigName(vehicle)},
                              {"verdict", through ? "pass" : "fail"},
                              {"state", static_cast<int>(r.state)},
                              {"why", r.why},
                              {"seconds", r.seconds},
                              {"nodes", r.stats.nodes},
                              {"findings", findings}}
                   .dump()
            << "\n"
            << std::flush;

      if (assert)
      {
        CHECK(r.state == PlanState::Found);
        CHECK(failed == 0);
      }
    }

  std::printf("  gates: %d of %d found\n", found, cases);
}

/**
 * The corpus checker: every dump in SFS_ROUTE_REPLAY of this shard planned
 * again and checked, a line each written to the outputs.
 * @param seconds real seconds each plan may take
 */
void checkCorpus(double seconds)
{
  const char* folder = std::getenv("SFS_ROUTE_REPLAY");

  if (!folder)
    return;

  const char* labelSetting = std::getenv("SFS_WAY_CHECK_LABEL");
  const std::string label = labelSetting ? labelSetting : folder;
  int shardIndex = 0;
  int shards = 1;
  std::string shard;

  if (const char* s = std::getenv("SFS_WAY_CHECK_SHARD");
      s && std::sscanf(s, "%d/%d", &shardIndex, &shards) == 2 && shards > 1)
    shard = "-" + std::to_string(shardIndex);
  else
    shards = 1;

  int refused = 0;
  int regions = 0;
  const std::vector<Case> cases = corpus(folder, refused, regions);
  Outputs out = outputsFor(label, shard);
  std::printf("  corpus %s: %zu dumps, %d with a goal region left out, %d "
              "refused\n",
              label.c_str(),
              cases.size(),
              regions,
              refused);

  if (runs("corpus-gates"))
  {
    std::vector<std::pair<std::string, VehicleModel>> rigs;

    for (const Case& c : cases)
      if (std::none_of(rigs.begin(),
                       rigs.end(),
                       [&](const auto& r) { return r.second == c.q.vehicle; }))
        rigs.emplace_back(rigName(c.q.vehicle), c.q.vehicle);

    for (std::size_t i = 0; i < rigs.size(); ++i)
      if (static_cast<int>(i % static_cast<std::size_t>(shards)) == shardIndex)
        gateSuite({rigs[i]}, seconds, out.gates, false);
  }

  if (!runs("corpus"))
    return;

  for (std::size_t i = 0; i < cases.size(); ++i)
  {
    if (static_cast<int>(i % static_cast<std::size_t>(shards)) != shardIndex)
      continue;

    const Case& c = cases[i];
    const std::string file = c.name.substr(0, c.name.find(' '));
    const PlanResult r = navBench::planWithin(c.q, seconds);
    const std::vector<Finding> checked = checkWay(c.q, r);
    int failed = 0;
    const nlohmann::json line = {
        {"corpus", label},
        {"case", file},
        {"name", c.name},
        {"kind", c.kind},
        {"rig", rigName(c.q.vehicle)},
        {"state", static_cast<int>(r.state)},
        {"why", r.why},
        {"seconds", r.seconds},
        {"cusps", cuspsOf(r.path.segments)},
        {"backing", backingOf(r.path.segments)},
        {"nodes", r.stats.nodes},
        {"ms", r.stats.ms},
        {"from", {c.q.from.position.x, c.q.from.position.y, c.q.from.heading}},
        {"findings", findingsJson(checked, failed)}};
    std::printf("  %s %s %s: state %d, %.2f s, %d cusps, %.1f m back, %u "
                "nodes, %.0f ms, %d failed\n",
                failed ? "FAIL" : "ok  ",
                c.kind.c_str(),
                c.name.c_str(),
                static_cast<int>(r.state),
                r.seconds,
                cuspsOf(r.path.segments),
                backingOf(r.path.segments),
                r.stats.nodes,
                r.stats.ms,
                failed);
    printFindings(file, checked);

    if (out.verdicts.is_open())
      out.verdicts << line.dump() << "\n" << std::flush;
  }
}

} // namespace

int main()
{
  const double seconds = setting("SFS_WAY_CHECK_SECONDS", 0.0);

  if (runs("self"))
  {
    // An open yard with one wall across it, from x = 20, y = -30 to 30.
    PlanRequest q;
    q.vehicle = navBench::truck();
    q.map = Costmap::build({wall({20.0f, -30.0f}, {20.0f, 30.0f}, 7)});
    q.from = {{0.0f, 0.0f}, 0.0f};
    q.goals = {{.pose = {{12.0f, 0.0f}, 0.0f}}};

    TEST("a straight way clear of the wall should pass every way check")
    {
      const PlanResult r = planNow(q);
      CHECK(r.state == PlanState::Found);
      const std::vector<Finding> checked = checkWay(q, r);
      CHECK(checked.size() == 2u);

      for (const Finding& f : checked)
        CHECK(f.verdict == Verdict::Pass);
    }

    TEST("a way run into the wall should fail the collision check where it "
         "first touches")
    {
      const Finding f = collision(q, wayOf(q, {{.gear = 1, .length = 30.0f}}));
      CHECK(f.verdict == Verdict::Fail);
      // The truck's nose, 3.87 m ahead, touches the wall's face, 19.85 m
      // out.
      CHECK(f.at > 15.5f);
      CHECK(f.at < 16.1f);
    }

    TEST("a trailer swung past its backing limit should fail the trailer "
         "check")
    {
      PlanRequest t = q;
      t.vehicle = navBench::towing();
      const Finding f =
          trailer(t, wayOf(t, {{.gear = -1, .length = 3.0f}}, 0.9f));
      CHECK(f.verdict == Verdict::Fail);
      CHECK(f.at >= 0.0f);
    }
  }

  if (runs("gates"))
  {
    TEST("the gate suite: a gap each rig fits through with a few cm each "
         "side should be found at every angle from 0 to 90 degrees, its way "
         "passing every way check")
    {
      std::ofstream none;
      gateSuite({{"car", navBench::car()},
                 {"wide tool", navBench::wideTool()},
                 {"towing", navBench::towing()}},
                seconds,
                none,
                true);
    }
  }

  if (runs("corpus") || runs("corpus-gates"))
  {
    TEST("the route corpus in SFS_ROUTE_REPLAY should each be planned again "
         "and checked, every verdict written")
    {
      checkCorpus(seconds);
    }
  }

  return testing::report("wayCheckTests");
}
