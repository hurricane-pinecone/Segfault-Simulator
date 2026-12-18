#pragma once

#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <vector>

namespace sfs::nav::vehicle
{

/**
 * THE smoother of any search's way, Dolgov et al.'s shortcutting: from each
 * pose, the farthest pose further on (each of the next few, and the halvings
 * of the way beyond) that one continuous-curvature word at any steering
 * level reaches clear and no slower than the way there, so no zig-zag of the
 * search's motions, nor a needless turn at full lock, is left. Its words are
 * checked by the one walk, carried on from the way's start, so a way out of a
 * touch keeps to the same rule as the search's; towing, a shortcut that
 * leaves the trailer at another angle is taken only where the rest of the way
 * is still clear from it. Then the gradient pass (Dolgov et al.'s smoother,
 * in curvature): each stretch in one gear has its steering moved down the
 * gradient of its smoothness, its gentleness and the room's price along it,
 * its ends and cusps held, and the bent way is taken only when the one walk
 * finds it clear, it comes to the goal as asked and it's no dearer.
 * @param motions the rig's motions, as the search used them
 * @param way the search's way: its poses, the trailer's angles, the time to
 *   each and the links between them
 * @param goal the goal, whose gear and trailer's angle the last word must
 *   arrive in; null when they don't matter
 * @return the smoothed way's segments
 */
std::vector<Segment>
smooth(const Motions& motions, const Way& way, const Goal* goal);

} // namespace sfs::nav::vehicle
