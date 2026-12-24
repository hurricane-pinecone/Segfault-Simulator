#include "../../testHarness.h"
#include "behaviourChecks.h"
#include "benchPlanner.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "navBench.h"
#include "vehicle/wayChecks.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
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
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// navBench run (navBench.h): every scenario planned by the engine's planner
// over a costmap of its shapes (benchPlanner.h), timed and judged by the
// behaviour checks (behaviourChecks.h), then a few planned again and on four
// threads at once to see each comes out the same. Its numbers are printed by
// class as tables: plans found, partial and blocked, p50, p95 and slowest
// milliseconds, nodes, checks, shots, heuristic cells, costs and the ways'
// seconds; the gate suite by its side clearance; and each behaviour check's
// passes, fails and unknowns. A failing check and a way not the same again
// (B-SAME) fail the test; a time never does. Gates
// narrower than GATE_JUDGED_SIDE a side are planned and reported, never
// judged: they count in neither their class's times nor its checks. The
// numbers from before, master's planner over a Space, are N0's.
//
// Settings:
// - SFS_NAVBENCH_KINDS: the classes to run (nameOf()); all by default;
// - SFS_NAVBENCH_ONLY: only scenarios whose names hold this;
// - SFS_NAVBENCH_ALL: 1 to plan the unjudged scenarios too (judged()), which
//   are skipped by default: they're only reported, and nearly all the run's
//   planning time goes on them;
// - SFS_NAVBENCH_EPSILON: the heuristic weight every plan uses
// (Tunables::epsilon);
// - SFS_NAVBENCH_CELL: the search's cell in metres every plan uses
// (Tunables::cell);
// - SFS_NAVBENCH_SECONDS: real seconds a plan may take before it's stopped
//   (none: a plan ends by its own limits, the same on any machine);
// - SFS_NAVBENCH_OUT: a file each plan is written to as a line of JSON;
// - SFS_NAVBENCH_TABLES: where the planner's distance tables are kept on
//   disk ("navbench-tables" in the working folder, the build tree under
//   ctest).

using namespace sfs;
using namespace sfs::nav;
using namespace sfs::nav::vehicle;
using namespace navBench;
using wayChecks::Finding;
using wayChecks::Verdict;

namespace
{

/** The behaviour checks run on every plan, in the order they're printed. */
const std::array<const char*, 9> CHECKS{"B-TOUCH",
                                        "B-GATE",
                                        "B-LOOP",
                                        "B-DETOUR",
                                        "B-CUSP",
                                        "B-REVERSE",
                                        "B-WHEEL",
                                        "B-LOCK",
                                        "B-ARRIVE"};
/**
 * Metres each side of the rig in its gap from which a gate scenario is
 * judged: the gateway bar (the owner's, 2026-12-21). Narrower gates are
 * reported only.
 */
constexpr float GATE_JUDGED_SIDE = 0.05f;
/** How many plans of each class the same-again check plans again. */
constexpr std::size_t SAME_PER_KIND = 2;
/** The most nodes a plan the same-again check plans again may have grown. */
constexpr uint32_t SAME_NODES = 50000;
/** How many threads the same-again check plans on at once. */
constexpr int SAME_THREADS = 4;

/** What a planner made of one scenario, and the checks' verdicts on it. */
struct Run
{
  /** The checks' verdicts, in CHECKS' order. */
  std::vector<Finding> findings;
  /** The plan. */
  PlanResult result;
  /** The scenario's index. */
  std::size_t scenario = 0;
  /** Real milliseconds the plan took, its planning state's tables included. */
  double wallMs = 0.0;
};

/**
 * Whether a scenario is judged: every one but a gate narrower than
 * GATE_JUDGED_SIDE a side, which is only reported.
 * @param scenario the scenario
 * @return true when its times and checks count
 */
bool judged(const Scenario& scenario)
{
  return scenario.kind != Kind::Gateway ||
         scenario.gateSide >= GATE_JUDGED_SIDE - 1e-4f;
}

/**
 * Whether a name is in a comma-separated list from the environment.
 * @param variable the list's variable
 * @param name the name
 * @return true when it's listed, or the list isn't set
 */
bool listed(const char* variable, const std::string& name)
{
  const char* list = std::getenv(variable);

  if (!list || !*list)
    return true;

  std::stringstream in(list);
  std::string each;

  while (std::getline(in, each, ','))
    if (each == name)
      return true;

  return false;
}

/**
 * A percentile of some values, interpolated between the nearest two.
 * @param v the values
 * @param p the percentile, 0 to 100
 * @return the value there; 0 for none
 */
double percentile(std::vector<double> v, double p)
{
  if (v.empty())
    return 0.0;

  std::sort(v.begin(), v.end());
  const double k = (static_cast<double>(v.size()) - 1.0) * p / 100.0;
  const std::size_t f = static_cast<std::size_t>(k);
  const std::size_t c = std::min(f + 1, v.size() - 1);
  return v[f] + (v[c] - v[f]) * (k - static_cast<double>(f));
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
 * The shortest straight backing-in into the goal a way ends backing into
 * that fits, as B-REVERSE holds the way's final leg to: of straights every
 * BACK_IN_STEP up to a step past the final leg, the shortest clear by the
 * oracle (backInFrom()) to whose start the rig finds a way forward only from
 * its own start.
 * @param planner the planner
 * @param scenario the scenario
 * @param result what was planned
 * @return its metres; none when the way doesn't end backing or none fits
 */
std::optional<float> leastBackIn(const Planner& planner,
                                 const Scenario& scenario,
                                 const PlanResult& result)
{
  const float leg = reversingOf(result.path).finalLeg;

  if (result.state != PlanState::Found || leg <= 0.0f)
    return std::nullopt;

  const std::size_t goal =
      result.goal >= 0 ? static_cast<std::size_t>(result.goal) : 0;

  for (float metres = BACK_IN_STEP; metres <= leg + BACK_IN_STEP;
       metres += BACK_IN_STEP)
  {
    const std::optional<Pose2> from = backInFrom(scenario, goal, metres);

    if (from &&
        planner.plan(forwardTo(scenario, *from)).state == PlanState::Found)
      return metres;
  }

  return std::nullopt;
}

/**
 * Every behaviour check of one plan, planning the alternatives a check needs
 * on the same planner.
 * @param planner the planner
 * @param scenario the scenario
 * @param result what it planned
 * @param reference the scenario's detourReference(); none when not open
 *   ground
 * @return the verdicts, in CHECKS' order
 */
std::vector<Finding> judge(const Planner& planner,
                           const Scenario& scenario,
                           const PlanResult& result,
                           const DetourReference& reference)
{
  const bool found = result.state == PlanState::Found;
  std::vector<Finding> out;
  out.push_back(found ? checkTouch(scenario, result.path)
                      : wayChecks::findingOf(
                            "B-TOUCH", Verdict::Pass, "no way to check"));
  out.push_back(
      scenario.kind == Kind::Gateway
          ? checkGate(result, out.front())
          : wayChecks::findingOf("B-GATE", Verdict::Pass, "not a gate"));
  out.push_back(checkLoops(result));
  out.push_back(checkDetour(scenario, result, reference));
  const Reversing reversing = reversingOf(result.path);
  std::optional<PlanResult> forwardOnly;

  if (found && scenario.vehicle.mayReverse && reversing.reversed > 0.0f)
    forwardOnly = planner.plan(forwardOnlyOf(scenario));

  out.push_back(checkCusps(scenario, result, forwardOnly));
  out.push_back(checkReverse(
      scenario, result, forwardOnly, leastBackIn(planner, scenario, result)));
  out.push_back(checkWheel(scenario, result));
  std::optional<PlanResult> halfLock;

  if (holdsFullLock(scenario, result))
    halfLock = planner.plan(halfLockOf(scenario));

  out.push_back(checkLock(scenario, result, halfLock));
  out.push_back(checkArrival(scenario, result));
  return out;
}

/**
 * How much of its lock a way uses: the mean of |k| / kmax over its length,
 * and the most, kmax the rig's full lock.
 * @param scenario the scenario, whose rig gives full lock
 * @param path the way
 * @param mean given the length-weighted mean share; 0 for no way
 * @param most given the largest share
 */
void lockUsed(const Scenario& scenario,
              const VehiclePath& path,
              float& mean,
              float& most)
{
  const float kmax = std::max(scenario.vehicle.maxCurvature(), 1e-6f);
  float weighed = 0.0f;
  float length = 0.0f;
  most = 0.0f;

  for (const Segment& seg : path.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    const float a = std::abs(seg.k0);
    const float b = std::abs(seg.k1);

    // A segment whose curvature crosses straight is two triangles.
    const bool crosses = (seg.k0 > 0.0f) != (seg.k1 > 0.0f) && a + b > 0.0f;
    weighed += crosses ? 0.5f * seg.length * (a * a + b * b) / (a + b)
                       : 0.5f * seg.length * (a + b);
    length += seg.length;
    most = std::max({most, a / kmax, b / kmax});
  }

  mean = length > 0.0f ? weighed / (length * kmax) : 0.0f;
}

/**
 * Plans and judges every scenario on a planner, a line printed for each and
 * its findings that don't pass, and each written to `out` when it's open.
 * @param planner the planner
 * @param all the scenarios
 * @param references each scenario's detourReference()
 * @param out where the JSON lines go; may be closed
 * @return the runs, in the scenarios' order
 */
std::vector<Run> runAll(const Planner& planner,
                        const std::vector<Scenario>& all,
                        const std::vector<DetourReference>& references,
                        std::ofstream& out)
{
  std::vector<Run> runs;
  runs.reserve(all.size());

  for (std::size_t i = 0; i < all.size(); ++i)
  {
    const Scenario& s = all[i];
    const auto start = std::chrono::steady_clock::now();
    PlanResult r = planner.plan(s);
    const double wall = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - start)
                            .count();
    std::vector<Finding> findings = judge(planner, s, r, references[i]);
    float lockMean = 0.0f;
    float lockMost = 0.0f;
    lockUsed(s, r.path, lockMean, lockMost);
    const std::string why = r.why.empty() ? "" : " (" + r.why + ")";
    std::printf("  %s %s: state %d, %.2f s, cost %.1f, %.1f m, %u nodes, %u "
                "shots, %.1f ms%s\n",
                nameOf(s.kind),
                s.name.c_str(),
                static_cast<int>(r.state),
                r.seconds,
                r.cost,
                r.path.length(),
                r.stats.nodes,
                r.stats.shots,
                r.stats.ms,
                why.c_str());

    for (const Finding& f : findings)
      if (f.verdict != Verdict::Pass)
        std::printf("    %s %s: %s\n",
                    f.check.c_str(),
                    wayChecks::verdictName(f.verdict),
                    f.detail.c_str());

    if (out.is_open())
    {
      nlohmann::json checks = nlohmann::json::array();

      for (const Finding& f : findings)
        checks.push_back(wayChecks::toJson(f));

      out << nlohmann::json{{"planner", planner.name},
                            {"kind", nameOf(s.kind)},
                            {"name", s.name},
                            {"state", static_cast<int>(r.state)},
                            {"why", r.why},
                            {"ms", r.stats.ms},
                            {"wallMs", wall},
                            {"tableMs", r.stats.tableMs},
                            {"setupMs", r.stats.setupMs},
                            {"heuristicMs", r.stats.heuristicMs},
                            {"routeMs", r.stats.routeMs},
                            {"growMs", r.stats.growMs},
                            {"shotMs", r.stats.shotMs},
                            {"smoothMs", r.stats.smoothMs},
                            {"exactMs", r.stats.exactMs},
                            {"profileMs", r.stats.profileMs},
                            {"checkMs", r.stats.checkMs},
                            {"costMs", r.stats.costMs},
                            {"nodes", r.stats.nodes},
                            {"shots", r.stats.shots},
                            {"areas", r.stats.areas},
                            {"guidePoses", r.stats.guidePoses},
                            {"wholeTrip", r.stats.wholeTrip},
                            {"heuristicCells", r.stats.heuristicCells},
                            {"judged", judged(s)},
                            {"checks", r.stats.checks},
                            {"broadChecks", r.stats.broadChecks},
                            {"cost", r.cost},
                            {"seconds", r.seconds},
                            {"length", r.path.length()},
                            {"cusps", wayChecks::cuspsOf(r.path.segments)},
                            {"reversed", reversingOf(r.path).reversed},
                            {"lockMean", lockMean},
                            {"lockMost", lockMost},
                            {"findings", std::move(checks)}}
                 .dump()
          << "\n"
          << std::flush;
    }

    runs.push_back({.findings = std::move(findings),
                    .result = std::move(r),
                    .scenario = i,
                    .wallMs = wall});
  }

  return runs;
}

/**
 * Prints the planner's numbers by class, as tables: its plans and times, the
 * gate suite by side clearance, and its behaviour checks' verdicts; each
 * failing check fails the test, judged scenarios only (judged()).
 * @param planner the planner
 * @param all the scenarios
 * @param runs what it made of them
 */
void summarise(const Planner& planner,
               const std::vector<Scenario>& all,
               const std::vector<Run>& runs)
{
  std::printf("\n  navBench, %s:\n\n", planner.name.c_str());
  std::printf("  | class | n | found | partial | cancelled | blocked | p50 ms "
              "| p95 ms | worst ms | target p50 / p95 | nodes p50 / p95 | "
              "exact checks p50 | broad checks p50 | shots p50 | heuristic "
              "cells p50 | cost p50 | path s p50 |\n");
  std::printf("  |---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|"
              "---|---|\n");
  std::vector<std::array<std::array<int, 3>, CHECKS.size()>> verdicts(
      KIND_COUNT);

  for (std::size_t k = 0; k < KIND_COUNT; ++k)
  {
    const Kind kind = static_cast<Kind>(k);
    std::vector<double> ms;
    std::vector<double> nodes;
    std::vector<double> exact;
    std::vector<double> broad;
    std::vector<double> shots;
    std::vector<double> cells;
    std::vector<double> costs;
    std::vector<double> seconds;
    int found = 0;
    int partial = 0;
    int cancelled = 0;
    int blocked = 0;

    for (const Run& run : runs)
    {
      if (all[run.scenario].kind != kind || !judged(all[run.scenario]))
        continue;

      const PlanResult& r = run.result;
      ms.push_back(r.stats.ms);
      nodes.push_back(static_cast<double>(r.stats.nodes));
      exact.push_back(static_cast<double>(r.stats.checks));
      broad.push_back(static_cast<double>(r.stats.broadChecks));
      shots.push_back(static_cast<double>(r.stats.shots));
      cells.push_back(static_cast<double>(r.stats.heuristicCells));
      found += r.state == PlanState::Found;
      blocked += r.state == PlanState::Blocked;
      cancelled += r.state == PlanState::Partial && r.why == "cancelled";
      partial += r.state == PlanState::Partial && r.why != "cancelled";

      if (r.state == PlanState::Found)
      {
        costs.push_back(r.cost);
        seconds.push_back(r.seconds);
      }

      for (std::size_t c = 0; c < CHECKS.size(); ++c)
        ++verdicts[k][c][static_cast<std::size_t>(run.findings[c].verdict)];
    }

    if (ms.empty())
      continue;

    const Target target = targetOf(kind);
    std::printf("  | %s | %zu | %d | %d | %d | %d | %.1f | %.1f | %.1f | %.0f "
                "/ %.0f | %.0f / %.0f | %.0f | %.0f | %.0f | %.0f | %.1f | "
                "%.1f |\n",
                nameOf(kind),
                ms.size(),
                found,
                partial,
                cancelled,
                blocked,
                percentile(ms, 50),
                percentile(ms, 95),
                *std::max_element(ms.begin(), ms.end()),
                target.p50,
                target.p95,
                percentile(nodes, 50),
                percentile(nodes, 95),
                percentile(exact, 50),
                percentile(broad, 50),
                percentile(shots, 50),
                percentile(cells, 50),
                percentile(costs, 50),
                percentile(seconds, 50));
  }

  // The gate suite by how much room the gap leaves each side.
  std::map<float, std::vector<const Run*>> bySide;

  for (const Run& run : runs)
    if (all[run.scenario].kind == Kind::Gateway)
      bySide[all[run.scenario].gateSide].push_back(&run);

  if (!bySide.empty())
  {
    std::printf(
        "\n  | gate side | judged | found | p50 ms | p95 ms | worst ms |\n");
    std::printf("  |---|---|---|---|---|---|\n");

    for (const auto& [side, sided] : bySide)
    {
      std::vector<double> ms;
      int found = 0;

      for (const Run* run : sided)
      {
        ms.push_back(run->result.stats.ms);
        found += run->result.state == PlanState::Found;
      }

      std::printf("  | %.2f m | %s | %d / %zu | %.1f | %.1f | %.1f |\n",
                  side,
                  judged(all[sided.front()->scenario]) ? "yes" : "no",
                  found,
                  sided.size(),
                  percentile(ms, 50),
                  percentile(ms, 95),
                  *std::max_element(ms.begin(), ms.end()));
    }
  }

  std::printf("\n  | class |");

  for (const char* check : CHECKS)
    std::printf(" %s |", check);

  std::printf("\n  |---|");

  for (std::size_t c = 0; c < CHECKS.size(); ++c)
    std::printf("---|");

  std::printf("\n");

  for (std::size_t k = 0; k < KIND_COUNT; ++k)
  {
    const Kind kind = static_cast<Kind>(k);
    const bool any = std::any_of(runs.begin(),
                                 runs.end(),
                                 [&](const Run& run) {
                                   return all[run.scenario].kind == kind &&
                                          judged(all[run.scenario]);
                                 });

    if (!any)
      continue;

    std::printf("  | %s |", nameOf(kind));

    // Passes, fails and unknowns.
    for (std::size_t c = 0; c < CHECKS.size(); ++c)
      std::printf(" %d / %d / %d |",
                  verdicts[k][c][0],
                  verdicts[k][c][1],
                  verdicts[k][c][2]);

    std::printf("\n");
  }

  std::printf("\n  (each check: passes / fails / unknowns)\n");

  for (const Run& run : runs)
  {
    if (!judged(all[run.scenario]))
      continue;

    for (const Finding& f : run.findings)
      CHECK(f.verdict != Verdict::Fail);
  }
}

/**
 * B-SAME over a few plans of each class: each planned again on this thread,
 * then on SAME_THREADS threads at once, each in its own order, and held to
 * the first plan bit for bit, the other threads' plans running meanwhile;
 * the verdicts printed, and each failure fails the test.
 * @param planner the planner
 * @param all the scenarios
 * @param runs what it made of them the first time
 */
void sameAgain(const Planner& planner,
               const std::vector<Scenario>& all,
               const std::vector<Run>& runs)
{
  std::vector<const Run*> picked;
  std::array<std::size_t, KIND_COUNT> taken{};

  for (const Run& run : runs)
  {
    const std::size_t k = static_cast<std::size_t>(all[run.scenario].kind);

    if (taken[k] < SAME_PER_KIND && run.result.state == PlanState::Found &&
        run.result.stats.nodes < SAME_NODES)
    {
      picked.push_back(&run);
      ++taken[k];
    }
  }

  std::vector<Finding> findings;

  for (const Run* run : picked)
    findings.push_back(
        checkSame(run->result, planner.plan(all[run->scenario])));

  std::vector<std::vector<PlanResult>> threaded(SAME_THREADS);
  std::vector<std::thread> threads;

  for (int t = 0; t < SAME_THREADS; ++t)
    threads.emplace_back(
        [&, t]
        {
          std::vector<PlanResult>& mine = threaded[static_cast<std::size_t>(t)];
          mine.resize(picked.size());

          for (std::size_t n = 0; n < picked.size(); ++n)
          {
            const std::size_t i =
                (n + static_cast<std::size_t>(t)) % picked.size();
            mine[i] = planner.plan(all[picked[i]->scenario]);
          }
        });

  for (std::thread& thread : threads)
    thread.join();

  for (const std::vector<PlanResult>& mine : threaded)
    for (std::size_t i = 0; i < picked.size(); ++i)
      findings.push_back(checkSame(picked[i]->result, mine[i]));

  int passed = 0;

  for (std::size_t i = 0; i < findings.size(); ++i)
  {
    const Finding& f = findings[i];
    passed += f.verdict == Verdict::Pass;

    if (f.verdict != Verdict::Pass)
      std::printf("    B-SAME %s: %s: %s\n",
                  wayChecks::verdictName(f.verdict),
                  all[picked[i % picked.size()]->scenario].name.c_str(),
                  f.detail.c_str());

    CHECK(f.verdict != Verdict::Fail);
  }

  std::printf("  B-SAME, %s: %d of %zu plans of %zu scenarios the same, "
              "again and on %d threads\n",
              planner.name.c_str(),
              passed,
              findings.size(),
              picked.size(),
              SAME_THREADS);
}

} // namespace

int main()
{
  // A line at a time, so its lines keep their place among the harness's.
  std::setvbuf(stdout, nullptr, _IOLBF, BUFSIZ);
  std::vector<Scenario> all;
  const char* only = std::getenv("SFS_NAVBENCH_ONLY");
  const char* everyOne = std::getenv("SFS_NAVBENCH_ALL");
  const bool unjudgedToo = everyOne && std::string_view(everyOne) == "1";
  int skipped = 0;

  for (Scenario& s : scenarios())
  {
    if (!listed("SFS_NAVBENCH_KINDS", nameOf(s.kind)) ||
        (only && s.name.find(only) == std::string::npos))
      continue;

    if (!unjudgedToo && !judged(s))
    {
      ++skipped;
      continue;
    }

    all.push_back(std::move(s));
  }

  if (skipped > 0)
    std::printf("  %d unjudged scenarios skipped (SFS_NAVBENCH_ALL=1 runs "
                "them)\n",
                skipped);

  TEST("the scenarios should cover every class, each rig standing clear at "
       "its start and its goals by the oracle")
  {
    std::array<int, KIND_COUNT> counts{};

    for (const Scenario& s : all)
    {
      ++counts[static_cast<std::size_t>(s.kind)];
      CHECK(!touchAt(*s.shapes, s.vehicle, s.start, s.hitch, 0.0f));

      for (const Goal& g : s.goals)
        CHECK(!touchAt(
            *s.shapes, s.vehicle, g.pose, g.hitch.value_or(0.0f), 0.0f));
    }

    for (std::size_t k = 0; k < KIND_COUNT; ++k)
      std::printf(
          "  %s: %d scenarios\n", nameOf(static_cast<Kind>(k)), counts[k]);

    if (!std::getenv("SFS_NAVBENCH_KINDS") && !only)
      for (const int n : counts)
        CHECK(n > 0);
  }

  TEST("the oracle should find a rig touching a wall it stands into, within "
       "its gap of one just short of it, and a way clear beside it")
  {
    const auto wall = std::make_shared<const std::vector<Shape>>(
        std::vector<Shape>{{.bottom = 0.0f,
                            .centre = {10.0f, 0.0f, 1.5f},
                            .entity = 7,
                            .half = {0.1f, 5.0f, 1.5f},
                            .kind = ShapeKind::Box,
                            .top = 3.0f}});
    const VehicleModel v = truck();
    const float face = 9.9f - v.boxes.front().front;
    CHECK(touchAt(*wall, v, {{face + 0.005f, 0.0f}, 0.0f}, 0.0f, 0.0f)
              .has_value());
    CHECK(!touchAt(*wall, v, {{face - 0.005f, 0.0f}, 0.0f}, 0.0f, 0.0f));
    CHECK(touchAt(*wall, v, {{face - 0.005f, 0.0f}, 0.0f}, 0.0f, 0.019f)
              .has_value());
    const Scenario s{.name = "oracle", .shapes = wall, .vehicle = v};
    VehiclePath into;
    into.start = {{face - 3.0f, 0.0f}, 0.0f};
    into.segments = {{.gear = 1, .length = 3.01f}};
    sample(into, 0.05f);
    const Finding hit = checkTouch(s, into);
    CHECK(hit.verdict == Verdict::Fail);
    CHECK(hit.at > 2.95f);
    VehiclePath beside;
    beside.start = {{face - 3.0f, 0.0f}, 0.5f * math::PI};
    beside.segments = {{.gear = 1, .length = 4.0f}};
    sample(beside, 0.05f);
    CHECK(checkTouch(s, beside).verdict == Verdict::Pass);
  }

  std::vector<DetourReference> references(all.size());

  for (std::size_t i = 0; i < all.size(); ++i)
    if (all[i].kind == Kind::OpenShort || all[i].kind == Kind::OpenLong)
      references[i] = detourReference(all[i]);

  const double seconds = setting("SFS_NAVBENCH_SECONDS", 0.0);
  const char* tables = std::getenv("SFS_NAVBENCH_TABLES");
  const Planner planner = costmapPlanner(
      seconds,
      tables && *tables ? std::filesystem::path(tables)
                        : std::filesystem::path("navbench-tables"));
  std::ofstream out;

  if (const char* file = std::getenv("SFS_NAVBENCH_OUT"))
    out.open(file);

  std::vector<Run> runs;

  TEST("every scenario should be planned, timed by class and pass every "
       "behaviour check")
  {
    runs = runAll(planner, all, references, out);
    summarise(planner, all, runs);
  }

  TEST("a few plans of each class should be the same again and on four "
       "threads at once")
  {
    sameAgain(planner, all, runs);
  }

  return testing::report("navBenchTests");
}
