#pragma once

#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"

#include <vector>

namespace sfs::nav::vehicle
{

/**
 * A search's way as it searched it: its links one after another, each
 * segment as the search walked it, so THE check walks it in the same steps.
 * @param way the way
 * @return its segments
 */
std::vector<Segment> asSearched(const Way& way);

/**
 * THE smoother of any search's way, making it curvature-continuous within
 * each gear, as the follower drives it exactly. The steering's curves
 * (Way::curves) already are: a way made only of them is handed back as it
 * is, and so is each stretch in one gear made only of them, unless a stretch
 * bent before it ended a little off where the search left it, when it's
 * settled back onto its own end. The rest's arcs
 * and straights are merged where they run on alike, then each stretch in one
 * gear the search built some of is fitted as a clothoid spline by the
 * gradient pass (Dolgov et al.'s smoother, in curvature: knots a metre apart
 * and never fewer than eight spaces, linear between, moved down the gradient
 * of the steering's smoothness, its gentleness, the bending energy that
 * relaxes a bend wherever the stretch's end allows, and the inflation cost
 * along it, each step closed onto the stretch's end pose by Gauss-Newton
 * bounded at full lock, and settled by alternating that closing with easing
 * the steering back within the wheel's rate). Where the vehicle stands at a
 * stretch's end, at a cusp or setting off from a stand, the wheel may turn
 * standing, so the curvature there is free. A fit is taken only when THE
 * check finds it clear, it ends where the stretch does, its curvature and its
 * rate stay within the rig's, and its search cost is no higher than the
 * stretch's as searched with a stand at each of its curvature jumps. Where it
 * isn't, the stretch's joints get clothoid transitions at the wheel's rate at
 * turnSpeed (Fraichard and Scheuer), settled onto its end and checked the
 * same way; where those touch too, the stretch is split in the middle of a
 * straight and each part smoothed on its own, so one tight place doesn't
 * leave a long way unsmoothed. A part with no straight to split on is kept as
 * searched and the speed profile stands the vehicle to turn its wheel at the
 * joints. A way
 * whose merged stretch
 * touches where the search's own steps were clear, that is still getting out
 * of a touch, or that then fails to come to the goal as it asks is handed
 * back as searched (asSearched()).
 * @param rig the rig, as the search checked it
 * @param way the search's way: its poses, the trailer's angles, the cost to
 *   each and the links between them
 * @param goal the goal, whose gear and trailer's angle the way must arrive
 *   in; null when they don't matter
 * @return the smoothed way's segments
 */
std::vector<Segment>
smooth(const RigCheck& rig, const Way& way, const Goal* goal);

} // namespace sfs::nav::vehicle
