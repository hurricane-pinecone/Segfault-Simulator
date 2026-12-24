#pragma once

#include "engine/core/util/functionRef.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace sfs::nav::vehicle
{

/**
 * Continuous-curvature steering: the ways a car-like vehicle gets from one
 * pose to another with its wheel turned no faster than it can be, so the path
 * is drivable exactly as laid (curvature continuous wherever it moves; at a
 * cusp, standing, the wheel may be turned). The textbook construction:
 *
 * - CC turns (Fraichard & Scheuer, "From Reeds and Shepp's to
 *   continuous-curvature paths", IEEE T-RO 2004): a clothoid from straight up
 *   to full lock, an arc, a clothoid back. Every CC turn from a pose starts
 *   and ends on one circle (centre Omega, radius r) at an angle mu to it, so
 *   the paths are Dubins / Reeds-Shepp words over those circles.
 * - HC turns at cusps (Banzhaf et al., "From C-Steer to HC-Steer", 2017):
 *   ending (or starting) at a cusp the turn keeps full lock, the wheel turned
 *   standing; such an end lies on the arc's own circle (radius 1/kappa).
 *
 * Words: every Reeds-Shepp family, each solved in closed form over those
 * circles (Reeds and Shepp, "Optimal paths for a car that goes both forwards
 * and backwards", 1990; their CC and HC forms, Fraichard & Scheuer and
 * Banzhaf et al., as above). In one gear, forward or backing up all the way:
 * CSC and CCC. With cusps: C|C, C|C|C (the three-point turn), C|CC and CC|C,
 * CC|CC and C|CC|C (their two middle turns alike), C|C SC and CSC|C (the turn
 * on from the cusp a quarter turn, or as little more as its clothoid needs),
 * and C|C SC|C. Each comes back as the Segments it is, ending exactly at the
 * goal. Turns shorter than their clothoids allow (a few degrees) aren't CC
 * turns: those words are skipped, the search covering what's left.
 */
class Steering
{
public:
  /**
   * Where paths() hands each word as it's made, valid only for the call: the
   * word's segments, gone once it returns. A reference to the caller's
   * callable, so laying words allocates nothing, as a search pricing
   * thousands of them a second needs.
   */
  using Each = FunctionRef<void(std::span<const Segment>)>;

  /** Which words to try. */
  struct Words
  {
    /** Whether the words with cusps are laid, which needs both gears. */
    bool cusps = true;
    /** Whether the words driven forward all the way are laid. */
    bool forward = true;
    /** Whether the words backing all the way are laid. */
    bool reverse = true;
  };

  /**
   * Steering at a largest curvature and clothoid sharpness, its elementary
   * turn table made for it, which takes milliseconds.
   * @param kappa the largest curvature, 1/m
   * @param sigma the clothoids' sharpness: curvature gained per metre
   */
  Steering(float kappa, float sigma);

  /**
   * Steering at a largest curvature and clothoid sharpness, with its
   * elementary turn table made already, as a scene's plans share them.
   * @param kappa the largest curvature, 1/m
   * @param sigma the clothoids' sharpness: curvature gained per metre
   * @param elementary its table, elementaryTurns(kappa, sigma)
   */
  Steering(float kappa,
           float sigma,
           std::shared_ptr<const std::vector<float>> elementary);

  /**
   * The angle mu a pose on a CC turn's circle makes with it.
   * @return radians
   */
  inline float ccAngle() const { return m_ccAngle; }

  /**
   * The radius of the circle every CC turn from a pose starts and ends on.
   * @return metres
   */
  inline float ccRadius() const { return m_ccRadius; }

  /**
   * A clothoid's length, from straight to full lock.
   * @return metres
   */
  inline float clothoidLength() const { return m_kappa / m_sigma; }

  /**
   * The heading a clothoid turns through, from straight to full lock.
   * @return radians
   */
  inline float clothoidTurn() const { return m_clothoidTurn; }

  /**
   * The elementary turn table of a steering: for each deflection up to
   * 2 thetaC, in equal steps, the clothoids' length that ends the turn on the
   * CC circle, found by bisection.
   * @param kappa the largest curvature, 1/m
   * @param sigma the clothoids' sharpness: curvature gained per metre
   * @return the table
   */
  static std::vector<float> elementaryTurns(float kappa, float sigma);

  /**
   * The largest curvature.
   * @return 1/m
   */
  inline float kappa() const { return m_kappa; }

  /**
   * Every word it knows from one pose to another, each ending there exactly,
   * as vectors.
   * @param from where they start
   * @param to where they end
   * @param words which words to try
   * @return the words
   */
  std::vector<std::vector<Segment>>
  paths(Pose2 from, Pose2 to, const Words& words) const;

  /**
   * Every word it knows from one pose to another, each ending there exactly,
   * handed to `each` as it's made, in the same order as the vectors.
   * @param from where they start
   * @param to where they end
   * @param words which words to try
   * @param each given each word
   */
  void paths(Pose2 from, Pose2 to, const Words& words, Each each) const;

  /**
   * The clothoids' sharpness.
   * @return curvature gained per metre
   */
  inline float sigma() const { return m_sigma; }

  /**
   * One CC turn, its segments added to a list.
   * @param deflection radians it turns through, at least 0
   * @param sense +1 the motion turning anticlockwise, -1 clockwise
   * @param gear +1 forward, -1 backing
   * @param ccStart false for a start at full lock, a cusp's
   * @param ccEnd false for an end at full lock, a cusp's
   * @param out given the segments
   * @return false when it's too small for its clothoids
   */
  bool turn(float deflection,
            int sense,
            int gear,
            bool ccStart,
            bool ccEnd,
            std::vector<Segment>& out) const;

private:
  /** Which of a turn's ends a circle is round. */
  enum class End
  {
    /** A CC turn's start, on its CC circle. */
    Start,
    /** A CC turn's end, on its CC circle. */
    End,
    /** A full-lock end, at a cusp, on the arc's own circle. */
    Lock,
  };

  /** Where a word is and which way it moves. */
  struct Motion
  {
    /** The direction it moves in: its heading, or that and pi backing. */
    float d = 0.0f;
    /** Where it is. */
    glm::vec2 p{0.0f};
  };

  /**
   * The CCC words between two motions in one gear.
   * @param a where they start
   * @param b where they end
   * @param gear the gear
   * @param out given each word
   */
  void ccc(Motion a, Motion b, int gear, Each out) const;

  /**
   * The centre of the circle a turn's end lies on.
   * @param m the motion at that end
   * @param sense the turn's sense
   * @param end which end it is
   * @return the centre
   */
  glm::vec2 centre(Motion m, int sense, End end) const;

  /**
   * Where two circles meet.
   * @param c1 one's centre
   * @param r1 its radius
   * @param c2 the other's centre
   * @param r2 its radius
   * @param out given the points they meet at, the one left of c1 to c2 first
   * @return how many there are: 0 or 2
   */
  static int circlesMeet(glm::vec2 c1,
                         float r1,
                         glm::vec2 c2,
                         float r2,
                         std::array<glm::vec2, 2>& out);

  /**
   * The CSC words between two motions in one gear.
   * @param a where they start
   * @param b where they end
   * @param gear the gear
   * @param out given each word
   */
  void csc(Motion a, Motion b, int gear, Each out) const;

  /**
   * The C|CC|C words: a cusp either side of two turns of opposite senses
   * that turn alike.
   * @param a where they start
   * @param b where they end, its direction the first turn's gear's
   * @param gear the first and last turns' gear
   * @param out given each word
   */
  void cuspPairCusp(Motion a, Motion b, int gear, Each out) const;

  /**
   * The C|C SC|C words: a turn to a cusp, a turn on of a quarter turn (or as
   * little more as its clothoid needs), a straight, the same turn the other
   * end to a cusp, and a last turn.
   * @param a where they start
   * @param b where they end, its direction the first turn's gear's
   * @param gear the first and last turns' gear
   * @param out given each word
   */
  void cuspStraightCusp(Motion a, Motion b, int gear, Each out) const;

  /**
   * The C|CC words: a turn to a cusp, then two turns of opposite senses
   * backing the other way.
   * @param a where they start
   * @param b where they end, its direction the gear after the cusp's
   * @param gear the first turn's gear
   * @param out given each word
   */
  void cuspThenPair(Motion a, Motion b, int gear, Each out) const;

  /**
   * The C|C SC words: a turn to a cusp, then a turn on of a quarter turn (or
   * as little more as its clothoid needs), a straight and a last turn,
   * backing the other way.
   * @param a where they start
   * @param b where they end, its direction the gear after the cusp's
   * @param gear the first turn's gear
   * @param out given each word
   */
  void cuspThenStraight(Motion a, Motion b, int gear, Each out) const;

  /**
   * The direction a turn of a sense comes to a cusp in, its circle's centre
   * `from` and the next turn's `to`, each at full lock: the cusp is midway,
   * and the next turn sets off the other way, in the same sense.
   * @param from the turn's centre
   * @param to the next turn's centre
   * @param sense the turn's sense
   * @return the direction it moves in at the cusp
   */
  static float cuspTo(glm::vec2 from, glm::vec2 to, int sense);

  /**
   * The direction a CC turn of a sense ends in where the next turn, of the
   * other sense, begins with no cusp, their CC circles' centres `from` and
   * `to`.
   * @param from the turn's centre
   * @param to the next turn's centre
   * @param sense the turn's sense
   * @return the direction it moves in where they meet
   */
  float meetTo(glm::vec2 from, glm::vec2 to, int sense) const;

  /**
   * The CC|CC words: two turns of opposite senses, a cusp, and two more,
   * the two either side of the cusp turning alike.
   * @param a where they start
   * @param b where they end, its direction the gear after the cusp's
   * @param gear the gear before the cusp
   * @param out given each word
   */
  void pairCuspPair(Motion a, Motion b, int gear, Each out) const;

  /**
   * The straight from one circle to another: the vector between their
   * centres, laid in the straight's own frame, is (length + along, across).
   * @param between the vector from the first centre to the second
   * @param along metres along the straight it has besides its length
   * @param across metres across it, to its left
   * @param direction given the straight's direction
   * @param length given its length
   * @return false when there's no such straight, or it's shorter than none
   */
  static bool straightAcross(glm::vec2 between,
                             float along,
                             float across,
                             float& direction,
                             float& length);

  /**
   * The C|C|C words, the three-point turns.
   * @param a where they start
   * @param b where they end
   * @param gear the first and last turns' gear
   * @param out given each word
   */
  void threePoint(Motion a, Motion b, int gear, Each out) const;

  /**
   * The middle two of four circles in a chain whose two middle turns turn
   * alike: the chain's ends `side` from their neighbours and the middle two
   * `middle` apart, laid as a trapezoid with its middle side parallel to its
   * ends'.
   * @param first the first circle's centre
   * @param last the last circle's centre
   * @param side metres from each end circle to its neighbour
   * @param middle metres between the middle two
   * @param out given each way of laying them, the second and third centres
   * @return how many there are: 0 or 2
   */
  static int trapezoid(glm::vec2 first,
                       glm::vec2 last,
                       float side,
                       float middle,
                       std::array<std::array<glm::vec2, 2>, 2>& out);

  /**
   * One CC turn, its segments added to a word or a list (turn()).
   * @tparam Out anything with push_back(const Segment&)
   * @param deflection radians it turns through, at least 0
   * @param sense +1 the motion turning anticlockwise, -1 clockwise
   * @param gear +1 forward, -1 backing
   * @param ccStart false for a start at full lock, a cusp's
   * @param ccEnd false for an end at full lock, a cusp's
   * @param out given the segments
   * @return false when it's too small for its clothoids
   */
  template <class Out>
  bool turnInto(float deflection,
                int sense,
                int gear,
                bool ccStart,
                bool ccEnd,
                Out& out) const;

  /**
   * The C|C words: two turns of one sense meeting at a cusp, where their
   * circles touch.
   * @param a where they start
   * @param b where they end, its direction the gear after the cusp's
   * @param gear the first turn's gear
   * @param out given each word
   */
  void twoPoint(Motion a, Motion b, int gear, Each out) const;

  /** The angle mu a pose on the CC circle makes with it. */
  float m_ccAngle = 0.0f;
  /** The CC circle's radius, r. */
  float m_ccRadius = 0.0f;
  /** The heading a clothoid turns through, thetaC. */
  float m_clothoidTurn = 0.0f;
  /**
   * The clothoids' length of an elementary turn, by deflection from 0 to
   * 2 thetaC in equal steps.
   */
  std::shared_ptr<const std::vector<float>> m_elementary;
  /** The largest curvature. */
  float m_kappa = 0.0f;
  /** The full-lock arc's radius, 1 / kappa. */
  float m_lockRadius = 0.0f;
  /** The clothoids' sharpness. */
  float m_sigma = 0.0f;
};

/**
 * The share of its drawbar a trailer's angle is followed over at most
 * (hitchGrid()): RK4 over a step that short of the hitch's own length errs
 * by less than a float's rounding.
 */
constexpr float HITCH_SHARE = 0.1f;

/**
 * Metres at most between the points any trailer's angle is followed at
 * (hitchGrid()).
 */
constexpr float HITCH_STEP = 0.25f;

/** Metres: a trailer's least drawbar, as THE hitch model takes it. */
constexpr float LEAST_DRAWBAR = 0.1f;

/**
 * THE motion model's trailer along one segment: its angle on the hitch
 * followed over the segment's own grid, ceil(length / hitchGrid()) equal
 * steps, each at the step's mean curvature (hitchStep()). The angle at a grid
 * point, the segment's end among them, doesn't depend on how a walk steps
 * along the segment, so the search's motions and shots, every check and
 * price of a way and a path's samples (sample()) hold exactly one state for
 * the rig, its trailer's angle included. At a point between two grid points
 * it's stepped on from the one before, never carried on from. Backing a
 * trailer is unstable, so a state integrated any other way drifts from it.
 * Without a trailer the angle stays as it is.
 */
class TrailerAlong
{
public:
  /**
   * Starts at a segment's start.
   * @param trailer the trailer; null for none
   * @param seg the segment
   * @param hitch the trailer's angle where the segment starts
   */
  TrailerAlong(const Towed* trailer, const Segment& seg, float hitch);

  /**
   * The trailer's angle at the segment's end, the grid walked on to it.
   * @return radians
   */
  float end();

  /**
   * Walks on to the end of the `part`-th of `parts` equal parts of the
   * segment, handing each grid point it passes to `kept`, as a walk checks
   * the trailer's limits there.
   * @param part the part, from 1, never before the last asked
   * @param parts how many parts the segment is walked in
   * @param kept a bool(float was, float now) given the angle at the grid
   *   point before and at the one reached, false to stop
   * @return the angle there; nothing when `kept` stopped
   */
  template <typename F>
  std::optional<float> to(int part, int parts, F&& kept)
  {
    if (!m_trailer)
      return m_hitch;

    const int64_t want = static_cast<int64_t>(part) * m_steps;

    while ((m_at + 1) * parts <= want)
    {
      const float was = m_hitch;
      step();

      if (!kept(was, m_hitch))
        return std::nullopt;
    }

    if (m_at * parts == want)
      return m_hitch;

    return between(part, parts);
  }

private:
  /**
   * The angle at a point past the last grid point walked to, stepped on from
   * it.
   * @param part the point's part
   * @param parts how many parts the segment is walked in
   * @return radians
   */
  float between(int part, int parts) const;

  /** Walks on one grid step. */
  void step();

  /** The grid points walked to. */
  int64_t m_at = 0;
  /** The angle at the last grid point walked to. */
  float m_hitch = 0.0f;
  /** The segment. */
  Segment m_seg;
  /** Its grid's steps. */
  int64_t m_steps = 1;
  /** The trailer; null for none. */
  const Towed* m_trailer = nullptr;
};

/**
 * Where a segment from a pose gets to after some metres of it.
 * @param from where it starts
 * @param segment the segment
 * @param s metres along it
 * @return the pose there
 */
Pose2 advance(Pose2 from, const Segment& segment, float s);

/**
 * A laid way's steps as it's driven: from each point to the next (`along`
 * metres along the way, `gears` +1 forward, -1 backing up), the curvature that
 * turns it from one point's heading to the next's over the step, in the later
 * point's gear; a point repeated (a cusp: the same place twice) gives none.
 * THE form a way is checked in: the planner's final check of a path (its
 * samples), a lane trip's check of a stretch (its poses) and a game's check of
 * the points it drives (its look-ahead) all take it, so one way gets one
 * answer however it was laid.
 * @param poses the points' poses
 * @param along the points' metres along the way
 * @param gears the points' gears
 * @return the steps, as many as the points less one, less the cusps
 */
std::vector<Segment> drivenSteps(std::span<const Pose2> poses,
                                 std::span<const float> along,
                                 std::span<const int> gears);

/**
 * A path's samples' steps (drivenSteps()): the path as it's driven.
 * @param path the path, sampled
 * @return the steps
 */
std::vector<Segment> drivenSteps(const VehiclePath& path);

/**
 * The length of the shortest Dubins path between two poses (Dubins 1957):
 * forward only, arcs at radius `r` and straights, the curvature jumping
 * between them. A lower bound on every way forward at that radius or wider,
 * the continuous-curvature ones included. Closed form, over its six words
 * (Shkel and Lumelsky 2001).
 * @param from where it starts
 * @param to where it ends
 * @param r the turning radius, above 0
 * @return metres
 */
float dubinsLength(Pose2 from, Pose2 to, float r);

/**
 * Where segments from a pose end.
 * @param from where they start
 * @param segments the segments
 * @return the pose at their end
 */
Pose2 endOf(Pose2 from, std::span<const Segment> segments);

/**
 * Metres at most between the points THE hitch model follows a trailer's
 * angle at: the RK4 steps of hitchStep(), and the grid TrailerAlong lays
 * along a segment. A tenth of its drawbar (HITCH_SHARE), the hitch's own
 * length its angle settles over, and at most HITCH_STEP.
 * @param trailer the trailer
 * @return metres
 */
float hitchGrid(const Towed& trailer);

/**
 * A trailer's new angle on the hitch after its towing vehicle's reference
 * point has gone some way on a curvature: the off-axle hitch's kinematics,
 * integrated by RK4 in steps of at most hitchGrid(). Along a segment, THE
 * motion model follows it by TrailerAlong.
 * @param trailer the trailer
 * @param hitch its angle on the hitch before, radians
 * @param ds metres gone, below 0 backing
 * @param k the curvature driven
 * @return its angle after, radians
 */
float hitchStep(const Towed& trailer, float hitch, float ds, float k);

/**
 * How far the segments back up, all told.
 * @param segments the segments
 * @return metres
 */
float backingOf(std::span<const Segment> segments);

/**
 * The segments' length all told.
 * @param segments the segments
 * @return metres
 */
float lengthOf(std::span<const Segment> segments);

/**
 * The length of the shortest Reeds-Shepp path between two poses (Reeds and
 * Shepp 1990): either gear, arcs at radius `r` and straights, cusps free. A
 * lower bound on every way at that radius or wider in both gears. Closed
 * form, over the 48 words of its five families.
 * @param from where it starts
 * @param to where it ends
 * @param r the turning radius, above 0
 * @return metres
 */
float reedsSheppLength(Pose2 from, Pose2 to, float r);

/**
 * The same way driven the other way round, from its end to its start.
 * @param segments the way
 * @return the way reversed
 */
std::vector<Segment> reversed(std::span<const Segment> segments);

/**
 * Samples a path's segments from its start every `step` metres into its
 * points (positions, headings, curvature, gear, the trailer's angle), a point
 * at every segment's end too. Speeds are left for SpeedProfile. The trailer's
 * angle is THE motion model's (TrailerAlong), followed from the path's
 * startHitch, so the points hold the state the search had: bit for bit at
 * the grid's points (hitchGrid()) and every segment's end.
 * @param path the path, its points laid
 * @param step the most metres between points
 * @param trailer the trailer, whose angle is followed; null for none
 * @param leg the leg the points are on
 */
void sample(VehiclePath& path,
            float step,
            const Towed* trailer = nullptr,
            int leg = 0);

/**
 * The trailer's axle pose for the towing vehicle at a pose.
 * @param trailer the trailer
 * @param pose the towing vehicle's pose
 * @param hitch the trailer's angle on the hitch
 * @return the axle's pose
 */
Pose2 trailerPose(const Towed& trailer, Pose2 pose, float hitch);

} // namespace sfs::nav::vehicle
