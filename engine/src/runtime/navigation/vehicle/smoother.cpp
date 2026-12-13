#include "engine/runtime/navigation/vehicle/smoother.h"

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

std::vector<Segment> smooth(const Motions& rig, const Way& c, const Goal* goal)
{
  std::vector<Segment> out;
  const std::size_t n = c.poses.size();

  if (n < 2)
    return out;

  std::size_t cur = 0;
  Motions::Walk state;
  state.hitch = c.hitch[0];
  state.escape = rig.standsClear(c.poses[0], c.hitch[0]) ? 0.0f : ESCAPE_REACH;
  std::vector<std::size_t> tries;
  Motions::WordList words;

  while (cur + 1 < n)
  {
    bool took = false;
    tries.clear();

    for (std::size_t span = n - 1 - cur; span >= 2; span /= 2)
      tries.push_back(cur + span);

    for (const std::size_t j : tries)
    {
      const float chain = c.g[j] - c.g[cur];
      int tried = 0;
      rig.wordsInto(c.poses[cur], c.poses[j], true, 10, words);

      for (std::size_t wi = 0; wi < words.size(); ++wi)
      {
        const std::span<const Segment> word = words.at(wi);

        if (rig.estimate(word) > chain + 1e-3f || tried++ >= 3)
          break;

        Motions::Walk w = state;
        w.cost = 0.0f;

        if (!rig.walk(c.poses[cur], word, rig.q.tunables.checkStep, true, w) ||
            w.cost > chain + 1e-3f || !arrives(w.end, c.poses[j]))
          continue;

        // Towing, the trailer must come to pose j as the search had it, or
        // the way on from there isn't the way the search checked.
        if (rig.q.vehicle.trailer && j < n - 1 &&
            std::abs(math::wrapAngle(w.hitch - c.hitch[j])) > 0.05f)
          continue;

        // The goal must be come to in the gear it asks for, which is the
        // last word's last gear.
        if (j == n - 1 && goal && !arrivesAsAsked(*goal, word, rig.length))
          continue;

        if (j == n - 1 && goal && goal->hitch &&
            std::abs(math::wrapAngle(w.hitch - *goal->hitch)) >
                goal->hitchTolerance)
          continue;

        out.insert(out.end(), word.begin(), word.end());
        state = w;
        cur = j;
        took = true;
        break;
      }

      if (took)
        break;
    }

    if (took)
      continue;

    // With no shortcut, the way goes on as searched, one link on.
    const std::vector<Segment>& link = c.links[cur];
    Motions::Walk w = state;

    if (!rig.walk(c.poses[cur], link, rig.q.tunables.checkStep, true, w))
    {
      // The search's own link from its own state is clear, unless a shortcut
      // taken before left less reach to get out of a touch than the search
      // had there. Then the way is taken as searched, unsmoothed.
      out.clear();

      for (const auto& l : c.links)
        out.insert(out.end(), l.begin(), l.end());

      return out;
    }

    out.insert(out.end(), link.begin(), link.end());
    state = w;
    ++cur;
  }

  return out;
}

} // namespace sfs::nav::vehicle
