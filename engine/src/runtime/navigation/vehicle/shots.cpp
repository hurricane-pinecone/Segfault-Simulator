#include "shots.h"

#include "engine/core/math/angles.h"
#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "hybridAStar.h"
#include "planMemory.h"
#include "searchScratch.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * Words walked at each steering level from a pose to each goal, and to each
 * lined-up pose, at most.
 */
constexpr int LEVEL_TRIES = 3;
/** Turning radii out from a goal it lines up to come straight in. */
constexpr float LINE_UP_RADII = 2.0f;
/**
 * Turning radii from a goal within which words with cusps are laid, and its
 * lined-up approach is tried: further off the search turns round on its own.
 */
constexpr float NEAR_GOAL_RADII = 4.0f;
/** Turning radii a node's shot reaches at least (Smac's analytic expansion). */
constexpr float REACH_RADII = 5.0f;

} // namespace

Shots::Shots(const RigCheck& rig, SearchScratch& scratch)
    : m_rig(rig), m_scratch(scratch), m_towing(rig.towed() != nullptr)
{
  if (!m_scratch.levels.empty())
    return;

  // Continuous-curvature words (Fraichard and Scheuer 2004) at full lock and
  // gentler ones, each level's clothoids as sharp as the wheel turns at the
  // speed its bend is taken at.
  const VehicleModel& v = rig.request.vehicle;
  const float kmax = 1.0f / std::max(rig.minRadius, 0.01f);
  PlanMemory* memory = memoryOf(rig.request);
  m_scratch.levels.reserve(std::size(LEVELS));

  for (const float level : LEVELS)
  {
    const float k = kmax * level;
    const float sigma = v.curvatureRate() /
                        std::max(v.speedAt(1, std::max(k, 1e-6f), 0.0f), 0.1f);

    if (memory)
      m_scratch.levels.emplace_back(
          k, sigma, memory->elementaryTurns(k, sigma));
    else
      m_scratch.levels.emplace_back(k, sigma);
  }
}

std::optional<Pose2> Shots::approach(const Goal& goal, int8_t* linedIn)
{
  const std::array<Segment, 2> ins = straightIns(goal);

  // The furthest out that's clear, where its trailer straightens for sure.
  for (std::size_t i = ins.size(); i-- > 0;)
    if (clearIn(goal, ins[i], linedIn[i]))
      return linedUp(goal, ins[i]);

  return std::nullopt;
}

float Shots::nodeReach() const
{
  return glm::max(
      REACH_RADII * m_rig.minRadius, m_rig.request.tunables.shotReach);
}

bool Shots::shoot(const RigCheck::Walk& from,
                  Pose2 at,
                  const Goal& goal,
                  float reach,
                  int8_t* linedIn,
                  std::vector<Segment>& out,
                  RigCheck::Walk& end)
{
  const StopwatchScope timed(profTimes().shot);
  const float straight = glm::length(goal.pose.position - at.position);
  const bool close = straight < NEAR_GOAL_RADII * m_rig.minRadius;
  const float most = std::max(m_rig.request.tunables.shotBound, 1.0f) *
                     shortestBetween(at, goal.pose);
  WordList& words = m_scratch.wordLists[0];
  wordsInto(at, goal.pose, close, 0, words);

  if (pick(from,
           at,
           goal,
           words,
           std::min(reach, most),
           nodeReach(),
           nullptr,
           out,
           end))
    return true;

  return close && linedIn && lineUp(from, at, goal, reach, linedIn, out, end);
}

bool Shots::shootIn(const RigCheck::Walk& from,
                    Pose2 at,
                    const Goal& goal,
                    int gear,
                    std::vector<Segment>& out,
                    RigCheck::Walk& end)
{
  const StopwatchScope timed(profTimes().shot);
  const float most = std::max(m_rig.request.tunables.shotBound, 1.0f) *
                     shortestBetween(at, goal.pose);
  WordList& words = m_scratch.wordLists[0];
  wordsInto(at, goal.pose, false, gear, words);
  return pick(from, at, goal, words, most, most, nullptr, out, end);
}

bool Shots::clearIn(const Goal& goal, const Segment& in, int8_t& clear) const
{
  if (!m_rig.mayDrive(in.gear) ||
      (goal.arriveGear != 0 && in.gear != goal.arriveGear))
    return false;

  // The straight in is the same from every pose shot from: walked once.
  if (clear == 0)
  {
    RigCheck::Walk last;
    last.gear = in.gear;
    const bool ok =
        m_rig.walk(
            linedUp(goal, in), std::span<const Segment>(&in, 1), true, last) &&
        arrives(last.end, goal.pose);
    clear = ok ? 1 : -1;
  }

  return clear > 0;
}

float Shots::estimate(std::span<const Segment> word) const
{
  float cost = 0.0f;
  int gear = 0;

  for (const Segment& s : word)
  {
    if (gear != 0 && gear != s.gear)
      cost += m_rig.costs.cuspMetres;

    gear = s.gear;
    cost += m_rig.stepCost(s.length,
                           0.5f * (std::abs(s.k0) + std::abs(s.k1)),
                           s.gear,
                           m_rig.floor,
                           0.0f);
  }

  return cost;
}

Pose2 Shots::linedUp(const Goal& goal, const Segment& in)
{
  // Behind the goal to drive in forward, ahead of it to back in.
  const float back = in.length * static_cast<float>(in.gear);
  return {goal.pose.position - math::directionOf(goal.pose.heading) * back,
          goal.pose.heading};
}

bool Shots::lineUp(const RigCheck::Walk& from,
                   Pose2 at,
                   const Goal& goal,
                   float reach,
                   int8_t* linedIn,
                   std::vector<Segment>& out,
                   RigCheck::Walk& end)
{
  // A goal hemmed in, in a garage or a gap, is reached straight in, the way
  // it faces or backing in, from its lined-up pose a turn or two out in the
  // open.
  const std::array<Segment, 2> ins = straightIns(goal);

  for (std::size_t i = 0; i < ins.size(); ++i)
  {
    const Segment& in = ins[i];

    if (!clearIn(goal, in, linedIn[i]))
      continue;

    // The word to the lined-up pose is bound by its own ends, as every
    // shot's is: the straight in is no allowance for a loop before it.
    const Pose2 lined = linedUp(goal, in);
    const float most = std::max(m_rig.request.tunables.shotBound, 1.0f) *
                       shortestBetween(at, lined);
    WordList& words = m_scratch.wordLists[1];
    wordsInto(at, lined, true, 0, words);

    if (pick(from,
             at,
             goal,
             words,
             std::min(reach, most),
             nodeReach(),
             &in,
             out,
             end))
      return true;
  }

  return false;
}

bool Shots::pick(const RigCheck::Walk& from,
                 Pose2 at,
                 const Goal& goal,
                 const WordList& words,
                 float most,
                 float mostBacking,
                 const Segment* in,
                 std::vector<Segment>& out,
                 RigCheck::Walk& end)
{
  std::array<int, std::size(LEVELS)> tried{};
  float best = std::numeric_limits<float>::infinity();
  bool found = false;

  // Of the cheapest few words at each level that come in as asked and within
  // the bound, the clear one whose walk costs least: a gentler one that
  // keeps clear is tried even where tighter ones are cheaper by estimate and
  // touch. The words come cheapest first by an estimate no walk comes in
  // under, so once one is no cheaper than the best walked, none after it is.
  for (std::size_t wi = 0; wi < words.size(); ++wi)
  {
    const WordList::Entry& entry = words.order[wi];

    if (entry.estimate >= best)
      break;

    const std::span<const Segment> word = words.at(wi);

    if (lengthOf(word) > most || backingOf(word) > mostBacking)
      continue;

    std::span<const Segment> laid = word;

    if (in)
    {
      m_scratch.whole.assign(word.begin(), word.end());
      m_scratch.whole.push_back(*in);
      laid = m_scratch.whole;
    }

    if (!arrivesAsAsked(goal, laid, m_rig.length) ||
        tried[entry.level]++ >= LEVEL_TRIES)
      continue;

    ++m_walked;
    RigCheck::Walk w;

    if (!walkWord(from, at, laid, goal, w))
      continue;

    const float cost = w.cost - from.cost;

    if (cost >= best)
      continue;

    best = cost;
    found = true;
    out.assign(laid.begin(), laid.end());
    end = w;
  }

  return found;
}

float Shots::shortestBetween(Pose2 a, Pose2 b) const
{
  const bool reverse = m_rig.mayDrive(-1) && !m_towing;
  return reverse ? reedsSheppLength(a, b, m_rig.minRadius)
                 : dubinsLength(a, b, m_rig.minRadius);
}

float Shots::straightensOver(const Goal& goal) const
{
  // Pulled straight, a trailer's angle falls off by a factor of e every
  // drawbar's length.
  const Towed& towed = *m_rig.towed();
  const float most = towed.forwardLimit;
  const float asked = std::max(goal.hitchTolerance, 1e-3f);
  return most > asked ? towed.drawbar * std::log(most / asked) : 0.0f;
}

std::array<Segment, 2> Shots::straightIns(const Goal& goal) const
{
  // Asked to come to it in a gear, the straight in is at least the rig's
  // length, the whole rig coming in that way.
  const float run =
      goal.arriveGear != 0
          ? std::max(LINE_UP_RADII * m_rig.minRadius, m_rig.length)
          : LINE_UP_RADII * m_rig.minRadius;

  // A rig without a trailer drives in or backs in. One towing only drives in,
  // from as near as that and from far enough out for its trailer to come
  // straight behind it whatever the turn before.
  return {Segment{1, run, 0.0f, 0.0f},
          m_towing
              ? Segment{1, std::max(run, straightensOver(goal)), 0.0f, 0.0f}
              : Segment{-1, run, 0.0f, 0.0f}};
}

bool Shots::walkWord(const RigCheck::Walk& from,
                     Pose2 at,
                     std::span<const Segment> word,
                     const Goal& goal,
                     RigCheck::Walk& w) const
{
  if (m_towing)
  {
    RigCheck::Walk dry = from;

    if (!m_rig.walk(at, word, false, dry) || !arrives(dry.end, goal.pose) ||
        !goal.hitchOk(dry.hitch))
      return false;
  }

  w = from;
  return m_rig.walk(at, word, true, w) && arrives(w.end, goal.pose) &&
         goal.hitchOk(w.hitch);
}

void Shots::wordsInto(Pose2 a,
                      Pose2 b,
                      bool cusps,
                      int gear,
                      WordList& out) const
{
  out.clear();
  const bool forward = m_rig.mayDrive(1) && gear >= 0;
  const bool reverse = m_rig.mayDrive(-1) && !m_towing && gear <= 0;

  for (std::size_t i = 0; i < m_scratch.levels.size(); ++i)
  {
    const Steering::Words words{.cusps = cusps && forward && reverse && i == 0,
                                .forward = forward,
                                .reverse = reverse};
    m_scratch.levels[i].paths(
        a,
        b,
        words,
        [&](std::span<const Segment> p)
        {
          out.order.push_back({.count = static_cast<uint32_t>(p.size()),
                               .estimate = estimate(p),
                               .first = static_cast<uint32_t>(out.segs.size()),
                               .level = static_cast<uint32_t>(i)});
          out.segs.insert(out.segs.end(), p.begin(), p.end());
        });
  }

  std::ranges::stable_sort(
      out.order,
      [](const WordList::Entry& x, const WordList::Entry& y)
      { return x.estimate < y.estimate; });
}

} // namespace sfs::nav::vehicle
