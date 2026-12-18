#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

namespace sfs::nav::vehicle
{

/** Seconds of a way that can't be driven, and the heuristic's "no way". */
constexpr float INF = std::numeric_limits<float>::infinity();

/**
 * The least m/s a way is ever priced at, so a vehicle authored with no speed
 * still has a finite time.
 */
constexpr float LEAST_SPEED = 0.1f;

/** Metres a word may end off where it was aimed and still arrive. */
constexpr float ARRIVES_METRES = 0.01f;

/** Radians a word may end off the heading it was aimed at and still arrive. */
constexpr float ARRIVES_RADIANS = 0.005f;

/**
 * Whether a word really got where it was aimed: a degenerate one may not, and
 * is dropped.
 * @param end where the word ends
 * @param target where it was aimed
 * @return true within ARRIVES_METRES and ARRIVES_RADIANS
 */
inline bool arrives(Pose2 end, Pose2 target)
{
  return glm::length(end.position - target.position) < ARRIVES_METRES &&
         std::abs(math::wrapAngle(end.heading - target.heading)) <
             ARRIVES_RADIANS;
}

/**
 * The speed a vehicle takes a bend of some curvature at, forward.
 * @param v the vehicle
 * @param k the bend's curvature, 1/m
 * @return m/s
 */
inline float bendSpeed(const VehicleModel& v, float k)
{
  return v.speedAt(1, std::max(k, 1e-6f), 0.0f);
}

/**
 * The vehicle in the mode it's driven in, its probes, and the one walk along
 * segments that checks and prices them: the search's, the smoother's and the
 * final check's alike. A Motions serves one thread.
 */
class Motions
{
public:
  /**
   * One step of a segment as walk() drives it: where it ends, the curvature
   * over it, its length, the seconds it takes on ground of factor 1, and
   * which of the segment's equal steps it is, for THE trailer along it
   * (TrailerAlong::to()).
   */
  struct Step
  {
    /** Where the step ends. */
    Pose2 at;
    /** Metres of the step. */
    float ds = 0.0f;
    /** Seconds the step takes on ground of factor 1. */
    float dt = 0.0f;
    /** The curvature over the step, its middle's. */
    float km = 0.0f;
    /** Which step it is, from 1. */
    int part = 1;
    /** How many equal steps the segment is driven in. */
    int parts = 1;
  };

  /** A walk along segments, carried on from one call to the next. */
  struct Walk
  {
    /**
     * Which of `startIn` a step getting out of a touch has been clear of,
     * bit i for the i-th: those are let off no more (escapeStep()).
     */
    uint64_t cleared = 0;
    /** Seconds so far. */
    float cost = 0.0f;
    /** Where it ended, or where it failed. */
    Pose2 end;
    /**
     * Metres left to get out of a touch it starts in, by escapeStep()'s rule
     * meanwhile: 0 once a step is clear of every shape it started against, or
     * for a walk that starts clear.
     */
    float escape = 0.0f;
    /** The last gear driven, 0 before the first. */
    int gear = 0;
    /** What it touched, when that was asked for. */
    std::optional<Space::Hit> hit;
    /** The trailer's angle on its hitch. */
    float hitch = 0.0f;
    /**
     * The solids its touches with are let off: what the end of a way is meant
     * to meet (touchesAlong()), never anything else.
     */
    std::span<const uint64_t> ignore;
    /**
     * False for a check alone, whose price is unused: the room isn't
     * measured.
     */
    bool priceRoom = true;
    /** Where the stretch priceSteps() hasn't read the room for yet starts. */
    Pose2 roomFrom;
    /** The trailer's angle on its hitch where that stretch starts. */
    float roomFromHitch = 0.0f;
    /** That stretch's seconds, priced by the ground alone. */
    float roomHeld = 0.0f;
    /** That stretch's metres. */
    float roomRun = 0.0f;
    /**
     * m/s it goes at the end of the steps so far, as the speed profile changes
     * speed: changing from it costs time (priceSteps()).
     */
    float speed = 0.0f;
    /**
     * The shapes the way stood touching where it started getting out of a
     * touch, and how deep it stood in each (letOffAt()), shared and never
     * changed. The first walk that checks while escaping lays them, unless
     * they're given, and every walk carried on from it keeps them, as the
     * final check and the smoother carry a walk on. A walk begun from a pose
     * along the way, as each node of the search is, is given the way's own,
     * with the node's `cleared` and `escape`, so the search judges each step
     * exactly as the final check does.
     */
    std::shared_ptr<const std::vector<Space::Overlap>> startIn;
  };

  /** What a step getting out of a touch came to (escapeStep()). */
  enum class Escape
  {
    /** It touched a shape it isn't let off, or got deeper into one it is. */
    Touched,
    /** It's within the rule and still touches shapes it started against. */
    Within,
    /** It's clear of every shape it started against: the way out is over. */
    Out,
  };

  /**
   * Words laid out flat, with no allocation per word once its buffers have
   * grown: word i is at(i), cheapest first.
   */
  struct WordList
  {
    /** A word: its rough time and where its segments are. */
    struct Entry
    {
      /** Its segments' count. */
      uint32_t count = 0;
      /** Its rough time, estimate()'s. */
      float estimate = 0.0f;
      /** Its first segment's index in segs. */
      uint32_t first = 0;
    };

    /**
     * A word.
     * @param i its place, cheapest first
     * @return its segments
     */
    inline std::span<const Segment> at(std::size_t i) const
    {
      return {segs.data() + order[i].first, order[i].count};
    }

    /**
     * How many words there are.
     * @return the count
     */
    inline std::size_t size() const { return order.size(); }

    /** The words, cheapest first. */
    std::vector<Entry> order;
    /** Every word's segments, one after another. */
    std::vector<Segment> segs;
  };

  /**
   * Sets the vehicle up in the mode the request drives it in.
   * @param request the plan: its vehicle, mode, space and costs, kept by
   * reference
   * @param search whether the steering levels a search lays its motions with
   * are made too, milliseconds when a vehicle's numbers are new; a check
   * (touches(), touchesAlong(), priceOf(): walk() only) needs none
   */
  explicit Motions(const PlanRequest& request, bool search = true);

  Motions(const Motions&) = delete;

  /** Gives its walks' scratch back to its thread, for the next Motions. */
  ~Motions();

  Motions& operator=(const Motions&) = delete;

  /**
   * Whether the rig, moving from one pose to the next, touches nothing but
   * `ignore`: one look covering the motion, else finer looks between.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @param ignore the solids let off
   * @param depth how many times it's been halved already
   * @return true when it touches nothing else
   */
  bool clearBetween(Pose2 a,
                    Pose2 b,
                    float ha,
                    float hb,
                    float k,
                    std::span<const uint64_t> ignore = {},
                    int depth = 0) const;

  /**
   * Whether the samples i0..i1 of a stretch touch nothing but `ignore`: one
   * look covering them all, the usual answer on open ground, else in halves.
   * @param p the stretch's poses
   * @param h the trailer's angle at each
   * @param kmax the stretch's largest curvature
   * @param ds metres between the poses
   * @param i0 the first pose looked over
   * @param i1 the last
   * @param ignore the solids let off
   * @return true when they touch nothing else
   */
  bool clearRange(const std::vector<Pose2>& p,
                  const std::vector<float>& h,
                  float kmax,
                  float ds,
                  std::size_t i0,
                  std::size_t i1,
                  std::span<const uint64_t> ignore = {}) const;

  /**
   * THE rule for a step taken getting out of a touch, the textbook one for
   * getting out of contact: the step may touch only the shapes the way stood
   * touching where it started, and where it ends it may stand no deeper in
   * any of them than it stood there, give or take a millimetre of rounding.
   * The bound is the start's depth, never the last step's, so a way can't
   * creep in a little at a time. Each solid's shapes are judged one by one, so
   * a fence's rail round the corner isn't let off for standing against
   * another rail of it. A shape a step's look over its motion is clear of is
   * let off no more. Depth is the ground-plane depth every Space measures
   * alike (Space::overlaps()), judged at the step's end, so the steps are
   * short: walk() takes the final check's spacing while it escapes. walk()
   * steps by this rule, and so may a game's own check of a way it laid, step
   * by step from letOffAt().
   * @param a where the step starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the step's largest curvature
   * @param ignore the solids left out altogether, as a way's end is let off
   *   what it's meant to meet
   * @param startIn the shapes the way stood touching where it started and how
   *   deep, from letOffAt(); only the first 64 are let off
   * @param cleared which of `startIn` are let off no more, bit i for the
   *   i-th, 0 at the start; updated by the step
   * @param touched where what it touched against the rule is named, when
   *   it's asked for
   * @return Touched when it breaks the rule, Within when it keeps to it and
   *   still touches shapes it started against, Out once it's clear of them all
   */
  Escape escapeStep(Pose2 a,
                    Pose2 b,
                    float ha,
                    float hb,
                    float k,
                    std::span<const uint64_t> ignore,
                    std::span<const Space::Overlap> startIn,
                    uint64_t& cleared,
                    std::optional<Space::Hit>* touched = nullptr) const;

  /**
   * A rough time for a word, no ground sampled, for sorting candidates: each
   * segment at the speed its middle allows, priced in the gear it's driven in
   * (gearCost()), and each cusp VehicleModel::cuspSeconds() and its
   * VehicleModel::cuspPenalty, on the cheapest ground.
   * @param segs the word
   * @return seconds
   */
  float estimate(std::span<const Segment> segs) const;

  /**
   * startWalk() set up for a finished way's final exact check: its price
   * unused, so the room isn't measured.
   * @param from where the way starts
   * @param hitch its trailer's angle there
   * @return the walk
   */
  Walk finalCheck(Pose2 from, float hitch) const;

  /**
   * Whether prepared shapes at a pose touch nothing but `ignore`.
   * @param prepared the shapes, from probe()
   * @param at the pose
   * @param ignore the solids let off
   * @return true when they touch nothing else
   */
  inline bool
  fitsAt(const void* prepared, Pose2 at, std::span<const uint64_t> ignore) const
  {
    return ignore.empty() ? space.fits(prepared, at)
                          : !space.hitExcept(prepared, at, ignore);
  }

  /**
   * Whether the rig may change direction with its trailer at an angle: only
   * within the limit of the gear it changes to, as a driver never backs a
   * trailer that stands past its reversing limit. Only a way's start may
   * stand past its limit, and the way then only brings it back towards it
   * (hitchKept()). Always true without a trailer or a change of gear.
   * @param from the gear before; 0 at a way's start
   * @param to the gear after
   * @param hitch the trailer's angle where it changes
   * @return true when it may
   */
  inline bool gearChangeKept(int from, int to, float hitch) const
  {
    if (!request.vehicle.trailer || from == 0 || from == to)
      return true;

    return std::abs(hitch) <= hitchLimit(to);
  }

  /**
   * What a second driven in a gear is priced at, VehicleModel::gearCost().
   * @param gear 1 forward, -1 backing
   * @return the factor
   */
  inline float gearCost(int gear) const
  {
    return request.vehicle.gearCost(gear);
  }

  /**
   * THE price of the ground under the rig standing at a pose, Nav2's
   * footprint cost: the cost layer's factor() there times its cells' factor
   * where the reference point is, and infinite where any of the rig's ground
   * samples (groundSamples(): its boxes', its reference point and, given its
   * trailer's angle, its trailer's) is over a cell the layer bars. A
   * footprint that starts over barred cells gets off them by the escape rule
   * (CostCells::escape), from where the way starts (`wayFrom`); an
   * overhanging box (PlanRequest::overhangs) over them pays
   * CostCells::overhang. Counted and timed into this thread's CheckStats,
   * one call in 8, for diagnostics.
   * @param pose where the reference point stands
   * @param hitch the trailer's angle there; none to judge the rig without
   * its trailer
   * @return the factor on time; 1 with no cost layer, infinite where barred
   */
  float groundAt(Pose2 pose, std::optional<float> hitch) const;

  /**
   * Lower bounds of groundAt() over a raster's cells, for the 2D heuristic:
   * the cost layer's raster() of its factor() times the least of its cells
   * each raster cell overlaps, so infinity only where every one is barred,
   * but within the escape rule's reach of where the way starts.
   * @param origin the raster's lowest corner
   * @param cell a cell's size in metres
   * @param width cells across
   * @param height cells up
   * @param out the bounds, row by row, resized to fit
   */
  void groundBounds(glm::vec2 origin,
                    float cell,
                    int width,
                    int height,
                    std::vector<float>& out) const;

  /**
   * A trailer's angle on its hitch after a step; the same without a trailer.
   * @param hitch its angle before
   * @param signedDs metres along, less than 0 backing
   * @param km the step's curvature
   * @return its angle after
   */
  inline float hitchAfter(float hitch, float signedDs, float km) const
  {
    return request.vehicle.trailer
               ? hitchStep(*request.vehicle.trailer, hitch, signedDs, km)
               : hitch;
  }

  /**
   * A trailer's angle walked back along a motion from its end, for every
   * angle it may end at: laid every `spacing` radians from -most to most,
   * each one's row holds the angle at `samples` points evenly back from the
   * motion's end, the last its start. Each is walked back in steps of at most
   * Tunables::checkStep and kept where the search would keep it walking
   * forward (hitchKept()); from where it isn't, the row holds not a number.
   * Without a trailer each angle stays as it is.
   * @param gear the motion's gear, as it's laid
   * @param k its curvature
   * @param length its metres
   * @param samples the points back from its end the angle is given at
   * @param most the largest angle it may end at, either way
   * @param spacing radians between the angles laid
   * @param out the angles are added to its end, `samples` to a row, row by
   * row
   */
  void hitchesBack(int gear,
                   float k,
                   float length,
                   int samples,
                   float most,
                   float spacing,
                   std::vector<float>& out) const;

  /**
   * Whether a trailer's angle keeps within its gear's limit, or comes back
   * towards it, over a step of THE motion model's grid (TrailerAlong). Always
   * true without a trailer.
   * @param was its angle before the step
   * @param now its angle after it
   * @param gear the step's gear
   * @return true when it's kept
   */
  inline bool hitchKept(float was, float now, int gear) const
  {
    if (!request.vehicle.trailer)
      return true;

    return !(std::abs(now) > hitchLimit(gear) && std::abs(now) > std::abs(was));
  }

  /**
   * A trailer's angle limit in a gear: its forward one driving ahead, its
   * reverse one backing. 0 without a trailer.
   * @param gear 1 forward, -1 backing
   * @return radians either way
   */
  inline float hitchLimit(int gear) const
  {
    if (!request.vehicle.trailer)
      return 0.0f;

    return gear > 0 ? request.vehicle.trailer->forwardLimit
                    : request.vehicle.trailer->reverseLimit;
  }

  /**
   * At least the time walk() can price a word at, ground and all:
   * wordSeconds() on the cheapest ground, never dearer than ordinary ground,
   * as a walk prices its stands and speed changes off the ground. A shot that
   * can't beat the best way found by this isn't walked.
   * @param segs the word
   * @return seconds
   */
  float leastTime(std::span<const Segment> segs) const;

  /**
   * At least the time any way between two points takes: straight, flat out in
   * the gear it's priced cheapest in (gearCost()), on the cheapest ground.
   * @param a one point
   * @param b the other
   * @return seconds
   */
  float leastTime(glm::vec2 a, glm::vec2 b) const;

  /**
   * At least the time any way between two points takes over ground that
   * costs at least a factor: straight, flat out in the gear it's priced
   * cheapest in (gearCost()).
   * @param a one point
   * @param b the other
   * @param factor the least the ground it may cross costs
   * @return seconds
   */
  float leastTime(glm::vec2 a, glm::vec2 b, float factor) const;

  /**
   * Where a way out of a touch starts: every shape the rig standing at a pose
   * touches by the stand-here check (touches()), besides the solids
   * `ignore` names, each with how deep it stands in it on the ground plane,
   * for escapeStep().
   * @param p where it stands
   * @param hitch its trailer's angle there
   * @param ignore the solids left out
   * @param out the shapes, laid out afresh: empty when it stands clear
   */
  void letOffAt(Pose2 p,
                float hitch,
                std::span<const uint64_t> ignore,
                std::vector<Space::Overlap>& out) const;

  /**
   * Whether the motions may be driven in a gear: either, unless the rig is
   * forward only, when only forward is.
   * @param gear 1 forward, -1 backing
   * @return true when it may
   */
  inline bool mayDrive(int gear) const { return !forwardOnly || gear > 0; }

  /**
   * THE pricing of steps, in order: each one's seconds on ground of factor 1
   * times the cost layer's factor where it ends, added to `w.cost`, with
   * the time lost changing speed between steps as the speed profile does it
   * (VehicleModel::speedChangeSeconds(), from `w.speed`): getting up to a
   * step's speed from a slower one before it, and braking to a slower step,
   * so a way that pulls away on a slow turn and then runs straight pays for
   * getting up to speed as one that pulls away straight does, and one that
   * runs fast into a tight turn pays for braking to it; and,
   * keeping room, times the room's factor too, read once a stretch of
   * Tunables::roomStep metres where it ends, over the shape the rig sweeps
   * along the stretch's arc (roomAt()): Dolgov's Voronoi field, priced once a
   * motion as Nav2 Smac prices it. A stretch not yet a whole one is held in
   * `w` for the next steps, or for settleRoom() at a way's end. The search's
   * motions, its shots, the smoother's and priceOf()'s walks are all priced
   * by it.
   * @param poses where the steps start and end: the first step's start, then
   * each step's end
   * @param hitches the trailer's angle at each of `poses`
   * @param dts each step's seconds on ground of factor 1
   * @param lengths each step's metres
   * @param withRoom whether the room is priced, when Tunables::room keeps any
   * @param w the walk priced
   * @return false where the ground is barred, its price infinite
   */
  bool priceSteps(std::span<const Pose2> poses,
                  std::span<const float> hitches,
                  std::span<const float> dts,
                  std::span<const float> lengths,
                  bool withRoom,
                  Walk& w) const;

  /**
   * The probe standing for a motion either way along and sideways of a pose,
   * made the first time it's asked for.
   * @param trailer whether it's the trailer's
   * @param ext metres of motion either way along
   * @param wide metres of motion sideways
   * @return the prepared shapes; nullptr for more than the biggest, which
   * needs finer steps
   */
  const void* probe(bool trailer, float ext, float wide) const;

  /**
   * The room's factor on a cell of the search's heuristic, its reference
   * point there with no heading known: as priceSteps() prices a pose, read
   * from the same field, the rig taken as the disc of radius `inscribed`
   * round its reference point that it surely covers. That can be more than a
   * pose there pays: Nav2 Smac's cost-aware obstacle heuristic. Asked for
   * the trailer, it's the disc of the trailer's half width, in the trailer's
   * band. Given some slack, it's the least such a disc pays with its middle
   * anywhere within that of the point, its clearance read that much further
   * from what's solid and that much nearer the middle between two. It may be
   * asked from any thread.
   * @param point the disc's middle
   * @param trailer whether it's the trailer's disc
   * @param slack metres the disc's middle may be from the point
   * @return 1 and up
   */
  float
  roomAround(glm::vec2 point, bool trailer = false, float slack = 0.0f) const;

  /**
   * How short of room the rig is over a stretch, 0..1: Dolgov et al.'s
   * Voronoi field read at the discs down its boxes' middle lines and at their
   * corners, the most of them, the boxes laid along the arc the stretch
   * drove (sweptRoom()). One call in 8 is timed into this thread's
   * CheckStats, counted for 8.
   * @param from where the stretch starts
   * @param fromHitch the trailer's angle there
   * @param at where it ends
   * @param hitch the trailer's angle there
   * @param gear the gear it's driven in
   * @return 0 with room enough, 1 touching a solid with no other across
   */
  float
  roomAt(Pose2 from, float fromHitch, Pose2 at, float hitch, int gear) const;

  /**
   * The middles of the discs priceSteps() reads the room round with the rig
   * standing at one pose, in its own frame (the trailer's, asked for it),
   * those at least as wide as the disc roomAround() reads: so a disc of
   * roomAround() at each of them pays no more than the room's price there.
   * @param trailer whether they're the trailer's
   * @param out given the middles
   */
  void roomDiscs(bool trailer, std::vector<glm::vec2>& out) const;

  /**
   * Adds the room's price of the stretch `w` holds (priceSteps()), read where
   * it ends over the stretch, to `w.cost`: at the end of every way, of every
   * motion of the search, and at a cusp.
   * @param at where the stretch ends
   * @param hitch the trailer's angle there
   * @param w the walk
   */
  void settleRoom(Pose2 at, float hitch, Walk& w) const;

  /**
   * The most the vehicle goes at a point of a path, speedAt() kept under the
   * request's speedCap and never quite a stand.
   * @param gear 1 forward, -1 backing
   * @param k the path's curvature there
   * @param dkds how fast the curvature changes along it
   * @return m/s
   */
  inline float speedFor(int gear, float k, float dkds) const
  {
    return std::max(
        std::min(request.vehicle.speedAt(gear, k, dkds), request.speedCap),
        LEAST_SPEED);
  }

  /**
   * Whether the rig standing at a pose touches nothing (touches()).
   * @param p where it stands
   * @param hitch its trailer's angle there
   * @return true when it stands clear
   */
  inline bool standsClear(Pose2 p, float hitch) const
  {
    return !touches(p, hitch);
  }

  /**
   * The shapes a way out of a touch starting at a pose is let off, as
   * letOffAt() finds them, shared and never changed: what walk() lays in
   * Walk::startIn, and what a search gives each node's walk. At the
   * request's own start, a shape PlanRequest::startIn held to an earlier
   * depth, no deeper now than that and the depth's rounding, keeps the
   * earlier depth. The last one asked for is kept, so walks from the same
   * start share it.
   * @param from where the way starts
   * @param hitch its trailer's angle there
   * @param ignore the solids left out
   * @return the shapes, or null when it stands clear there
   */
  std::shared_ptr<const std::vector<Space::Overlap>>
  startOf(Pose2 from, float hitch, std::span<const uint64_t> ignore) const;

  /**
   * Adds what coming onto a segment costs before its first step to `w.cost`:
   * a cusp where the gear changes, its shuttle's stand, braking to it from
   * the speed it's going (VehicleModel::standSeconds()) and its
   * VehicleModel::cuspPenalty, and before the way's
   * first, a stop and a change of direction if it starts rolling the other
   * way (startSeconds()), as the speed profile has them. Every motion is
   * started by it. `w.gear` becomes the segment's, and `w.speed` the speed it
   * sets off at, 0 from a stand: the steps price getting up to speed from
   * there (priceSteps()).
   * @param seg the segment
   * @param w the walk
   */
  inline void startOn(const Segment& seg, Walk& w) const
  {
    if (w.gear != 0 && seg.gear == w.gear)
      return;

    const VehicleModel& v = request.vehicle;
    const float rolling = request.startSpeed;
    const bool rollingOn = w.gear == 0 && (rolling > 0.0f) == (seg.gear > 0);
    w.cost += w.gear == 0
                  ? startSeconds(seg)
                  : std::max(v.shuttleSeconds, 0.0f) + v.standSeconds(w.speed) +
                        std::max(v.cuspPenalty, 0.0f);
    w.speed = rollingOn ? std::abs(rolling) : 0.0f;
    w.gear = seg.gear;
  }

  /**
   * THE start of a walk from a pose: its trailer's angle, and ESCAPE_REACH
   * metres to get out of a touch when the rig stands touching something
   * there (standsClear()), as every walk and search from a start is set up.
   * @param from where it starts
   * @param hitch its trailer's angle there
   * @return the walk
   */
  Walk startWalk(Pose2 from, float hitch) const;

  /**
   * THE steps a segment of positive length is driven in: as many equal ones
   * as keep them at most `step` long, each handed to `f`.
   * @param from where the segment starts
   * @param seg the segment
   * @param step the most metres a step is
   * @param f a bool(const Step&) that returns false to stop the steps
   * @return false if `f` stopped them
   */
  template <typename F>
  bool steps(Pose2 from, const Segment& seg, float step, F&& f) const
  {
    const int n =
        std::max(1, static_cast<int>(std::ceil(seg.length / step - 1e-4f)));
    const float ds = seg.length / static_cast<float>(n);
    const float dkds = (seg.k1 - seg.k0) / seg.length;
    Pose2 at = from;

    for (int i = 0; i < n; ++i)
    {
      const float k0 = seg.k0 + dkds * ds * static_cast<float>(i);
      const float k1 = k0 + dkds * ds;
      const float km = 0.5f * (k0 + k1);
      at = advance(at, {seg.gear, ds, k0, k1}, ds);

      if (!f(Step{.at = at,
                  .ds = ds,
                  .dt = ds / speedFor(seg.gear, km, dkds),
                  .km = km,
                  .part = i + 1,
                  .parts = n}))
        return false;
    }

    return true;
  }

  /**
   * THE stand-here check (planner.h touches()): a plan's start, its goals,
   * and a game's own "can it stop here" alike.
   * @param p where the rig stands
   * @param hitch its trailer's angle there; none: free to swing
   * @param ignore the solids left out
   * @return what it touches; nothing when it stands clear
   */
  std::optional<Space::Hit>
  touches(Pose2 p,
          std::optional<float> hitch,
          std::span<const uint64_t> ignore = {}) const;

  /**
   * What the rig tows, as THE motion model follows it (TrailerAlong).
   * @return the trailer; null for none
   */
  inline const Towed* towed() const
  {
    return request.vehicle.trailer ? &*request.vehicle.trailer : nullptr;
  }

  /**
   * Walks segments from a pose, pricing them on the way into `w.cost`.
   * @param from where they start
   * @param segs the segments
   * @param step metres between the poses checked, the boxes stretched over
   * the motion between them
   * @param check whether to check them against solids
   * @param w the walk, carried on; its end is where they end, or where they
   * failed
   * @param wantHit whether what it touches is asked for, into `w.hit`
   * @return false if it touches, the trailer passes its limits or the ground
   * is barred
   */
  bool walk(Pose2 from,
            std::span<const Segment> segs,
            float step,
            bool check,
            Walk& w,
            bool wantHit = false) const;

  /**
   * wordsInto() as vectors.
   * @param a where the words start
   * @param b where they end
   * @param cusps whether words with cusps are laid too
   * @return the words, cheapest first
   */
  std::vector<std::vector<Segment>> words(Pose2 a, Pose2 b, bool cusps) const;

  /**
   * At least the time walk() can price a word at on ground of factor 1, from
   * any speed, each driven second priced in its gear (gearCost()): each
   * segment at the fastest it may go anywhere along it, its least curvature;
   * and at each cusp, its shuttle's stand and VehicleModel::cuspPenalty, the
   * least it can lose braking to the stand over the segment before
   * (VehicleModel::standSeconds() from the most it can be going there) and
   * getting up to speed again over the segment after
   * (VehicleModel::speedUpSeconds() from a stand). Speed changes elsewhere,
   * which depend on the speed it comes at, are never counted.
   * @param segs the word
   * @return seconds
   */
  float wordSeconds(std::span<const Segment> segs) const;

  /**
   * Every word from one pose to another at every curvature level, cheapest
   * first: with cusps, every Reeds-Shepp family with one (Steering) at full
   * lock.
   * @param a where the words start
   * @param b where they end
   * @param cusps whether words with cusps are laid too
   * @param out the words, laid out afresh
   */
  void wordsInto(Pose2 a, Pose2 b, bool cusps, WordList& out) const;

  /** The exact collider boxes of the mode it's driven in. */
  std::span<const Box3> boxes;
  /** The ground's costs; null for ordinary ground everywhere. */
  const CostLayer* cost = nullptr;
  /**
   * The least groundAt() gives anywhere, for the heuristic: the cost layer's
   * floor() times its cells' least, never more than 1.
   */
  float floor = 1.0f;
  /** Whether it may only be driven forward, in its mode. */
  bool forwardOnly = false;
  /** Metres kept round the exact boxes: Tunables::gap. */
  float grow = 0.0f;
  /**
   * How near the reference point may come to something: the half width of the
   * widest box round it. The 2D heuristic's walls are pushed out by this,
   * never more.
   */
  float inscribed = 0.0f;
  /**
   * The rig's length, nose to tail, its trailer straight behind: how far a
   * goal asking for a gear is come to in it (Goal::arriveGear).
   */
  float length = 0.0f;
  /**
   * The steering the paths are laid with, one for each curvature level: full
   * lock and wider, as a wide bend at a higher speed is often quicker. Empty
   * for a check.
   */
  std::vector<Steering> levels;
  /** Metres: the tightest turn radius, in its mode. */
  float minRadius = 0.0f;
  /** Metres along to the boxes' furthest end. */
  float reachX = 0.0f;
  /** Metres sideways to the boxes' furthest side. */
  float reachY = 0.0f;
  /** The plan. */
  const PlanRequest& request;
  /** Metres of room kept: Tunables::room, at least 0. */
  float room = 0.0f;
  /** Tunables::roomCost, at least 0. */
  float roomCost = 0.0f;
  /** Tunables::roomStep, at least 0. */
  float roomStep = 0.0f;
  /** What's solid. */
  const Space& space;
  /** Metres along the trailer's box to its furthest end, from its axle. */
  float towX = 0.0f;
  /** Metres sideways to the trailer's box's furthest side. */
  float towY = 0.0f;
  /**
   * Where the way the rig is planned for starts, which a footprint over
   * barred cells gets off them from (groundAt()): the request's start.
   */
  Pose2 wayFrom;
  /** The trailer's angle on its hitch at `wayFrom`. */
  float wayHitch = 0.0f;

private:
  /** A probe covering a motion and where it stands (sweepOf()). */
  struct Look
  {
    /** Where it stands. */
    Pose2 at;
    /** The prepared shapes; nullptr for more motion than the biggest covers. */
    const void* probe = nullptr;
  };

  /**
   * A corner of a box the room is read at, and the disc whose middle stands
   * for it on the box's middle line.
   */
  struct RoomCorner
  {
    /** Where it is, in the frame of the pose the room is read at. */
    glm::vec2 at{0.0f};
    /** Its disc's index in RoomShape::discs. */
    uint32_t disc = 0;
  };

  /**
   * A disc of a box the room is read round: its middle, on the box's middle
   * line, and its radius, the box's half width.
   */
  struct RoomDisc
  {
    /** Where its middle is, in the frame of the pose the room is read at. */
    glm::vec2 at{0.0f};
    /** Metres. */
    float radius = 0.0f;
  };

  /**
   * What the room of boxes, the body's or a trailer's, is read at: the discs
   * down their middle lines, their corners, and the circle round them all.
   */
  struct RoomShape
  {
    /**
     * How far each disc or corner, the discs first, is from each other's
     * middle to its own furthest edge: row i, column j for j from i.
     */
    std::vector<float> apart;
    /** The corners. */
    std::vector<RoomCorner> corners;
    /** The discs. */
    std::vector<RoomDisc> discs;
    /** How far each disc or corner's furthest edge is from `middle`. */
    std::vector<float> fromMiddle;
    /** The middle of the circle round them all. */
    glm::vec2 middle{0.0f};
    /** The circle's radius. */
    float reach = 0.0f;
  };

  /**
   * A cost layer's cells as groundAt() reads them, filled a tile at a time
   * the first time one is read: Nav2's costmap, laid lazily over the plan's
   * area (the space, its ends and a grown window round them) so only the
   * ground a search reaches is ever
   * filled. Kept with the walk's scratch, so a thread's next plan over the
   * same layer reuses it and any other reuses its memory.
   */
  struct CellTiles
  {
    /** How many tiles across and up it holds. */
    glm::ivec2 across{0};
    /** Per tile, row by row: where its cells start in `factors`; -1 unfilled.
     */
    std::vector<int32_t> at;
    /** The filled tiles' cells, a tile's rows one after another. */
    std::vector<float> factors;
    /** The first tile it holds, x and y, in the lattice's tiles. */
    glm::ivec2 first{0};
    /** The layer the tiles are of; empty or expired for none yet. */
    std::weak_ptr<const CostLayer> layer;
    /** The mode they're filled for. */
    int mode = 0;
  };

  /**
   * What walk(), escapeStep() and roomOf() work in: kept on the thread for
   * the next Motions once this one is done, so the checks a game makes every
   * frame, each with a Motions of its own, allocate nothing once it's grown.
   * Each use lays what it reads first.
   */
  struct WalkScratch
  {
    /** groundAt()'s cells. */
    CellTiles cells;
    /** walk()'s steps' seconds. */
    std::vector<float> dts;
    /** walk()'s trailer's angles. */
    std::vector<float> hitches;
    /** walk()'s steps' metres. */
    std::vector<float> lengths;
    /** escapeStep()'s shapes touched where a step ends. */
    std::vector<Space::Overlap> overlapsAt;
    /** walk()'s poses. */
    std::vector<Pose2> poses;
    /** roomOf()'s least gap so far by disc and corner. */
    std::vector<float> roomGaps;
    /** roomOf()'s clearance by disc, as it's read. */
    std::vector<Clearance> roomReads;
    /** escapeStep()'s shapes a step touches. */
    std::vector<Space::Overlap> swept;
  };

  /**
   * How many of the rig's ground samples standing at a pose are over cells
   * the cost layer bars: its reference point's, its boxes' but the
   * overhanging ones, and its trailer's when its angle is given.
   * @param pose where the reference point stands
   * @param hitch the trailer's angle there; none to leave the trailer out
   * @param overhung set when any overhanging box's sample is over one
   * @return how many
   */
  int barredUnder(Pose2 pose, std::optional<float> hitch, bool& overhung) const;

  /**
   * The cost layer's cell under a point.
   * @param point the point
   * @return its factor; infinite where it's barred
   */
  float cellAt(glm::vec2 point) const;

  /**
   * The cost layer's cell in its lattice, filled with its tile the first
   * time it's read.
   * @param c the cell, x and y in the lattice
   * @return its factor; infinite where it's barred
   */
  float cellAt(glm::ivec2 c) const;

  /**
   * How far apart the discs a box's room is read round are laid, so that a
   * disc's sides sag no more than a tenth of the room between two.
   * @param radius the discs' radius, the box's half width
   * @param room metres of room kept
   * @return metres
   */
  static float discSpacing(float radius, float room);

  /**
   * The bits of every shape a way out of a touch can let off.
   * @param startIn the shapes it started against
   * @return one bit for each of the first 64
   */
  static uint64_t everyOf(std::span<const Space::Overlap> startIn);

  /**
   * Notes where a walk failed into `w`, and what it touched there besides
   * `w.ignore` when that's wanted.
   * @param w the walk
   * @param at where it failed
   * @param wantHit whether what it touched is asked for
   * @return false, always
   */
  bool failed(Walk& w, Pose2 at, bool wantHit) const;

  /**
   * Where a shape is among those a way out of a touch is still let off.
   * @param startIn the shapes it started against
   * @param cleared which of them are let off no more
   * @param shape the shape
   * @return its index in `startIn`, or -1 when it isn't let off
   */
  static int letOffIndex(std::span<const Space::Overlap> startIn,
                         uint64_t cleared,
                         const Space::Overlap& shape);

  /**
   * Keeps each shape once in a list of overlaps, at its deepest.
   * @param overlaps the list
   */
  static void onceEach(std::vector<Space::Overlap>& overlaps);

  /**
   * Makes the clearance bands the room is read in, the first time a pose is
   * priced with room: never for a check, nor at no room.
   */
  void readyRoom() const;

  /**
   * Lays groundAt()'s cell tiles for this rig's cost layer and mode, all
   * unfilled, unless the thread's scratch holds them already.
   */
  void readyTiles() const;

  /**
   * How short of room a shape is at a pose, the most of any of its discs and
   * corners. With nothing within the room past the circle round it, none is
   * looked at: each has at least that much, the same answer from one read.
   * @param shape the shape
   * @param band the height band it's read in (Space::prepareClearance())
   * @param at the pose
   * @return 0..1
   */
  float roomOf(const RoomShape& shape, const void* band, Pose2 at) const;

  /**
   * What some boxes' room is read at, the boxes laid at each of some poses.
   * Discs down each box's middle line, each as wide as the box, from one end
   * to the other, so close that its sides sag no more than a tenth of the
   * room between them: across a box, a disc's edge is its side. Round a disc
   * at an end the box's corners stand out, so each corner is read too, as a
   * point, its middle the end disc's. A disc another pose's lays at the same
   * place is laid once, and a corner inside another of the boxes is left out.
   * @param boxes the boxes
   * @param places the poses they're laid at, in the frame the room is read in
   * @param room metres of room kept
   * @param out the shape
   */
  static void roomShapeOf(std::span<const Box3> boxes,
                          std::span<const Pose2> places,
                          float room,
                          RoomShape& out);

  /**
   * Dolgov et al.'s Voronoi field, 0..1, for a disc whose middle has some
   * clearance: with the gap d_O its edge keeps and the room d_max,
   * (d_V / (d_O + d_V)) ((d_max - d_O) / d_max)^2 inside the room, 0 past it.
   * It's 1 touching a solid with no other across, falls to 0 over the room,
   * and is 0 down the middle between two solids however narrow the gap: a way
   * through one only just wider than the rig costs nothing down its middle.
   * Dolgov's further falloff, alpha / (alpha + d_O), is left out, alpha taken
   * as infinite: the square falls to 0 over the room already, and with alpha
   * the room a way past a lone post keeps half the room it's asked to.
   * @param c the clearance at the disc's middle
   * @param radius the disc's radius; 0 for a point
   * @return 0..1
   */
  float roomShort(const Clearance& c, float radius) const;

  /**
   * What coming onto a way's first segment costs before its first step:
   * nothing from a stand or rolling on in its gear (PlanRequest::startSpeed),
   * whose pulling away the steps price; rolling the other way, braking to a
   * stand and the change of direction's stand (VehicleModel::reverseSeconds()
   * less its pulling away) and its VehicleModel::cuspPenalty.
   * @param seg the way's first segment
   * @return seconds
   */
  float startSeconds(const Segment& seg) const;

  /**
   * The probes covering a motion from one pose to the next, the body's and a
   * trailer's: each stands at the motion's middle, stretched half the motion
   * and its corners' swing along, and widened by its corners' swing across
   * and the arc's bow off the chord.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @return the body's look, the trailer's, and its angle at the middle; the
   *   trailer's probe is null without one
   */
  std::tuple<Look, Look, float>
  sweepOf(Pose2 a, Pose2 b, float ha, float hb, float k) const;

  /**
   * The shapes a motion getting out of a touch touches besides `ignore`'s
   * solids, looked over as clearBetween() looks: one look covering it, and
   * only where that touches a shape that isn't let off, finer looks between,
   * down to the same couple of centimetres, where such a touch stands.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @param ignore the solids left out
   * @param startIn the shapes it started against
   * @param cleared which of them are let off no more
   * @param out the let-off shapes touched, added to, a shape perhaps more
   *   than once
   * @param depth how many times it's been halved already
   * @param touched where a shape it touches that isn't let off is named, when
   *   it's asked for
   * @return false when it touches a shape that isn't let off, or couldn't be
   *   looked over at all
   */
  bool sweptOverlaps(Pose2 a,
                     Pose2 b,
                     float ha,
                     float hb,
                     float k,
                     std::span<const uint64_t> ignore,
                     std::span<const Space::Overlap> startIn,
                     uint64_t cleared,
                     std::vector<Space::Overlap>& out,
                     int depth,
                     std::optional<Space::Hit>* touched) const;

  /**
   * The room's shape for a stretch, made the first time it's asked for: the
   * boxes laid along the arc from where it starts to where it ends, in the
   * frame of its end. A stretch is taken as the circle's arc through both
   * ends, tangent at its end, its length rounded up to the search's cell and
   * its curvature to an eighth of the tightest turn's, so a post passed
   * between two reads is read as the boxes pass it, as the search's
   * collision probes are stretched over their motion (probe()).
   * @param trailer whether it's the trailer's
   * @param from where the stretch starts: the reference point's, or the
   * trailer's axle's
   * @param to where it ends
   * @param gear the gear it's driven in
   * @return the shape
   */
  const RoomShape&
  sweptRoom(bool trailer, Pose2 from, Pose2 to, int gear) const;

  /**
   * How many ground samples are over barred cells where the way starts.
   * @return barredUnder() at `wayFrom`, its trailer at `wayHitch`
   */
  int wayBarred() const;

  /** How many lengths probe() stretches the probes to, as EXT lists them. */
  static constexpr int EXTS = 10;
  /** How many widths probe() widens the probes to, as WIDE lists them. */
  static constexpr int WIDES = 9;

  /** The clearance band the body's room is read in. */
  mutable std::shared_ptr<const void> m_bodyBand;
  /** The body's probes, by stretch and width, made as they're needed. */
  mutable std::array<std::shared_ptr<const void>, EXTS * WIDES> m_bodyProbes;
  /** The cost layer's cells; `cell` 0 for none. */
  CostCells m_cells;
  /**
   * The rig's ground samples in its frame: its reference point, then its
   * boxes' but the overhanging ones (groundSamples()).
   */
  std::vector<glm::vec2> m_footprint;
  /** The overhanging boxes' ground samples, in the rig's frame. */
  std::vector<glm::vec2> m_overhangs;
  /** Set once readyRoom() has made the bands, by whichever thread asks first.
   */
  mutable std::once_flag m_roomReady;
  /** Where startOf() was last asked. */
  mutable Pose2 m_startFrom;
  /** The trailer's angle startOf() was last asked at. */
  mutable float m_startHitch = 0.0f;
  /** The solids startOf() last left out. */
  mutable std::vector<uint64_t> m_startIgnore;
  /** startOf()'s last answer, null for standing clear. */
  mutable std::shared_ptr<const std::vector<Space::Overlap>> m_startIn;
  /** Whether startOf() has been asked yet. */
  mutable bool m_startKnown = false;
  /** The body's room shapes by gear, length and curvature (sweptRoom()). */
  mutable std::vector<std::optional<RoomShape>> m_sweptBody;
  /** The trailer's room shapes by gear, length and curvature. */
  mutable std::vector<std::optional<RoomShape>> m_sweptTow;
  /** The clearance band the trailer's room is read in. */
  mutable std::shared_ptr<const void> m_towBand;
  /** The trailer's probes, by stretch and width. */
  mutable std::array<std::shared_ptr<const void>, EXTS * WIDES> m_towProbes;
  /** The trailer's box's ground samples, in its own axle's frame. */
  std::vector<glm::vec2> m_towSamples;
  /** walk()'s, escapeStep()'s, roomOf()'s and groundAt()'s scratch. */
  std::unique_ptr<WalkScratch> m_walk;
  /**
   * How many ground samples are over barred cells where the way starts
   * (barredUnder() at `wayFrom`), worked out the first time it's needed.
   */
  mutable std::optional<int> m_wayBarred;
};

} // namespace sfs::nav::vehicle
