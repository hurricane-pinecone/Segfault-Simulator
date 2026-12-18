#include "engine/core/util/stopwatch.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "freeSpaceTable.h"
#include "heuristic.h"
#include "hybridAStar.h"
#include "searchScratch.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Words tried from a node to each goal, and to each lined-up pose. */
constexpr int GOAL_TRIES = 3;
/** Metres between the poses plausible() looks at. */
constexpr float PLAUSIBLE_STEP = 0.5f;
/** Turning radii out from a goal it lines up to come straight in. */
constexpr float LINE_UP_RADII = 2.0f;

} // namespace

void HybridAStar::offer(uint32_t from, std::span<const Segment> word, int gi)
{
  m_found = static_cast<int32_t>(from);
  m_scratch.shot.assign(word.begin(), word.end());
  m_goal = gi;
}

bool HybridAStar::plausible(Pose2 from, std::span<const Segment> word) const
{
  Pose2 at = from;

  for (const Segment& seg : word)
  {
    if (seg.length <= 0.0f)
      continue;

    if (!m_rig.steps(at,
                     seg,
                     PLAUSIBLE_STEP,
                     [&](const Motions::Step& s)
                     {
                       at = s.at;
                       return !m_scratch.heur.blocked(at.position);
                     }))
      return false;
  }

  return true;
}

bool HybridAStar::shotWalk(const SearchNode& n,
                           std::span<const Segment> word,
                           const Goal& g,
                           float cheapest,
                           Motions::Walk& w) const
{
  const float checkStep = m_request.tunables.checkStep;

  // Towing, a word is walked unchecked first: most come in with the trailer
  // at an angle the goal doesn't take, which is found with no collision
  // check, and a walk priced unchecked is never dearer than checked.
  if (m_towing)
  {
    Motions::Walk dry = walkFrom(n);

    if (!m_rig.walk(n.pose, word, checkStep, false, dry) ||
        !arrives(dry.end, g.pose) || !g.hitchOk(dry.hitch) ||
        dry.cost >= cheapest)
      return false;
  }

  w = walkFrom(n);
  return m_rig.walk(n.pose, word, checkStep, true, w) &&
         arrives(w.end, g.pose) && g.hitchOk(w.hitch) && w.cost < cheapest;
}

void HybridAStar::spare(uint32_t from,
                        std::span<const Segment> word,
                        int gi,
                        float cost)
{
  if (cost >= m_spareCost)
    return;

  m_spareCost = cost;
  m_spareFrom = static_cast<int32_t>(from);
  m_spareGoal = gi;
  m_scratch.spare.assign(word.begin(), word.end());
}

bool HybridAStar::takeSpare()
{
  if (m_spareFrom < 0)
    return false;

  m_found = m_spareFrom;
  m_goal = m_spareGoal;
  m_scratch.shot = m_scratch.spare;
  return true;
}

bool HybridAStar::tryShots(uint32_t from)
{
  const StopwatchScope prof(profTimes().shot);
  const SearchNode n = m_scratch.nodes[from];

  if (!m_scratch.shotFrom.insert(binOf(n)))
    return false;

  const float checkStep = m_request.tunables.checkStep;

  for (std::size_t gi = 0; gi < m_request.goals.size(); ++gi)
  {
    const Goal& g = m_request.goals[gi];
    int tried = 0;
    // Words with cusps are laid only close to the goal: further off the
    // search turns round on its own, and they're most of the words' cost.
    const bool close = glm::length(g.pose.position - n.pose.position) <
                       NEAR_GOAL_RADII * m_rig.minRadius;
    Motions::WordList& words = m_scratch.wordLists[0];
    m_rig.wordsInto(n.pose, g.pose, close, words);
    // The search's bound: before its heuristic is built, the quickest word
    // as though nothing were in the way stands for it.
    const float quickest =
        words.size() > 0 ? m_rig.floor * m_rig.estimate(words.at(0)) : 0.0f;
    const float bound =
        std::max(n.h, std::max(m_request.tunables.epsilon, 1.0f) * quickest);
    // Of the quickest few words that come in clear, the one priced cheapest,
    // its room off solids counted as the search counts it.
    float cheapest = INF;

    for (std::size_t wi = 0; wi < words.size(); ++wi)
    {
      const std::span<const Segment> word = words.at(wi);

      // A goal to be come to in one gear takes only words ending in it.
      if (!arrivesAsAsked(g, word, m_rig.length))
        continue;

      if (tried++ >= GOAL_TRIES)
        break;

      if (!plausible(n.pose, word))
        continue;

      ++m_shots;
      Motions::Walk w;

      if (!shotWalk(n, word, g, cheapest, w))
        continue;

      if (w.cost > bound)
      {
        spare(from, word, static_cast<int>(gi), n.g + w.cost);
        continue;
      }

      cheapest = w.cost;
      offer(from, word, static_cast<int>(gi));
    }

    if (cheapest < INF)
      return true;

    // Its approach, as a driver parks in a bay: a goal hemmed in, in a garage
    // or a gap, is reached straight in, the way it faces or backing in, from
    // its lined-up pose a turn or two out in the open: a shot there and the
    // straight on, both walked as any.
    if (!close)
      continue;

    const glm::vec2 f = math::directionOf(g.pose.heading);
    // Asked to come to it in a gear, the straight in is at least the rig's
    // length, the whole rig coming in that way.
    const float out =
        g.arriveGear != 0
            ? std::max(LINE_UP_RADII * m_rig.minRadius, m_rig.length)
            : LINE_UP_RADII * m_rig.minRadius;

    for (const int gear : {1, -1})
    {
      if (!m_rig.mayDrive(gear) || (g.arriveGear != 0 && gear != g.arriveGear))
        continue;

      // It lines up behind the goal to drive in forward, ahead of it to back
      // in.
      const Pose2 lined{g.pose.position - f * (out * static_cast<float>(gear)),
                        g.pose.heading};
      const Segment in{gear, out, 0.0f, 0.0f};

      // The straight in is the same from every pose shot from: walked once.
      int8_t& inClear = m_linedIn[2 * gi + (gear > 0 ? 0 : 1)];

      if (inClear == 0)
      {
        Motions::Walk last;
        last.gear = gear;
        const bool clear = m_rig.walk(lined,
                                      std::span<const Segment>(&in, 1),
                                      checkStep,
                                      true,
                                      last) &&
                           arrives(last.end, g.pose);
        inClear = clear ? 1 : -1;
      }

      if (inClear < 0)
        continue;

      int triedIn = 0;
      Motions::WordList& inWords = m_scratch.wordLists[1];
      m_rig.wordsInto(n.pose, lined, true, inWords);
      float cheapestIn = INF;

      for (std::size_t wi = 0; wi < inWords.size(); ++wi)
      {
        const std::span<const Segment> word = inWords.at(wi);

        if (triedIn++ >= GOAL_TRIES)
          break;

        if (!plausible(n.pose, word))
          continue;

        ++m_shots;
        std::vector<Segment>& whole = m_scratch.whole;
        whole.assign(word.begin(), word.end());
        whole.push_back(in);
        Motions::Walk w;

        if (!arrivesAsAsked(g, whole, m_rig.length) ||
            !shotWalk(n, whole, g, cheapestIn, w))
          continue;

        if (w.cost > bound)
        {
          spare(from, whole, static_cast<int>(gi), n.g + w.cost);
          continue;
        }

        cheapestIn = w.cost;
        offer(from, whole, static_cast<int>(gi));
      }

      if (cheapestIn < INF)
        return true;
    }
  }

  return false;
}

} // namespace sfs::nav::vehicle
