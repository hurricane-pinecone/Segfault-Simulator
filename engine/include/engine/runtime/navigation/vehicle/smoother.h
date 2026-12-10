#pragma once

#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <vector>

namespace sfs::nav::vehicle
{

/**
 * THE smoother of any search's way: from each pose, the farthest pose further
 * on that one continuous-curvature word reaches clear and no slower than the
 * way there, so no zig-zag of the search's motions is left. Its words are
 * checked by the one walk, carried on from the way's start, so a way out of a
 * touch keeps to the same rule as the search's.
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
