#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/costmap.h"
#include "engine/runtime/navigation/footprintCheck.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/ext/vector_int4.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

struct PlanRequest;

/**
 * THE check of a vehicle's way, made once from a request: the rig's boxes in
 * the mode it's driven in, their disc cover, its trailer, and the one walk
 * along segments that checks and prices them, the search's, the shots', the
 * smoother's, the final check's and a game's look-ahead's alike. Every answer
 * comes from the request's costmap and overlay by the broad phase (the
 * clearance read at the rig's middle, then at its discs) and, near
 * something, the exact 3D test of its boxes, stood at the ground's tilt,
 * against the shapes there (footprintCheck.h). It never reads a physics
 * engine. A RigCheck serves one thread and keeps the request by reference.
 */
class RigCheck
{
public:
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
   * One step of a segment as walk() drives it: where it ends, the curvature
   * over it, its length and which of the segment's equal steps it is.
   */
  struct Step
  {
    /** Where the step ends. */
    Pose2 at;
    /** Metres of the step. */
    float ds = 0.0f;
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
    /** The search cost so far: metres times its penalties (stepCost()). */
    float cost = 0.0f;
    /** Where it ended, or where it failed. */
    Pose2 end;
    /**
     * Metres left to get out of a touch it starts in, by escapeStep()'s rule
     * meanwhile: 0 once a step is clear of every shape it started against,
     * or for a walk that starts clear.
     */
    float escape = 0.0f;
    /** The last gear driven, 0 before the first. */
    int gear = 0;
    /** What it touched, when that was asked for. */
    std::optional<Hit> hit;
    /** The trailer's angle on its hitch. */
    float hitch = 0.0f;
    /**
     * The solids its touches with are let off: what the end of a way is
     * meant to meet (touchesAlong()), never anything else.
     */
    std::span<const uint64_t> ignore;
    /**
     * The room it has paid for so far: metres times the inflation there
     * (inflationAt()), as each step's cost prices it.
     */
    float room = 0.0f;
    /**
     * The shapes the way stood touching where it started getting out of a
     * touch, and how deep it stood in each (letOffAt()), shared and never
     * changed. A walk begun from a pose along the way, as each node of the
     * search is, is given the way's own, with the node's `cleared` and
     * `escape`, so the search judges each step exactly as the final check
     * does.
     */
    std::shared_ptr<const std::vector<Overlap>> startIn;
  };

  /**
   * Sets the rig up in the mode the request drives it in.
   * @param request the plan: its vehicle, mode, costmap, overlay and costs,
   *   kept by reference
   */
  explicit RigCheck(const PlanRequest& request);
  RigCheck(const RigCheck&) = delete;
  /** Gives its scratch back to its thread, for the next RigCheck. */
  ~RigCheck();
  RigCheck& operator=(const RigCheck&) = delete;

  /**
   * A lower bound on how far the rig standing at a pose is from anything
   * solid, by the broad phase alone: the clearance at its discs less their
   * radii, the overlay's included.
   * @param pose where it stands
   * @param hitch its trailer's angle there
   * @return metres; 0 or less where only the exact test can say
   */
  float clearance(Pose2 pose, float hitch) const;

  /**
   * Whether the rig, moving from one pose to the next along a motion of at
   * most curvature `k`, touches nothing but `ignore`, by conservative
   * stepping (Schwarzer, Saha and Latombe 2005): one look covers the motion,
   * each body at its middle grown by the most any of its points travels
   * either side of it, settled by the broad phase where the clearance there
   * is more than that travel, as in the open; where it isn't, the exact test
   * decides, and a look that touches is taken again in halves, down to a
   * couple of centimetres, so beside a fence the motion is stepped finely.
   * The trailer is looked at in its own poses at both ends.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @param ignore the solids let off
   * @return true when it touches nothing else
   */
  bool clearBetween(Pose2 a,
                    Pose2 b,
                    float ha,
                    float hb,
                    float k,
                    std::span<const uint64_t> ignore = {}) const;

  /**
   * THE rule for a step taken getting out of a touch: the step may touch
   * only the shapes the way stood touching where it started, and where it
   * ends it may stand no deeper in any of them than it stood there, give or
   * take a millimetre of rounding. The bound is the start's depth, never the
   * last step's, so a way can't creep in a little at a time. A shape the
   * step's end is clear of is let off no more.
   * @param a where the step starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the step's largest curvature
   * @param ignore the solids left out altogether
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
                    std::span<const Overlap> startIn,
                    uint64_t& cleared,
                    std::optional<Hit>* touched = nullptr) const;

  /**
   * Whether the rig may change direction with its trailer at an angle: only
   * within the limit of the gear it changes to. Always true without a
   * trailer or a change of gear.
   * @param from the gear before; 0 at a way's start
   * @param to the gear after
   * @param hitch the trailer's angle where it changes
   * @return true when it may
   */
  inline bool gearChangeKept(int from, int to, float hitch) const
  {
    if (!towed() || from == 0 || from == to)
      return true;

    return std::abs(hitch) <= hitchLimit(to);
  }

  /**
   * THE price of the ground under the rig standing at a pose, Nav2's
   * footprint cost: the cost layer's factor() there times its cells' factor
   * where the reference point is, and infinite where its footprint (its
   * boxes and, given its trailer's angle, its trailer's) meets a cell the
   * layer bars, or its reference point is over one. A footprint that starts
   * over barred cells gets off them by the escape rule (CostCells::escape),
   * from where the way starts (`wayFrom`): over no more of their ground
   * samples (groundSamples()) than it started over. An overhanging box
   * (PlanRequest::overhangs) reaches over them, paying CostCells::overhang
   * where any of its samples is over one.
   * @param pose where the reference point stands
   * @param hitch the trailer's angle there; none to judge the rig without
   *   its trailer
   * @return the factor; 1 with no cost layer, infinite where barred
   */
  float groundAt(Pose2 pose, std::optional<float> hitch) const;

  /**
   * Lower bounds of groundAt() over a raster's cells, for the obstacle
   * heuristic: the cost layer's raster() of its factor() times the least of
   * its cells each raster cell overlaps, infinite only where every one is
   * barred, but within the escape rule's reach of where the way starts.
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
   * A trailer's angle on its hitch after a step, by THE hitch model
   * (hitchStep()); the same without a trailer.
   * @param hitch its angle before
   * @param signedDs metres along, less than 0 backing
   * @param km the step's curvature
   * @return its angle after
   */
  inline float hitchAfter(float hitch, float signedDs, float km) const
  {
    return towed() ? hitchStep(*towed(), hitch, signedDs, km) : hitch;
  }

  /**
   * Whether a trailer's angle keeps within its gear's limit, or comes back
   * towards it, over a step. Always true without a trailer.
   * @param was its angle before the step
   * @param now its angle after it
   * @param gear the step's gear
   * @return true when it's kept
   */
  inline bool hitchKept(float was, float now, int gear) const
  {
    if (!towed())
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
    if (!towed())
      return 0.0f;

    return gear > 0 ? towed()->forwardLimit : towed()->reverseLimit;
  }

  /**
   * The inflation cost of the rig standing at a pose (costmap_2d's inflation
   * layer, read per disc of its cover): for each disc, its clearance c, the
   * stored distance less its radius, costs exp(-costScaling c) inside
   * Tunables::room and 0 past it, by a look-up table; the pose costs the
   * most of its discs'. 0 with no room kept.
   * @param pose where it stands
   * @param hitch its trailer's angle there
   * @return 0 with room enough, 1 at contact
   */
  float inflationAt(Pose2 pose, float hitch) const;

  /**
   * Where a way out of a touch starts: every shape the rig standing at a
   * pose touches by the stand-here check (touches()), besides the solids
   * `ignore` names, each with how deep it stands in it, for escapeStep().
   * @param p where it stands
   * @param hitch its trailer's angle there
   * @param ignore the solids left out
   * @param out the shapes, laid out afresh: empty when it stands clear
   */
  void letOffAt(Pose2 p,
                float hitch,
                std::span<const uint64_t> ignore,
                std::vector<Overlap>& out) const;

  /**
   * The share of full lock as a metre's turn price weighs it (stepCost()):
   * raised to SearchCosts::turnPower.
   * @param lock |k| / kmax, 0..1
   * @return 0..1
   */
  inline float lockPriced(float lock) const
  {
    if (costs.turnPower == 3.0f)
      return lock * lock * lock;

    if (costs.turnPower == 1.0f)
      return lock;

    return std::pow(lock, costs.turnPower);
  }

  /**
   * Whether the motions may be driven in a gear: either, unless the rig is
   * forward only, when only forward is.
   * @param gear 1 forward, -1 backing
   * @return true when it may
   */
  inline bool mayDrive(int gear) const { return !forwardOnly || gear > 0; }

  /**
   * The shapes a way out of a touch starting at a pose is let off, as
   * letOffAt() finds them, shared and never changed. At the request's own
   * start, a shape PlanRequest::startIn held to an earlier depth, no deeper
   * now than that and the depth's rounding, keeps the earlier depth. The
   * last one asked for is kept, so walks from the same start share it.
   * @param from where the way starts
   * @param hitch its trailer's angle there
   * @param ignore the solids left out
   * @return the shapes, or null when it stands clear there
   */
  std::shared_ptr<const std::vector<Overlap>>
  startOf(Pose2 from, float hitch, std::span<const uint64_t> ignore) const;

  /**
   * THE start of a walk from a pose: its trailer's angle, and ESCAPE_REACH
   * metres to get out of a touch when the rig stands touching something
   * there, as every walk and search from a start is set up.
   * @param from where it starts
   * @param hitch its trailer's angle there
   * @return the walk
   */
  Walk startWalk(Pose2 from, float hitch) const;

  /**
   * THE search cost of a stretch (Smac's travel cost, its penalties from the
   * rig's properties, searchCosts()): length times the ground's factor, times
   * 1 + costPenalty times the inflation, times 1 + nonStraight (|k| /
   * kmax)^turnPower, times the reverse factor backing. At the cubic power
   * the turn's term grows faster than the curvature, so the same angle
   * turned costs less the gentler it is taken: at full lock nonStraight a
   * metre more, at half lock an eighth of that over a bend twice as long, a
   * quarter as much all told. At power 1 every radius costs the same per
   * angle turned.
   * @param length metres
   * @param k its curvature
   * @param gear 1 forward, -1 backing
   * @param ground the ground's factor there (groundAt())
   * @param inflation the inflation there (inflationAt())
   * @return the cost, metres
   */
  inline float
  stepCost(float length, float k, int gear, float ground, float inflation) const
  {
    const float lock = std::min(std::abs(k) * minRadius, 1.0f);
    const float turn = 1.0f + costs.nonStraight * lockPriced(lock);
    const float gearFactor = gear < 0 ? costs.reverseFactor : 1.0f;
    return length * ground * (1.0f + costs.costPenalty * inflation) * turn *
           gearFactor;
  }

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
      at = advance(at, {seg.gear, ds, k0, k1}, ds);

      if (!f(Step{.at = at,
                  .ds = ds,
                  .km = 0.5f * (k0 + k1),
                  .part = i + 1,
                  .parts = n}))
        return false;
    }

    return true;
  }

  /**
   * Metres across the ground the rig sweeps turning steadily at a curvature,
   * its trailer settled behind it: from the nearest any of its boxes, its
   * trailer's included, comes to the turn's centre to the furthest any
   * reaches, the larger of a turn either way. A passage narrower than this can
   * only be driven through straight.
   * @param k the curvature, 1/m; 0 for straight
   * @return metres
   */
  float sweptWidth(float k) const;

  /**
   * THE stand-here check (planner.h touches()): a plan's start, its goals,
   * and a game's own "can it stop here" alike: its exact boxes, stood at the
   * ground's tilt, and its trailer at `hitch` when given.
   * @param p where the rig stands
   * @param hitch its trailer's angle there; none: free to swing, so only the
   *   rig itself is checked
   * @param ignore the solids left out
   * @return what it touches, the first shape in index order; nothing when it
   *   stands clear
   */
  std::optional<Hit> touches(Pose2 p,
                             std::optional<float> hitch,
                             std::span<const uint64_t> ignore = {}) const;

  /**
   * What the rig tows, as THE hitch model follows it.
   * @return the trailer; null for none
   */
  const Towed* towed() const;

  /**
   * Walks segments from a pose, pricing them on the way into `w.cost` by
   * stepCost(), each cusp's cuspMetres besides: the one walk of every check
   * and every price of a way. Its trailer is swung by THE hitch model at
   * every step and kept within its limits. The ground is priced at each
   * step's end, and the footprint swept over the step is kept off barred
   * cells as the check keeps it off solids (groundAt()).
   * @param from where they start
   * @param segs the segments
   * @param check whether to check them against solids as well
   * @param w the walk, carried on; its end is where they end, or where they
   *   failed
   * @param wantHit whether what it touches is asked for, into `w.hit`
   * @return false if it touches, the trailer passes its limits or the ground
   *   is barred
   */
  bool walk(Pose2 from,
            std::span<const Segment> segs,
            bool check,
            Walk& w,
            bool wantHit = false) const;

  /** The exact collider boxes of the mode it's driven in. */
  std::span<const Box3> boxes;
  /**
   * Metres round the reference point the rig reaches at most: the circumscribed
   * early-out's radius (Smac's possible_collision_cost).
   */
  float circumscribed = 0.0f;
  /** The ground's costs; null for ordinary ground everywhere. */
  const CostLayer* cost = nullptr;
  /** The search's penalties, searchCosts() of its vehicle and tunables. */
  SearchCosts costs;
  /**
   * The least groundAt() gives anywhere, for the heuristic: the cost
   * layer's floor() times its cells' least, never more than 1.
   */
  float floor = 1.0f;
  /** Whether it may only be driven forward, in its mode. */
  bool forwardOnly = false;
  /**
   * How near the reference point may come to something: the half width of
   * the widest box round it. The obstacle heuristic's walls are this far
   * out, never more.
   */
  float inscribed = 0.0f;
  /**
   * The rig's length, nose to tail, its trailer straight behind: how far a
   * goal asking for a gear is come to in it (Goal::arriveGear).
   */
  float length = 0.0f;
  /** The costmap checked against; null for nothing solid. */
  const CostmapSnapshot* map = nullptr;
  /** Metres: the tightest turn radius, in its mode. */
  float minRadius = 0.0f;
  /** The standing agents on top of the costmap; null for none. */
  const Overlay* overlay = nullptr;
  /** Metres along to the boxes' furthest end. */
  float reachX = 0.0f;
  /** Metres sideways to the boxes' furthest side. */
  float reachY = 0.0f;
  /** The plan. */
  const PlanRequest& request;
  /** Metres above the ground to the rig's highest top. */
  float top = 0.0f;
  /**
   * Where the way the rig is planned for starts, which a footprint over
   * barred cells gets off them from (groundAt()): the request's start.
   */
  Pose2 wayFrom;
  /** The trailer's angle on its hitch at `wayFrom`. */
  float wayHitch = 0.0f;

private:
  /**
   * A cost layer's cells as groundAt() reads them, filled a tile at a time
   * the first time one is read: Nav2's costmap of the ground's prices, laid
   * lazily over the plan's area so only the ground a search reaches is ever
   * filled. Kept with the thread's scratch, so its next plan over the same
   * layer reuses it.
   */
  struct CellTiles
  {
    /** How many tiles across and up it holds. */
    glm::ivec2 across{0};
    /** Per tile, row by row: where its cells start in `factors`; -1 unfilled.
     */
    std::vector<int32_t> at;
    /**
     * Per tile, as `at`, once filled: the least and most cell, x and y then
     * x and y, its barred cells lie in, in the lattice's cells; the least
     * past the most when none is barred.
     */
    std::vector<glm::ivec4> barred;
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
   * A motion looked at once (sweptHit()): each body at its middle, grown by
   * the most any of its points moves either side of it.
   */
  struct Look
  {
    /** Metres the reference point moves, start to end. */
    float ds = 0.0f;
    /** The trailer's angle at the middle. */
    float hitch = 0.0f;
    /** Where the rig stands at the middle. */
    Pose2 middle;
    /** Metres its own bodies are grown, along and sideways in their frame. */
    glm::vec2 swell{0.0f};
    /** Where the trailer stands at the middle; with no trailer, nowhere. */
    Pose2 trailer;
    /** Metres the trailer's body is grown, along and sideways. */
    glm::vec2 trailerSwell{0.0f};
  };

  /**
   * What the checks work in, kept on the thread for its next RigCheck, so a
   * game's checks every frame allocate nothing once it has grown.
   */
  struct Scratch
  {
    /** groundAt()'s cells. */
    CellTiles cells;
    /** escapeStep()'s and startOf()'s shapes touched where a pose stands. */
    std::vector<Overlap> overlapsAt;
    /** escapeStep()'s shapes a step's sweep touches. */
    std::vector<Overlap> swept;
  };

  /**
   * Whether a footprint on the ground meets any cell the cost layer bars: the
   * cells under its bounds, a tile with none barred passed over whole, each
   * barred one tested against its sides.
   * @param f the footprint
   * @return true when it meets one
   */
  bool barredIn(const Footprint& f) const;

  /**
   * How many of the rig's ground samples standing at a pose are over cells
   * the cost layer bars, for the escape rule: its reference point's, its
   * boxes' but the overhanging ones, and its trailer's when its angle is
   * given.
   * @param pose where the reference point stands
   * @param hitch the trailer's angle there; none to leave the trailer out
   * @return how many
   */
  int barredUnder(Pose2 pose, std::optional<float> hitch) const;

  /**
   * The cost layer's cell under a point.
   * @param point the point
   * @return its factor; infinite where it's barred
   */
  float cellAt(glm::vec2 point) const;

  /**
   * The cost layer's cell in its lattice, filled with its tile the first time
   * it's read.
   * @param c the cell, x and y in the lattice
   * @return its factor; infinite where it's barred
   */
  float cellAt(glm::ivec2 c) const;

  /**
   * The bits of every shape a way out of a touch can let off.
   * @param startIn the shapes it started against
   * @return one bit for each of the first 64
   */
  static uint64_t everyOf(std::span<const Overlap> startIn);

  /**
   * Ends a walk where it touched, naming what it touched when that's asked.
   * @param w the walk
   * @param was where the step that touched starts
   * @param at where it ends
   * @param hitchWas the trailer's angle at `was`
   * @param k the step's curvature
   * @param wantHit whether what it touched is asked for
   * @return false, always, for the walk to hand on
   */
  bool failed(Walk& w,
              Pose2 was,
              Pose2 at,
              float hitchWas,
              float k,
              bool wantHit) const;

  /**
   * groundAt() at the end of a motion, its footprint swept over the motion
   * kept off barred cells: each body looked at its middle, grown by its
   * points' travel (lookOf()), as clearBetween() looks for solids.
   * @param a where the motion starts
   * @param b where it ends, where the ground is priced
   * @param ha the trailer's angle at a; none to leave the trailer out
   * @param hb the trailer's angle at b; none to leave the trailer out
   * @param k the motion's largest curvature
   * @return the factor; infinite where barred
   */
  float groundOver(Pose2 a,
                   Pose2 b,
                   std::optional<float> ha,
                   std::optional<float> hb,
                   float k) const;

  /**
   * The inflation of one body standing at a pose: the most of its discs'.
   * @param body the body
   * @param pose where it stands
   * @return 0..1
   */
  float inflationOf(const CheckBody& body, Pose2 pose) const;

  /**
   * Which of `startIn` a shape is, if it's let off still.
   * @param startIn the shapes a way out started against
   * @param cleared which of them are let off no more
   * @param shape the shape
   * @return its index; -1 when it isn't one of them or is cleared
   */
  static int letOffIndex(std::span<const Overlap> startIn,
                         uint64_t cleared,
                         const Overlap& shape);

  /**
   * A motion looked at once: where the rig and its trailer stand at its
   * middle, and how far each body is grown to hold it everywhere over it.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @return the look
   */
  Look lookOf(Pose2 a, Pose2 b, float ha, float hb, float k) const;

  /**
   * The obstacles a check reads, leaving out some solids.
   * @param ignore the solids left out
   * @return the obstacles
   */
  Obstacles obstaclesOf(std::span<const uint64_t> ignore) const;

  /**
   * How much clear motion is left from a pose by the broad phase's
   * circumscribed circles alone, in metres any point of the rig may travel:
   * the clearance at each body's circle's middle less its radius and lean.
   * @param pose where the rig stands
   * @param hitch its trailer's angle there
   * @return metres; 0 or less near something
   */
  float openAround(Pose2 pose, float hitch) const;

  /**
   * Whether any of the rig's overhanging boxes' ground samples standing at a
   * pose is over a barred cell, so it pays CostCells::overhang; never with no
   * overhang price.
   * @param pose where the reference point stands
   * @return true when one is
   */
  bool overhangsOver(Pose2 pose) const;

  /** Lays groundAt()'s cell tiles over the plan's area for this rig's cost
   * layer and mode. */
  void readyTiles() const;

  /**
   * How far a body looked at in the middle of a motion is grown, along and
   * sideways in its own frame, so the look holds it everywhere over the
   * motion: half the motion's own reach each way, half the turn's swing of
   * its far points, and the arc's bow off its chord.
   * @param a where the motion starts
   * @param b where it ends
   * @param reachX metres along to the body's furthest end
   * @param reachY metres sideways to its furthest side
   * @param bow metres the arc bows off its chord
   * @return metres along and sideways
   */
  static glm::vec2
  swellOf(Pose2 a, Pose2 b, float reachX, float reachY, float bow);

  /**
   * Whether the rig's footprint swept over a motion meets a barred cell: its
   * boxes but the overhanging ones, and its trailer's when its angles are
   * given, each at the motion's middle grown by its points' travel
   * (lookOf()); looked over in halves where it meets one, down to a couple of
   * centimetres, where it's over one.
   * @param a where the motion starts
   * @param b where it ends; `a` itself for a pose
   * @param ha the trailer's angle at a; none to leave the trailer out
   * @param hb the trailer's angle at b; none to leave the trailer out
   * @param k the motion's largest curvature
   * @param depth how many times it's been halved already
   * @return true when it meets one
   */
  bool sweptBarred(Pose2 a,
                   Pose2 b,
                   std::optional<float> ha,
                   std::optional<float> hb,
                   float k,
                   int depth) const;

  /**
   * The look over a motion: each body at the motion's middle, grown along
   * and sideways by the most any of its points moves either side of it, by
   * the broad phase and then the exact test; looked over in halves where it
   * touches, down to a couple of centimetres, where it's a touch.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @param ignore the solids let off
   * @param depth how many times it's been halved already
   * @return what it touches; nothing when it's clear
   */
  std::optional<Hit> sweptHit(Pose2 a,
                              Pose2 b,
                              float ha,
                              float hb,
                              float k,
                              std::span<const uint64_t> ignore,
                              int depth) const;

  /**
   * The shapes a motion's look touches, as sweptHit() looks, for escapeStep():
   * a look that touches a shape not let off is looked over in halves.
   * @param a where the motion starts
   * @param b where it ends
   * @param ha the trailer's angle at a
   * @param hb the trailer's angle at b
   * @param k the motion's largest curvature
   * @param ignore the solids left out
   * @param startIn the shapes let off
   * @param cleared which of them are let off no more
   * @param out the shapes touched that are let off, added to
   * @param depth how many times it's been halved already
   * @param touched where a shape touched against the rule is named, if asked
   * @return false when it touches a shape it isn't let off
   */
  bool sweptOverlaps(Pose2 a,
                     Pose2 b,
                     float ha,
                     float hb,
                     float k,
                     std::span<const uint64_t> ignore,
                     std::span<const Overlap> startIn,
                     uint64_t cleared,
                     std::vector<Overlap>& out,
                     int depth,
                     std::optional<Hit>* touched) const;

  /**
   * A tile of the cost layer's cells, filled the first time it's asked for.
   * @param tile x and y in the lattice's tiles
   * @return its slot in the tile directory (CellTiles::at); -1 for a tile
   *   outside the plan's area
   */
  int32_t tileAt(glm::ivec2 tile) const;

  /**
   * Metres of travel of the rig's fastest point per metre the reference point
   * drives along a motion of curvature `k`, its trailer's included, the
   * trailer turning faster the further its angle is off straight.
   * @param k the motion's curvature
   * @param swing radians the trailer's angle is off straight at most over
   *   the motion
   * @return metres per metre, at least 1
   */
  float travelPerMetre(float k, float swing) const;

  /**
   * How many ground samples are over barred cells where the way starts,
   * worked out the first time it's needed.
   * @return the count
   */
  int wayBarred() const;

  /**
   * Whether the rig stood over barred cells where the way starts, any of its
   * samples or its footprint: getting off them, it's held to the escape rule
   * (groundAt()). Worked out the first time it's needed.
   * @return true when it did
   */
  bool wayOver() const;

  /** Its own body, in the mode it's driven in. */
  CheckBody m_body;
  /** The cost layer's cells, its costCells(). */
  CostCells m_cells;
  /** The ground samples of the boxes that don't overhang, and the reference
   * point. */
  std::vector<glm::vec2> m_footprint;
  /** The inflation by clearance, 256 steps from 0 to the room kept. */
  std::array<float, 256> m_inflation{};
  /** The ground samples of the overhanging boxes. */
  std::vector<glm::vec2> m_overhangs;
  /** Metres between the walk's prices: Tunables::cell, within 0.1 and 1. */
  float m_priceStep = 0.5f;
  /** Metres of room kept, Tunables::room, at least 0. */
  float m_room = 0.0f;
  /** Its thread's scratch. */
  std::unique_ptr<Scratch> m_scratch;
  /** Where startOf() was last asked from, and its trailer's angle. */
  mutable Pose2 m_startFrom;
  mutable float m_startHitch = 0.0f;
  /** The solids startOf() last left out. */
  mutable std::vector<uint64_t> m_startIgnore;
  /** startOf()'s last answer, null for standing clear. */
  mutable std::shared_ptr<const std::vector<Overlap>> m_startIn;
  /** Whether startOf() has been asked yet. */
  mutable bool m_startKnown = false;
  /** The trailer's ground samples, in its own axle's frame. */
  std::vector<glm::vec2> m_towSamples;
  /** Metres along its trailer's boxes to their furthest end, from its axle. */
  float m_towX = 0.0f;
  /** Metres sideways to its trailer's boxes' furthest side. */
  float m_towY = 0.0f;
  /** The trailer's body; none with no trailer. */
  std::optional<CheckBody> m_trailer;
  /** wayBarred()'s answer, once worked out. */
  mutable std::optional<int> m_wayBarred;
  /** wayOver()'s answer, once worked out. */
  mutable std::optional<bool> m_wayOver;
};

} // namespace sfs::nav::vehicle
