#include "../../../testHarness.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"
#include "wayChecks.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// The way checks (wayChecks.h): first each check shown to catch a way that
// breaks its rule and pass one that keeps it, then the gate suite, a gap the
// rig fits through with a few centimetres each side at every angle, for a
// car, a rig with a wide tool and a towing rig. Given a folder of route dumps
// in SFS_ROUTE_REPLAY it's the corpus checker instead: each dump planned
// again and every check run on the way found, and on the way the dump
// recorded, each verdict written as a line of JSON for the reports to read.
//
// SFS_WAY_CHECK_PARTS picks what runs, a list of: self (the checks' own
// tests), gates (the gate suite), corpus (the dumps), corpus-gates (the gate
// suite for every rig the dumps hold); the default is self and gates, or
// corpus with a folder given. The corpus's settings:
// - SFS_WAY_CHECK_OUT: the folder its lines go to (verdicts-<label>.jsonl,
//   ways-<label>.jsonl, gates-<label>.jsonl); none: printed only;
// - SFS_WAY_CHECK_LABEL: the corpus's name in its lines and files;
// - SFS_WAY_CHECK_WITNESS: a folder of an earlier run's ways files, each way
//   kept as a witness of its request for the optimal check;
// - SFS_WAY_CHECK_SHARD=<i>/<n>: only every n-th case from the i-th, so
//   several processes share a corpus;
// - SFS_WAY_CHECK_SECONDS: real seconds a plan may take before it's stopped
//   (600);
// - SFS_WAY_CHECK_EPSILON: the bound the optimal check judges by
//   (Tunables::epsilon).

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
  /** The ways' lines. */
  std::ofstream ways;
};

/**
 * A truck as the planner sees it.
 * @return the truck
 */
VehicleModel truck()
{
  VehicleModel v;
  v.boxes = {{.back = -1.11f, .front = 3.87f, .half = 1.31f, .top = 3.0f}};
  v.minRadius = 4.61f;
  v.wheelbase = 2.62f;
  v.steerRate = 1.22f;
  v.topSpeed = 8.0f;
  return v;
}

/**
 * The truck with a wide tool mounted behind it.
 * @return the rig
 */
VehicleModel rig()
{
  VehicleModel v = truck();
  v.boxes.push_back({.back = -4.5f,
                     .bottom = 0.2f,
                     .front = -1.0f,
                     .half = 1.9f,
                     .top = 1.5f});
  v.minRadius = 6.0f;
  return v;
}

/**
 * The truck towing a trailer.
 * @return the rig
 */
VehicleModel towing()
{
  VehicleModel v = truck();
  Towed t;
  t.hitchBehind = 1.0f;
  t.drawbar = 4.26f;
  t.box = {
      .back = -2.2f, .bottom = 0.3f, .front = 3.4f, .half = 1.24f, .top = 2.1f};
  v.trailer = t;
  v.minRadius = 6.5f;
  return v;
}

/**
 * A wall from one point to another.
 * @param a one end
 * @param b the other end
 * @param id its solid's id
 * @return the wall's outline
 */
SolidOutline wall(glm::vec2 a, glm::vec2 b, uint64_t id)
{
  const glm::vec2 d = b - a;
  return {.centre = 0.5f * (a + b),
          .half = {0.5f * glm::length(d), 0.15f},
          .id = id,
          .top = 1.4f,
          .yaw = std::atan2(d.y, d.x)};
}

/**
 * The first finding of a check in a report.
 * @param report the report
 * @param check the check's id
 * @return the finding; a pass when the check didn't run
 */
Finding of(const Report& report, const std::string& check)
{
  for (const Finding& f : report.findings)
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

  char out[160];
  std::snprintf(out,
                sizeof(out),
                "%s %.1f m long, %.2f m wide, radius %.1f m",
                v.trailer ? "towing" : "solo",
                front - back,
                2.0f * v.halfWidth(),
                v.minRadius);
  std::string name = out;

  if (v.trailer)
  {
    std::snprintf(out,
                  sizeof(out),
                  ", trailer %.1f m on a %.1f m drawbar",
                  v.trailer->box.front - v.trailer->box.back,
                  v.trailer->drawbar);
    name += out;
  }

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
  out.ways.open(base / ("ways-" + file + shard + ".jsonl"));
  return out;
}

/**
 * The ways an earlier run wrote (SFS_WAY_CHECK_WITNESS), each a witness of its
 * request, by its corpus label and case.
 * @return the witnesses; none without the setting
 */
std::map<std::string, Witness> earlierWays()
{
  std::map<std::string, Witness> out;
  const char* folder = std::getenv("SFS_WAY_CHECK_WITNESS");

  if (!folder || !std::filesystem::is_directory(folder))
    return out;

  for (const auto& file : std::filesystem::directory_iterator(folder))
  {
    if (!file.path().filename().string().starts_with("ways-"))
      continue;

    std::ifstream in(file.path());
    std::string line;

    while (std::getline(in, line))
    {
      const nlohmann::json j = nlohmann::json::parse(line, nullptr, false);

      if (j.is_discarded() || !j.contains("way"))
        continue;

      const nlohmann::json& w = j.at("way");
      const nlohmann::json& start = w.at("start");
      Witness witness{
          .source = "earlier run",
          .startHitch = w.value("startHitch", 0.0f),
          .start = {{start.at(0).get<float>(), start.at(1).get<float>()},
                    start.at(2).get<float>()}};

      for (const nlohmann::json& s : w.at("segments"))
        witness.segments.push_back({.gear = s.at(0).get<int>(),
                                    .length = s.at(1).get<float>(),
                                    .k0 = s.at(2).get<float>(),
                                    .k1 = s.at(3).get<float>()});

      out[j.value("corpus", "") + "|" + j.value("case", "")] =
          std::move(witness);
    }
  }

  return out;
}

/**
 * A plan's result for a recorded way, as if the planner had found it: its
 * path sampled and its time.
 * @param q the request
 * @param w the way
 * @return the result
 */
PlanResult resultOf(const PlanRequest& q, const Witness& w)
{
  PlanResult r;
  r.state = PlanState::Found;
  r.path = sampled(q, w);
  r.seconds = r.path.duration();
  return r;
}

/**
 * A report's findings as JSON, and how many failed.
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
 * Prints a report's findings that don't pass, a line each under a heading.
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
 * The gate suite over some rigs: each case planned and checked, a line of
 * JSON each to `out` when it's open, its gap verdict whether a clear way was
 * found through, and judged: that, and no other check failed.
 * @param rigs the rigs by name
 * @param options how the checks are run
 * @param out where the lines go; may be closed
 * @param assert whether a case not found or failing is a test failure
 */
void gateSuite(const std::vector<std::pair<std::string, VehicleModel>>& rigs,
               const Options& options,
               std::ofstream& out,
               bool assert)
{
  int found = 0;
  int cases = 0;

  for (const auto& [name, vehicle] : rigs)
    for (const Case& c : gateCases(name, vehicle, GATE_SIDE))
    {
      ++cases;
      const PlanResult r = planWithin(c.q, options.planSeconds);
      const Report report = checkWay(c.q, r, {}, options);
      int failed = 0;
      const nlohmann::json findings = findingsJson(report.findings, failed);
      // The gap is the pen's one way in, so a way found clear went through it.
      const bool through = r.state == PlanState::Found &&
                           of(report, "S-COL").verdict == Verdict::Pass;
      const bool ok = through && failed == 0;
      found += r.state == PlanState::Found;
      std::printf("  %s %s: state %d, %.2f s, %u nodes, %.0f ms\n",
                  ok ? "ok  " : "FAIL",
                  c.name.c_str(),
                  static_cast<int>(r.state),
                  r.seconds,
                  r.stats.nodes,
                  r.stats.ms);
      printFindings(c.name, report.findings);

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
 * again and checked, and the way the dump recorded checked too, a line each
 * written to the outputs.
 * @param options how the checks are run
 */
void checkCorpus(const Options& options)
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
  const std::map<std::string, Witness> earlier = earlierWays();
  Outputs out = outputsFor(label, shard);
  std::printf("  corpus %s: %zu dumps, %d with a goal region left out, %d "
              "refused, %zu earlier ways\n",
              label.c_str(),
              cases.size(),
              regions,
              refused,
              earlier.size());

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
        gateSuite({rigs[i]}, options, out.gates, false);
  }

  if (!runs("corpus"))
    return;

  for (std::size_t i = 0; i < cases.size(); ++i)
  {
    if (static_cast<int>(i % static_cast<std::size_t>(shards)) != shardIndex)
      continue;

    const Case& c = cases[i];
    const std::string file = c.name.substr(0, c.name.find(' '));
    std::vector<Witness> witnesses;

    if (c.recorded)
      witnesses.push_back(*c.recorded);

    if (const auto it = earlier.find(label + "|" + file); it != earlier.end())
      witnesses.push_back(it->second);

    const PlanResult r = planWithin(c.q, options.planSeconds);
    const Report report = checkWay(c.q, r, witnesses, options);
    int failed = 0;
    nlohmann::json line = {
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
        {"findings", findingsJson(report.findings, failed)}};

    // The way the game drove checked as it is, against the same alternatives.
    if (c.recorded)
    {
      const PlanResult played = resultOf(c.q, *c.recorded);
      const Report game =
          checkWay(c.q, played, {}, options, report.alternatives);
      int gameFailed = 0;
      line["recorded"] = {
          {"seconds", played.seconds},
          {"cusps", cuspsOf(played.path.segments)},
          {"backing", backingOf(played.path.segments)},
          {"findings", findingsJson(game.findings, gameFailed)}};
      printFindings(file + " (recorded)", game.findings);
    }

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
    printFindings(file, report.findings);

    if (out.verdicts.is_open())
      out.verdicts << line.dump() << "\n" << std::flush;

    if (out.ways.is_open() && r.state == PlanState::Found)
    {
      nlohmann::json alternatives = nlohmann::json::array();

      for (const Witness& w : witnessesOf(report.alternatives))
        alternatives.push_back(toJson(w));

      out.ways << nlohmann::json{{"corpus", label},
                                 {"case", file},
                                 {"way",
                                  toJson(
                                      Witness{.source = "found",
                                              .segments = r.path.segments,
                                              .startHitch = r.path.startHitch,
                                              .start = r.path.start})},
                                 {"alternatives", std::move(alternatives)}}
                      .dump()
               << "\n"
               << std::flush;
    }
  }
}

} // namespace

int main()
{
  Options options;
  options.planSeconds = setting("SFS_WAY_CHECK_SECONDS", options.planSeconds);
  options.epsilon =
      static_cast<float>(setting("SFS_WAY_CHECK_EPSILON", options.epsilon));

  if (runs("self"))
  {
    // An open yard with one wall across it, from x = 20, y = -30 to 30.
    const auto space = std::make_shared<BoxSpace>(
        std::vector<SolidOutline>{wall({20.0f, -30.0f}, {20.0f, 30.0f}, 7)});
    PlanRequest q;
    q.vehicle = truck();
    q.space = space;
    q.from = {{0.0f, 0.0f}, 0.0f};
    q.goals = {{.pose = {{12.0f, 0.0f}, 0.0f}}};

    TEST("a straight way clear of the wall should pass every way check")
    {
      const PlanResult r = planNow(q);
      CHECK(r.state == PlanState::Found);
      const Report report = checkWay(q, r, {}, options);

      for (const Finding& f : report.findings)
        CHECK(f.verdict == Verdict::Pass);
    }

    TEST("a way run into the wall should fail the collision check where it "
         "first touches")
    {
      const Witness w{
          .segments = {{.gear = 1, .length = 30.0f}}, .start = q.from};
      const Finding f = collision(q, sampled(q, w));
      CHECK(f.verdict == Verdict::Fail);
      // The truck's nose, 3.87 m ahead, touches the wall's face, 19.85 m out,
      // less the gap kept round it.
      CHECK(f.at > 15.5f);
      CHECK(f.at < 16.1f);
    }

    TEST("a trailer swung past its backing limit should fail the trailer "
         "check")
    {
      PlanRequest t = q;
      t.vehicle = towing();
      const Witness w{.segments = {{.gear = -1, .length = 3.0f}},
                      .startHitch = 0.9f,
                      .start = q.from};
      const Finding f = trailer(t, sampled(t, w));
      CHECK(f.verdict == Verdict::Fail);
      CHECK(f.at >= 0.0f);
    }

    TEST("a jump in the curvature mid-way should fail the wheel check, and "
         "full lock on a gentle bend found slower gentler should pass")
    {
      const float lock = 1.0f / q.vehicle.minRadius;
      const Witness jumps{.segments = {{.gear = 1, .length = 5.0f},
                                       {.gear = 1,
                                        .length = 2.0f,
                                        .k0 = 0.5f * lock,
                                        .k1 = 0.5f * lock}},
                          .start = q.from};
      const std::vector<Finding> found =
          wheel(q, sampled(q, jumps), std::nullopt, options);
      CHECK(found.front().verdict == Verdict::Fail);
      CHECK(std::abs(found.front().at - 5.0f) < 1e-3f);
      const Witness locked{
          .segments = {{.gear = 1, .length = 3.0f, .k0 = lock, .k1 = lock}},
          .start = q.from};
      CHECK(wheelLockOutside(q, sampled(q, locked)).has_value());
      PlanResult slower;
      slower.state = PlanState::Found;
      slower.seconds = 1000.0f;
      CHECK(wheel(q, sampled(q, locked), slower, options).back().verdict ==
            Verdict::Pass);
      PlanResult quicker = slower;
      quicker.seconds = 0.0f;
      CHECK(wheel(q, sampled(q, locked), quicker, options).back().verdict ==
            Verdict::Fail);
    }

    TEST("backing up mid-way on a trip should fail the reverse check where "
         "forward only takes no more than the authored share longer")
    {
      PlanResult shuffled;
      shuffled.state = PlanState::Found;
      shuffled.path = sampled(q,
                              Witness{.segments = {{.gear = 1, .length = 8.0f},
                                                   {.gear = -1, .length = 2.0f},
                                                   {.gear = 1, .length = 6.0f}},
                                      .start = q.from});
      shuffled.seconds = shuffled.path.duration();
      PlanResult ahead = planNow(q);
      const Finding f = reverse(q, shuffled, ahead, options);
      CHECK(f.verdict == Verdict::Fail);
      CHECK(std::abs(f.at - 8.0f) < 1e-3f);
      // Going forward a little slower is still the way to go; much slower,
      // backing is worth it.
      ahead.seconds = 1.05f * shuffled.seconds;
      CHECK(reverse(q, shuffled, ahead, options).verdict == Verdict::Fail);
      ahead.seconds = 1.2f * shuffled.seconds;
      CHECK(reverse(q, shuffled, ahead, options).verdict == Verdict::Pass);
      PlanResult blocked;
      blocked.state = PlanState::Blocked;
      CHECK(reverse(q, shuffled, blocked, options).verdict == Verdict::Pass);
    }

    TEST("a way not found should pass the proof check only Blocked with its "
         "blockers")
    {
      PlanResult r;
      r.state = PlanState::Blocked;
      r.why = "no way: every reachable pose searched";
      CHECK(proof(r).verdict == Verdict::Fail);
      r.blockers.push_back({.id = 7});
      CHECK(proof(r).verdict == Verdict::Pass);
      r.state = PlanState::Partial;
      r.why = "out of budget: searching on";
      CHECK(proof(r).verdict == Verdict::Fail);
    }

    TEST("a clear witness cheaper than the way found should fail the optimal "
         "check, and a dearer one pass it")
    {
      PlanResult shuffled;
      shuffled.state = PlanState::Found;
      const Witness dear{.source = "shuffled",
                         .segments = {{.gear = 1, .length = 6.0f},
                                      {.gear = -1, .length = 3.0f},
                                      {.gear = 1, .length = 9.0f}},
                         .start = q.from};
      shuffled.path = sampled(q, dear);
      const std::vector<Witness> straight{
          Witness{.source = "straight",
                  .segments = {{.gear = 1, .length = 12.0f}},
                  .start = q.from}};
      // Held to the quickest witness, as for a search meant to be optimal.
      Options exact = options;
      exact.epsilon = 1.0f;
      CHECK(optimal(q, shuffled, straight, exact).verdict == Verdict::Fail);
      const PlanResult direct = planNow(q);
      CHECK(direct.state == PlanState::Found);
      const std::vector<Witness> dearer{dear};
      CHECK(optimal(q, direct, dearer, exact).verdict == Verdict::Pass);
    }
  }

  if (runs("gates"))
  {
    TEST("the gate suite: a gap each rig fits through with a few cm each "
         "side should be found at every angle from 0 to 90 degrees, its way "
         "passing every way check")
    {
      std::ofstream none;
      gateSuite({{"car", truck()}, {"wide tool", rig()}, {"towing", towing()}},
                options,
                none,
                true);
    }
  }

  if (runs("corpus") || runs("corpus-gates"))
  {
    TEST("the route corpus in SFS_ROUTE_REPLAY should each be planned again "
         "and checked, every verdict written")
    {
      checkCorpus(options);
    }
  }

  return testing::report("wayCheckTests");
}
