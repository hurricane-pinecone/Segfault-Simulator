#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/planState.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicle/vehicleSearch.h"
#include "obstacleHeuristic.h"
#include "searchScratch.h"
#include "shots.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <any>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

/**
 * The vehicle planner's two-tier search (planner.cpp's planNow()). Internal
 * to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/** How a plan's search, or one stretch of it, ended. */
enum class SearchEnd
{
  /** A way to its goal or target. */
  Found,
  /**
   * No way: sealed off in 2D, or every pose searched; for a bounded stretch,
   * its area searched to the end or to its own budget.
   */
  Exhausted,
  /** Out of the plan's budget cap, or cancelled. */
  Budget,
  /** No search of the request's name. */
  NoSearch,
};

/** How a plan's search goes by a turning guide (turningGuide.h). */
struct Guiding
{
  /**
   * The plan's rig turning as tight as it can, for a search that turns
   * gentler: one whose guide goes much further round than this rig's is given
   * up. Null for a search at full lock.
   */
  const RigCheck* lock = nullptr;
  /** A guide to search by from the start on; null for none. */
  std::shared_ptr<const TurningGuide> made;
  /** Whether it makes one where a bounded search finds no way. */
  bool make = true;
};

/**
 * A narrow passage the coarse route goes through, as RoutedSearch measures
 * it on the solids either side.
 */
struct NarrowPassage
{
  /** Its middle line's direction, the way the route goes through it. */
  glm::vec2 axis{1.0f, 0.0f};
  /**
   * Metres along the axis from `middle` back to where it stops being narrow,
   * at most 0: where the route goes in.
   */
  float in = 0.0f;
  /** The middle of the two sides' nearest points to each other. */
  glm::vec2 middle{0.0f};
  /**
   * Metres along the axis from `middle` on to where it stops being narrow,
   * at least 0.
   */
  float out = 0.0f;
};

/**
 * THE search of a plan, in two tiers, as every shipped planner runs hybrid A*
 * only where it's needed (Dolgov's Junior, Apollo's and Autoware's open-space
 * planners): the direct curve from the start to a goal (THE shot); else a
 * coarse route, the obstacle heuristic's 2D field descended from the start
 * and cut to its corners by line of sight, lined up through each narrow
 * passage it takes (a pose before it on the passage's middle line and one
 * past it, driven straight between), and, where the goal is in a passage
 * too narrow to turn round in, facing out, ended at a pose at its mouth the
 * goal is backed into from (one leg backing); then curves along it, to the goal
 * or the farthest corner a clear one reaches that pays no more for room than
 * the route's legs it stands for, and a hybrid A* only in a
 * bounded area round a stretch no curve gets past, from where the way so far
 * ends to a pose further along the route, within a budget of nodes of its
 * own (Tunables::areaBudget). An area exhausted, or out of its own budget,
 * is searched to the goals led by a turning guide, over the plan's bounds;
 * where there's no guide to be had it
 * grows to twice its reach, its budget scaled with its size; one that
 * searches to the goals opens to the plan's bounds instead, once, with all of
 * the plan's budget left; once a stretch's area would be the plan's bounds,
 * the whole trip is searched from the start, downsampled first on a long trip,
 * so a plan is Blocked only when that's proven. A goal test, with no goal
 * poses, is that whole-trip search.
 *
 * Every search of a plan grows into one scratch and reads one field, and
 * their nodes count against the request's budgets: its first budget, doubled
 * up to its cap, the way so far told each time it runs out.
 */
class RoutedSearch
{
public:
  /**
   * A plan's search, its scratch taken and the agent's kept field held when
   * no other plan holds it.
   * @param rig the plan's rig; kept by reference
   * @param guiding how it goes by a turning guide
   * @param partial called with the clear way so far each time the budget is
   *   doubled; may be empty; kept by reference
   * @param stats the plan's stats, its nodes, shots, areas, cells settled and
   *   route time added to; kept by reference
   */
  RoutedSearch(const RigCheck& rig,
               Guiding guiding,
               const std::function<void(const Way&)>& partial,
               PlanStats& stats);
  RoutedSearch(const RoutedSearch&) = delete;
  /** Gives the scratch back to its thread and lets the kept field go. */
  ~RoutedSearch();
  RoutedSearch& operator=(const RoutedSearch&) = delete;

  /**
   * The plan's bounds, which its field and its whole-trip search keep within:
   * the costmap's, and the start's and the goals' reach, the rig's length
   * round each, all grown by four turning radii.
   * @param rig the plan's rig
   * @return the bounds
   */
  static Rect boundsOf(const RigCheck& rig);

  /**
   * The guide it made for Guiding::lock, to search by at full lock.
   * @return the guide; null when it made none, or not from the plan's start
   */
  std::shared_ptr<const TurningGuide> lockGuide() const;

  /**
   * Searches the plan to its end.
   * @param found given the way when Found, its goal an index into the
   *   request's goals; the clear way so far out of budget
   * @param blockers given what hems it in when Exhausted
   * @return how it ended
   */
  SearchEnd run(Way& found, std::vector<Hit>& blockers);

private:
  /**
   * Metres along the route of the point on it nearest a point, between two
   * places along it.
   * @param p the point
   * @param from metres along the route the answer is at least
   * @param to metres along it the answer is at most
   * @return metres along the route
   */
  float alongRoute(glm::vec2 p, float from, float to) const;

  /**
   * Joins a searched stretch onto the way so far and carries the walk on to
   * its end.
   * @param piece the stretch, from where the way so far ends
   */
  void append(const Way& piece);

  /**
   * Joins a curve onto the way so far and carries the walk on to its end.
   * @param segs the curve
   * @param end the walk at its end, carried on from the way so far's
   */
  void appendCurve(const std::vector<Segment>& segs, const RigCheck::Walk& end);

  /**
   * From the back-in pose where the way so far ends, the one leg backing
   * into the route's goal (Shots::shootIn()), joined on when it's clear as
   * the rig stands: the plan's way ends there. When it isn't, the goal is
   * planned as any stretch of the route from there.
   * @param k the back-in pose's corner, where the way so far ends
   * @return true when it's backed into
   */
  bool backInto(std::size_t k);

  /**
   * The search's and the field's cells for a plan (Tunables::cell's rules):
   * the request's, or a quarter of a tight-turning rig's radius, never below
   * 0.1 m; twice both on a long trip's downsampled field and first
   * whole-trip search, the field's never so wide that a thin solid no longer
   * shuts it (ObstacleHeuristic::widestCell()).
   * @param rig the plan's rig
   * @param downsampled whether they're a long trip's downsampled ones
   * @param cell given the search's cell
   * @param heuristicCell given the field's
   */
  static void cellsOf(const RigCheck& rig,
                      bool downsampled,
                      float& cell,
                      float& heuristicCell);

  /**
   * How far a point is from the solids the costmap and the overlay hold, by
   * their distance fields: the costmap's lower bound, and the overlay's
   * distance up to `most`.
   * @param p the point
   * @param most metres past which the answer is only "at least this"
   * @return metres
   */
  float clearanceAt(glm::vec2 p, float most) const;

  /**
   * The search context of a search from where the way so far ends.
   * @param area its bounds
   * @param cell metres across its position bins
   * @param goals what it searches to
   * @param base the field's cost at its target, taken off it
   * @return the context
   */
  SearchContext contextOf(const Rect& area,
                          float cell,
                          std::span<const Goal> goals,
                          float base);

  /**
   * Counts the cells the field has settled since it was last set up into
   * the plan's stats.
   */
  void countSettled();

  /**
   * The curve from where the way so far ends to the farthest corner ahead a
   * clear one reaches that keeps its room (keepsRoom()), tried farthest
   * first, never past the next narrow passage's line-up pose nor the
   * route's back-in pose, joined on when one is; one to such a pose goes on
   * from it (driveOn()).
   * @return true when one is
   */
  bool curveToCorner();

  /**
   * The curve from where the way so far ends to a goal (THE shot,
   * uncapped), joined on when one is clear and, along the route, keeps its
   * room (keepsRoom()); along the route, only with no narrow passage nor
   * back-in pose ahead.
   * @param alongRoute whether the route is laid: tier 3's curve, held to
   *   the room the route keeps; tier 1's direct curve isn't
   * @return true when one is
   */
  bool curveToGoal(bool alongRoute);

  /**
   * From a line-up or back-in pose where the way so far ends, on from it:
   * straight through the passage (driveThrough()) or backing into the goal
   * (backInto()).
   * @param k the pose's corner, where the way so far ends
   * @return true when it's driven on
   */
  bool driveOn(std::size_t k);

  /**
   * From the pose a narrow passage is lined up at, the straight through it to
   * the pose past it, joined on when it's clear as the rig stands. When it
   * isn't, the passage is planned as any stretch of the route from there.
   * @param k the line-up pose's corner, where the way so far ends
   * @return true when it's driven through
   */
  bool driveThrough(std::size_t k);

  /**
   * Joins a searched stretch onto a way: its poses, the cost to each carried
   * on from the way's, the trailer's angles, its links and which of them are
   * curves.
   * @param way the way, from whose end the stretch starts
   * @param piece the stretch
   */
  static void extend(Way& way, const Way& piece);

  /**
   * Sets the field up over the plan's bounds toward its goals, for the route
   * and every search of the plan.
   * @param heuristicCell metres across a cell
   */
  void fieldAt(float heuristicCell);

  /**
   * Whether the plan has solids to keep clear of: the costmap's shapes or
   * standing agents.
   * @return true when it has any
   */
  bool hasSolids() const;

  /**
   * Whether a plan is a long trip: one whose start is further than
   * Tunables::longTrip from every goal.
   * @param q the plan
   * @return true for a long trip; never for a goal region
   */
  static bool isLongTrip(const PlanRequest& q);

  /**
   * Whether a curve from where the way so far ends keeps its room: it pays
   * no more for room (RigCheck::Walk::room) than the route's legs it stands
   * for, a field cell's worth of contact let off, as the corners' line of
   * sight lets a cell's worth off (Theta*'s test, made with the curve and
   * priced as the search prices a pose).
   * @param end the walk at the curve's end, carried on from the way so far's
   * @param legs the room the route's legs pay for from where the way so far
   *   ends to the curve's corner
   * @return true when it does
   */
  bool keepsRoom(const RigCheck::Walk& end, float legs) const;

  /**
   * Lays the room each corner of the route has been paid for by its legs
   * from the start (RouteCorner::room).
   */
  void layRoom();

  /**
   * Ends the route for backing into its goal, as a driver backs down a lane
   * too narrow to turn in: where the costmap finds the route narrow from
   * the goal back, short of the start, the passage is measured on the solids
   * either side (passageAt()) at under the rig's turn-round width
   * (turnRoundWidth()); where the goal is in it facing out and it's a dead
   * end (the rig backing on from the goal touches before it's past the
   * narrow part), the route's corners from its mouth on are replaced by the
   * back-in pose: on its middle line
   * facing out, its tail the rig's length short of where it gets narrow, so
   * the whole rig is in line before it backs in. Only when the pose stands
   * clear, the field reaches it and one leg backing from it into the goal is
   * clear; only for a rig that may back untowed, to a goal not asked to be
   * come to forward.
   */
  void lineBackIn();

  /**
   * The poses a narrow passage is lined up at and left by: on its middle
   * line facing through, the rig's nose its length short of the passage, so
   * the whole rig, its trailer too, is in line going in, and its tail past
   * the far end.
   * @param passage the passage
   * @param lineUp given the pose it lines up at
   * @param exit given the pose past the passage
   * @return true when both stand clear, the field reaches them and the
   *   straight between is clear with the rig in line
   */
  bool linedUpAt(const NarrowPassage& passage, Pose2& lineUp, Pose2& exit);

  /**
   * Lines the route up through every narrow passage it goes through before
   * its back-in pose, if it has one, as a driver lines a rig up for a narrow
   * gate: where the costmap finds the route narrow, the passage is measured
   * on the solids either side (passageAt()), and the route's corners over it
   * are replaced by the pose it lines up at and the pose past it
   * (linedUpAt()).
   */
  void linePassages();

  /**
   * Makes the guide from where the way so far ends to the goals, once a plan:
   * m_guide, null when it doesn't get there. A gentler search than the rig's
   * lock (Guiding::lock) is given up, m_tooWide, where only the lock's gets
   * there, or gets there much cheaper.
   */
  void makeGuide();

  /**
   * The first of the route's line-up poses (RouteCorner::through) or its
   * back-in pose (RouteCorner::backIn) at or after the next corner.
   * @return its index; the route's size for none
   */
  std::size_t nextThrough() const;

  /**
   * The narrow passage the route goes through over a stretch, if any: where
   * along the stretch two solids stand either side of it nearest, those two
   * solids' nearest points to each other (alternating projections), so it's
   * as wide as they are apart, its middle line through their middle across
   * that, and as long as it stays narrow along it. The rig must fit it
   * straight.
   * @param run the route's points over the stretch, in the order driven
   * @param along the route's direction over it
   * @param narrow metres across under which a passage is narrow
   * @param reach metres round the stretch its sides are looked for
   * @param march metres along its middle line either way it's measured to
   *   at most
   * @param passage given the passage
   * @return true when there's one there the rig fits
   */
  bool passageAt(std::span<const glm::vec2> run,
                 glm::vec2 along,
                 float narrow,
                 float reach,
                 float march,
                 NarrowPassage& passage);

  /**
   * The pose a bounded search rejoins the route at: the first along it from
   * `past` metres on that the rig, its trailer in line, can stand at and the
   * field reaches, heading along the route's leg there, at least `reach`
   * past the corner the leg starts at, so the rig has room to turn onto it,
   * and `reach` before the route's end.
   * @param past metres along the route
   * @param reach metres past its leg's first corner, and before the route's
   *   end, it keeps
   * @param s given the metres along the route it's at
   * @return true when one is found, in m_rejoin
   */
  bool rejoinAt(float past, float reach, float& s);

  /**
   * The room a straight leg pays for: metres times the rig's inflation at
   * poses along it, a cell apart, each facing along it, its trailer straight
   * behind.
   * @param a where it starts
   * @param b where it ends
   * @return metres times the inflation
   */
  float roomBetween(glm::vec2 a, glm::vec2 b) const;

  /**
   * Runs one search to its end: within its own budget of nodes, and the
   * plan's, which is doubled up to its cap each time it runs out, the way so
   * far told each time. Out of the plan's budget, its clear way so far is
   * joined onto the way so far.
   * @param context where it looks, from where and to what
   * @param ownBudget the most nodes it may grow on its own
   * @param piece given the way when found
   * @param blockers given what hems it in when exhausted
   * @return how it ended; Exhausted also when its own budget is spent
   */
  SearchEnd search(const SearchContext& context,
                   uint64_t ownBudget,
                   Way& piece,
                   std::vector<Hit>& blockers);

  /**
   * The bounded search from where the way so far ends, round the route's
   * stretch from the next corner on, its reach `spans` rig spans: to the
   * pose it rejoins the route at, or to the goals when the route ends first,
   * or to the next narrow passage's line-up pose or the back-in pose when
   * it would rejoin past it, going on from there (driveOn()). Where its first
   * area wasn't enough it searches to the goals by a guide (searchGuided()),
   * when one can be made. Once it's grown
   * to hold every goal, it searches to the goals. A search to the goals its
   * first area wasn't enough for is over the plan's bounds, once, within the
   * plan's budget only: `whole` then, as there's nothing larger to try.
   * Else its own budget is Tunables::areaBudget times how many times larger
   * than the stretch's first area it is. When its area would be the plan's
   * bounds, the whole trip is searched.
   * @param spans the area's reach in rig spans
   * @param firstArea the square metres of the stretch's first area; 0 until
   *   it is searched, then given it
   * @param whole given whether the whole trip was searched
   * @param blockers given what hems it in when exhausted
   * @return how it ended; Exhausted also when out of its own budget
   */
  SearchEnd searchArea(float spans,
                       float& firstArea,
                       bool& whole,
                       std::vector<Hit>& blockers);

  /**
   * Searches from where the way so far ends to the goals over the plan's
   * bounds, led by the guide, within a budget of its own.
   * @param blockers given what hems it in when exhausted
   * @return how it ended; Exhausted also when out of its own budget
   */
  SearchEnd searchGuided(std::vector<Hit>& blockers);

  /**
   * The tiers, run() without the field's cells counted.
   * @param found given the way (run())
   * @param blockers given what hems it in (run())
   * @return how it ended
   */
  SearchEnd searchTiers(Way& found, std::vector<Hit>& blockers);

  /**
   * The whole trip searched from the plan's start within its bounds, the
   * last fallback: downsampled first on a long trip, at the fine cells again
   * only when that's exhausted. The way so far is dropped for it.
   * @param blockers given what hems it in when exhausted
   * @return how it ended
   */
  SearchEnd searchWhole(std::vector<Hit>& blockers);

  /**
   * The narrowest a passage can be for a rig to turn round in, however often
   * it shunts: the most its boxes span across any heading, the distance
   * between their two corners furthest apart.
   * @param rig the rig
   * @return metres
   */
  static float turnRoundWidth(const RigCheck& rig);

  /** Where the way so far ends. */
  Pose2 m_at;
  /** The plan's bounds. */
  Rect m_bounds;
  /** The plan's budget of nodes now: its first, doubled up to its cap. */
  uint32_t m_budget = 0;
  /** The bounded searches' position cells. */
  float m_cell = 0.5f;
  /** The plan's field: the agent's kept one, or the thread's. */
  ObstacleHeuristic* m_field = nullptr;
  /** Whether the field has been set up for the plan. */
  bool m_fieldUp = false;
  /** The turning guide the plan is searched by; null for none. */
  std::shared_ptr<const TurningGuide> m_guide;
  /** Whether making a guide has been tried. */
  bool m_guideTried = false;
  /** How it goes by a turning guide. */
  Guiding m_guiding;
  /** The field's cells. */
  float m_heuristicCell = 0.5f;
  /** Held while the plan uses the agent's kept field. */
  std::unique_lock<std::mutex> m_keepLock;
  /** The searches' own kept data (SearchContext::kept). */
  std::any m_kept;
  /**
   * Per goal and gear, whether the straight in from its lined-up pose is
   * clear (Shots::shoot()).
   */
  std::vector<int8_t> m_linedIn;
  /** The guide made for Guiding::lock. */
  std::shared_ptr<const TurningGuide> m_lockGuide;
  /** Whether the plan is a long trip. */
  bool m_longTrip = false;
  /** The next corner of the route ahead of where the way so far ends. */
  std::size_t m_next = 1;
  /** Called with the clear way so far each time the budget is doubled. */
  const std::function<void(const Way&)>& m_partial;
  /** The nodes the plan's earlier searches grew. */
  uint32_t m_nodesBefore = 0;
  /** The pose a bounded search rejoins the route at. */
  Goal m_rejoin;
  /** The plan's rig. */
  const RigCheck& m_rig;
  /**
   * The goal the route runs to, an index into the request's goals; -1 until
   * it's routed.
   */
  int m_routed = -1;
  /** The plan's scratch, which every search grows into. */
  SearchScratch& m_scratch;
  /** Shots walked by the searches done. */
  uint32_t m_searchShots = 0;
  /** The cells the field had settled when it was last set up. */
  uint32_t m_settledBefore = 0;
  /** THE shots of the tiers' curves. */
  Shots m_shots;
  /** Nodes grown by the searches done. */
  uint32_t m_spent = 0;
  /** The walk at the plan's start. */
  RigCheck::Walk m_start;
  /** The plan's stats. */
  PlanStats& m_stats;
  /** Whether turning this gently goes too far round (makeGuide()). */
  bool m_tooWide = false;
  /** The walk where the way so far ends. */
  RigCheck::Walk m_walk;
  /** The way so far. */
  Way m_way;
};

} // namespace sfs::nav::vehicle
