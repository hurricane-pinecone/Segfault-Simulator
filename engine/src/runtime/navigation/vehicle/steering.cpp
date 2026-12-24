#include "engine/runtime/navigation/vehicle/steering.h"

#include "engine/core/logger/logger.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** Metres: the longest of the Gauss pieces a clothoid is integrated over. */
constexpr float CLOTHOID_STEP = 0.25f;
/** A quarter turn, in radians. */
constexpr float HALF_PI = 0.5f * PI;
/**
 * Radians of half an arc's turn below which its chord's share of its length
 * is taken by the series, sin(x) / x = 1 - x^2 / 6, exact in a float there.
 */
constexpr float SMALL_TURN = 1.0e-3f;
/**
 * Radians up to which turnedBy() turns by the sine's and cosine's series,
 * exact in a float there: their first term left out is under 2e-12.
 */
constexpr float SERIES_TURN = 0.3f;
/**
 * Metres two full-lock circles may be off touching for a C|C word between
 * them: a word through a single cusp only exists where they touch.
 */
constexpr float TOUCHING = 1.0e-3f;
/** The samples of a steering's elementary turn table, past its first. */
constexpr int ELEMENTARY_SAMPLES = 64;

/** The most segments a word has: a CC|CC's ten, with room to spare. */
constexpr std::size_t WORD_MOST = 12;

/** An angle's sine and cosine. */
struct SinCos
{
  /** Its cosine. */
  float c = 1.0f;
  /** Its sine. */
  float s = 0.0f;
};

/**
 * A word being laid: its segments in place, at most a CC|CC's ten, never on
 * the heap.
 */
struct Word
{
  /**
   * Whether it has no segments yet.
   * @return true when it's empty
   */
  bool empty() const { return n == 0; }

  /**
   * Its first segment, of a word that isn't empty.
   * @return the segment
   */
  const Segment& front() const { return s[0]; }

  /**
   * Adds a segment at its end; past its room the segment is dropped, and
   * that's logged, as the word is wrong.
   * @param x the segment
   */
  void push_back(const Segment& x)
  {
    if (n < s.size())
    {
      s[n++] = x;
      return;
    }

    LOG_ERROR("Navigation: a steering word has more than " +
              std::to_string(WORD_MOST) + " segments; the rest are dropped");
  }

  /**
   * Its segments so far.
   * @return the segments, valid while the word is
   */
  std::span<const Segment> view() const { return {s.data(), n}; }

  /** How many of `s` are laid. */
  std::size_t n = 0;
  /** The segments, the first `n` laid. */
  std::array<Segment, WORD_MOST> s;
};

/** A point of a way as drivenSteps() reads it. */
struct DrivenPoint
{
  /** Metres along the way. */
  float along = 0.0f;
  /** Its gear: below 0 backing. */
  int gear = 1;
  /** Where it is. */
  Pose2 pose;
};

/** Below this a closed-form path's parameter counts as 0 (Reeds-Shepp). */
constexpr double RS_ZERO = 1e-10;

/** Pi, to the closed forms' double precision. */
constexpr double RS_PI = 3.14159265358979323846;

/**
 * The sine and cosine of an angle a little further round than one whose
 * sine and cosine are known, by the angle sum: the RK4 stages of
 * hitchStep() are a hair off its step's start, so one sine and cosine a step
 * stand for the four.
 * @param at the known angle's
 * @param by radians further round
 * @return the further angle's
 */
SinCos turnedBy(SinCos at, float by)
{
  float c = 0.0f;
  float s = 0.0f;

  if (std::abs(by) <= SERIES_TURN)
  {
    const float b2 = by * by;
    c = 1.0f - b2 * (1.0f / 2.0f -
                     b2 * (1.0f / 24.0f -
                           b2 * (1.0f / 720.0f - b2 * (1.0f / 40320.0f))));
    s = by * (1.0f - b2 * (1.0f / 6.0f -
                           b2 * (1.0f / 120.0f -
                                 b2 * (1.0f / 5040.0f - b2 / 362880.0f))));
  }
  else
  {
    c = std::cos(by);
    s = std::sin(by);
  }

  return {.c = at.c * c - at.s * s, .s = at.s * c + at.c * s};
}

/**
 * The direction a vector points, in radians from +x.
 * @param v the vector
 * @return the angle, in [-pi, pi]
 */
float angleOf(glm::vec2 v) { return std::atan2(v.y, v.x); }

/**
 * An angle turned in `sense` from `from` to `to`; a hair short of a whole turn
 * counts as none.
 * @param from the heading it turns from, radians
 * @param to the heading it turns to, radians
 * @param sense 1 turning left, -1 turning right
 * @return radians, in [0, 2 pi)
 */
float turned(float from, float to, int sense)
{
  const float d =
      math::wrapAnglePositive(static_cast<float>(sense) * (to - from));
  return d > TWO_PI - 1.0e-4f ? 0.0f : d;
}

/**
 * drivenSteps() over points read one by one, so a path's own points need no
 * copying into lists first.
 * @param n how many points there are
 * @param pointAt a DrivenPoint(std::size_t) giving each point
 * @return the steps
 */
template <typename PointAt>
std::vector<Segment> stepsBetween(std::size_t n, PointAt&& pointAt)
{
  std::vector<Segment> out;

  if (n < 2)
    return out;

  out.reserve(n - 1);
  DrivenPoint last = pointAt(0);

  for (std::size_t k = 1; k < n; ++k)
  {
    const DrivenPoint next = pointAt(k);
    const float ds = next.along - last.along;
    const float turn = math::wrapAngle(next.pose.heading - last.pose.heading);
    last = next;

    // A stop to change direction is the same point again.
    if (ds < 1.0e-5f)
      continue;

    const int gear = next.gear < 0 ? -1 : 1;
    const float k0 = turn / (static_cast<float>(gear) * ds);
    out.push_back({gear, ds, k0, k0});
  }

  return out;
}

/**
 * An angle wrapped to [0, 2 pi).
 * @param a radians
 * @return radians
 */
double mod2pi(double a)
{
  const double twoPi = 2.0 * RS_PI;
  const double m = std::fmod(a, twoPi);
  return m < 0.0 ? m + twoPi : m;
}

/**
 * An angle wrapped to about [-pi, pi], as Reeds and Shepp's closed forms
 * take their parameters.
 * @param a radians
 * @return radians
 */
double wrapPi(double a)
{
  double v = std::fmod(a, 2.0 * RS_PI);

  if (v < -RS_PI)
    v += 2.0 * RS_PI;
  else if (v > RS_PI)
    v -= 2.0 * RS_PI;

  return v;
}

/**
 * A point in polar form.
 * @param x along
 * @param y across
 * @param r given its distance from the origin
 * @param theta given its angle
 */
void polar(double x, double y, double& r, double& theta)
{
  r = std::sqrt(x * x + y * y);
  theta = std::atan2(y, x);
}

/**
 * The tau and omega of Reeds and Shepp's CCCC words.
 * @param u the middle turns' parameter
 * @param v the other middle turn's
 * @param xi the goal's x, moved as the family takes it
 * @param eta its y, moved likewise
 * @param phi its heading
 * @param tau given the first turn
 * @param omega given the last
 */
void tauOmega(double u,
              double v,
              double xi,
              double eta,
              double phi,
              double& tau,
              double& omega)
{
  const double delta = wrapPi(u - v);
  const double a = std::sin(u) - std::sin(delta);
  const double b = std::cos(u) - std::cos(delta) - 1.0;
  const double t1 = std::atan2(eta * a - xi * b, xi * a + eta * b);
  const double t2 = 2.0 * (std::cos(delta) - std::cos(v) - std::cos(u)) + 3.0;
  tau = t2 < 0.0 ? wrapPi(t1 + RS_PI) : wrapPi(t1);
  omega = wrapPi(tau - u + v - phi);
}

/** Reeds and Shepp's L+S+L+, its length in turning radii, or none. */
std::optional<double> lpSpLp(double x, double y, double phi)
{
  double u = 0.0;
  double t = 0.0;
  polar(x - std::sin(phi), y - 1.0 + std::cos(phi), u, t);

  if (t < -RS_ZERO)
    return std::nullopt;

  const double v = wrapPi(phi - t);

  if (v < -RS_ZERO)
    return std::nullopt;

  return std::abs(t) + std::abs(u) + std::abs(v);
}

/** Reeds and Shepp's L+S+R+. */
std::optional<double> lpSpRp(double x, double y, double phi)
{
  double u1 = 0.0;
  double t1 = 0.0;
  polar(x + std::sin(phi), y - 1.0 - std::cos(phi), u1, t1);
  u1 = u1 * u1;

  if (u1 < 4.0)
    return std::nullopt;

  const double u = std::sqrt(u1 - 4.0);
  const double t = wrapPi(t1 + std::atan2(2.0, u));
  const double v = wrapPi(t - phi);

  if (t < -RS_ZERO || v < -RS_ZERO)
    return std::nullopt;

  return std::abs(t) + std::abs(u) + std::abs(v);
}

/** Reeds and Shepp's L+R-L. */
std::optional<double> lpRmL(double x, double y, double phi)
{
  const double xi = x - std::sin(phi);
  const double eta = y - 1.0 + std::cos(phi);
  double u1 = 0.0;
  double theta = 0.0;
  polar(xi, eta, u1, theta);

  if (u1 > 4.0)
    return std::nullopt;

  const double u = -2.0 * std::asin(0.25 * u1);
  const double t = wrapPi(theta + 0.5 * u + RS_PI);
  const double v = wrapPi(phi - t + u);

  if (t < -RS_ZERO || u > RS_ZERO)
    return std::nullopt;

  return std::abs(t) + std::abs(u) + std::abs(v);
}

/** Reeds and Shepp's L+R+L-R-. */
std::optional<double> lpRupLumRm(double x, double y, double phi)
{
  const double xi = x + std::sin(phi);
  const double eta = y - 1.0 - std::cos(phi);
  const double rho = 0.25 * (2.0 + std::sqrt(xi * xi + eta * eta));

  if (rho > 1.0)
    return std::nullopt;

  const double u = std::acos(rho);
  double t = 0.0;
  double v = 0.0;
  tauOmega(u, -u, xi, eta, phi, t, v);

  if (t < -RS_ZERO || v > RS_ZERO)
    return std::nullopt;

  return std::abs(t) + 2.0 * std::abs(u) + std::abs(v);
}

/** Reeds and Shepp's L+R-L-R+. */
std::optional<double> lpRumLumRp(double x, double y, double phi)
{
  const double xi = x + std::sin(phi);
  const double eta = y - 1.0 - std::cos(phi);
  const double rho = (20.0 - xi * xi - eta * eta) / 16.0;

  if (rho < 0.0 || rho > 1.0)
    return std::nullopt;

  const double u = -std::acos(rho);

  if (u < -0.5 * RS_PI)
    return std::nullopt;

  double t = 0.0;
  double v = 0.0;
  tauOmega(u, u, xi, eta, phi, t, v);

  if (t < -RS_ZERO || v < -RS_ZERO)
    return std::nullopt;

  return std::abs(t) + 2.0 * std::abs(u) + std::abs(v);
}

/** Reeds and Shepp's L+R-S-L-. */
std::optional<double> lpRmSmLm(double x, double y, double phi)
{
  const double xi = x - std::sin(phi);
  const double eta = y - 1.0 + std::cos(phi);
  double rho = 0.0;
  double theta = 0.0;
  polar(xi, eta, rho, theta);

  if (rho < 2.0)
    return std::nullopt;

  const double r = std::sqrt(rho * rho - 4.0);
  const double u = 2.0 - r;
  const double t = wrapPi(theta + std::atan2(r, -2.0));
  const double v = wrapPi(phi - 0.5 * RS_PI - t);

  if (t < -RS_ZERO || u > RS_ZERO || v > RS_ZERO)
    return std::nullopt;

  return std::abs(t) + std::abs(u) + std::abs(v) + 0.5 * RS_PI;
}

/** Reeds and Shepp's L+R-S-R-. */
std::optional<double> lpRmSmRm(double x, double y, double phi)
{
  const double xi = x + std::sin(phi);
  const double eta = y - 1.0 - std::cos(phi);
  double rho = 0.0;
  double theta = 0.0;
  polar(-eta, xi, rho, theta);

  if (rho < 2.0)
    return std::nullopt;

  const double t = theta;
  const double u = 2.0 - rho;
  const double v = wrapPi(t + 0.5 * RS_PI - phi);

  if (t < -RS_ZERO || u > RS_ZERO || v > RS_ZERO)
    return std::nullopt;

  return std::abs(t) + std::abs(u) + std::abs(v) + 0.5 * RS_PI;
}

/** Reeds and Shepp's L+R-S-L-R+. */
std::optional<double> lpRmSLmRp(double x, double y, double phi)
{
  const double xi = x + std::sin(phi);
  const double eta = y - 1.0 - std::cos(phi);
  double rho = 0.0;
  double theta = 0.0;
  polar(xi, eta, rho, theta);

  if (rho < 2.0)
    return std::nullopt;

  const double u = 4.0 - std::sqrt(rho * rho - 4.0);

  if (u > RS_ZERO)
    return std::nullopt;

  const double t = wrapPi(
      std::atan2((4.0 - u) * xi - 2.0 * eta, -2.0 * xi + (u - 4.0) * eta));
  const double v = wrapPi(t - phi);

  if (t < -RS_ZERO || v < -RS_ZERO)
    return std::nullopt;

  return std::abs(t) + std::abs(u) + std::abs(v) + RS_PI;
}

/**
 * The least of a Reeds-Shepp family's word over its four symmetries: as
 * given, time-flipped, reflected, and both.
 * @param word the word, its length in radii or none
 * @param x the goal's x in radii, the start at the origin facing +x
 * @param y its y
 * @param phi its heading
 * @param best the least so far, lowered
 */
template <typename Word>
void leastOfFour(Word&& word, double x, double y, double phi, double& best)
{
  for (const auto& [sx, sy, sp] : {std::array{1.0, 1.0, 1.0},
                                   std::array{-1.0, 1.0, -1.0},
                                   std::array{1.0, -1.0, -1.0},
                                   std::array{-1.0, -1.0, 1.0}})
    if (const std::optional<double> l = word(sx * x, sy * y, sp * phi))
      best = std::min(best, *l);
}

} // namespace

Steering::Steering(float kappa, float sigma)
    : Steering(kappa,
               sigma,
               std::make_shared<const std::vector<float>>(
                   elementaryTurns(kappa, sigma)))
{
}

Steering::Steering(float kappa,
                   float sigma,
                   std::shared_ptr<const std::vector<float>> elementary)
    : m_elementary(std::move(elementary)), m_kappa(std::max(kappa, 1.0e-4f)),
      m_sigma(std::max(sigma, 1.0e-4f))
{
  const float lc = m_kappa / m_sigma;
  m_clothoidTurn = 0.5f * m_kappa * lc;
  const Pose2 c = advance({}, {1, lc, 0.0f, m_kappa}, lc);
  // The arc's centre seen from the clothoid's start, +x along and +y left.
  const glm::vec2 omega{c.position.x - std::sin(m_clothoidTurn) / m_kappa,
                        c.position.y + std::cos(m_clothoidTurn) / m_kappa};
  m_ccRadius = glm::length(omega);
  m_ccAngle = std::atan2(omega.x, omega.y);
  m_lockRadius = 1.0f / m_kappa;
}

std::vector<float> Steering::elementaryTurns(float kappa, float sigma)
{
  // Elementary turns, smaller than the clothoids allow: for each deflection
  // up to 2 thetaC, the clothoids' length that ends the turn on the CC
  // circle, interpolated by turnInto().
  const Steering at(kappa, sigma, nullptr);
  const float lc = at.m_kappa / at.m_sigma;
  const Pose2 c = advance({}, {1, lc, 0.0f, at.m_kappa}, lc);
  const glm::vec2 omega{
      c.position.x - std::sin(at.m_clothoidTurn) / at.m_kappa,
      c.position.y + std::cos(at.m_clothoidTurn) / at.m_kappa};
  std::vector<float> out(ELEMENTARY_SAMPLES + 1);
  out[0] = at.m_ccRadius * std::sin(at.m_ccAngle);

  for (int n = 1; n <= ELEMENTARY_SAMPLES; ++n)
  {
    const float d =
        2.0f * at.m_clothoidTurn * static_cast<float>(n) / ELEMENTARY_SAMPLES;
    const auto miss = [&](float l)
    {
      const float k = d / l;
      const Pose2 a = advance({}, {1, l, 0.0f, k}, l);
      const Pose2 b = advance(a, {1, l, k, 0.0f}, l);
      return glm::length(b.position - omega) - at.m_ccRadius;
    };
    float lo = 1.0e-3f;
    float hi = 2.0f * at.m_ccRadius;

    for (int i = 0; i < 40; ++i)
    {
      const float mid = 0.5f * (lo + hi);

      if ((miss(mid) < 0.0f) == (miss(lo) < 0.0f))
        lo = mid;
      else
        hi = mid;
    }

    out[static_cast<std::size_t>(n)] = 0.5f * (lo + hi);
  }

  return out;
}

std::vector<std::vector<Segment>>
Steering::paths(Pose2 from, Pose2 to, const Words& words) const
{
  std::vector<std::vector<Segment>> out;
  paths(from,
        to,
        words,
        [&](std::span<const Segment> w)
        { out.emplace_back(w.begin(), w.end()); });
  return out;
}

void Steering::paths(Pose2 from, Pose2 to, const Words& words, Each each) const
{
  const auto motion = [](Pose2 p, int gear) {
    return Motion{.d = gear > 0 ? p.heading : p.heading + PI, .p = p.position};
  };
  // A family whose mirror in time is another (C|CC and CC|C, C|CSC and
  // CSC|C) is laid once each way: from the goal back to the start, then driven
  // the other way round.
  const auto backwards = [&](std::span<const Segment> w)
  {
    Word r;

    for (auto it = w.rbegin(); it != w.rend(); ++it)
      r.push_back({-it->gear, it->length, it->k1, it->k0});

    each(r.view());
  };

  for (int gear : {1, -1})
  {
    if ((gear > 0 && !words.forward) || (gear < 0 && !words.reverse))
      continue;

    csc(motion(from, gear), motion(to, gear), gear, each);
    ccc(motion(from, gear), motion(to, gear), gear, each);
  }

  if (!words.cusps)
    return;

  for (int gear : {1, -1})
  {
    const Motion a = motion(from, gear);
    const Motion aOther = motion(from, -gear);
    const Motion b = motion(to, gear);
    const Motion bOther = motion(to, -gear);
    twoPoint(a, bOther, gear, each);
    threePoint(a, b, gear, each);
    cuspThenPair(a, bOther, gear, each);
    cuspThenPair(b, aOther, gear, backwards);
    pairCuspPair(a, bOther, gear, each);
    cuspPairCusp(a, b, gear, each);
    cuspThenStraight(a, bOther, gear, each);
    cuspThenStraight(b, aOther, gear, backwards);
    cuspStraightCusp(a, b, gear, each);
  }
}

bool Steering::turn(float deflection,
                    int sense,
                    int gear,
                    bool ccStart,
                    bool ccEnd,
                    std::vector<Segment>& out) const
{
  return turnInto(deflection, sense, gear, ccStart, ccEnd, out);
}

void Steering::ccc(Motion a, Motion b, int gear, Each out) const
{
  // Two CC turns meeting have their centres 2 r apart.
  const float l = 2.0f * m_ccRadius;
  std::array<glm::vec2, 2> middles;

  for (int s : {1, -1})
  {
    const glm::vec2 o1 = centre(a, s, End::Start);
    const glm::vec2 o3 = centre(b, s, End::End);
    const int n = circlesMeet(o1, l, o3, l, middles);

    for (int k = 0; k < n; ++k)
    {
      const float d1 = meetTo(o1, middles[k], s);
      const float d2 = meetTo(middles[k], o3, -s);
      Word w;

      if (turnInto(turned(a.d, d1, s), s, gear, true, true, w) &&
          turnInto(turned(d1, d2, -s), -s, gear, true, true, w) &&
          turnInto(turned(d2, b.d, s), s, gear, true, true, w))
        out(w.view());
    }
  }
}

glm::vec2 Steering::centre(Motion m, int sense, End end) const
{
  // Seen from its centre, a turn's start is at direction - sense (pi/2 + mu)
  // and its end at direction - sense (pi/2 - mu), on the CC circle of radius
  // r; a full-lock end is at direction - sense pi/2, on the arc's of radius
  // 1/kappa.
  const float rho = end == End::Lock ? m_lockRadius : m_ccRadius;
  const float startNu = end == End::Start ? m_ccAngle : 0.0f;
  const float nu = end == End::End ? -m_ccAngle : startNu;
  return m.p - rho * math::directionOf(m.d - static_cast<float>(sense) *
                                                 (HALF_PI + nu));
}

int Steering::circlesMeet(glm::vec2 c1,
                          float r1,
                          glm::vec2 c2,
                          float r2,
                          std::array<glm::vec2, 2>& out)
{
  const glm::vec2 v = c2 - c1;
  const float d = glm::length(v);

  if (d < 1.0e-6f || d > r1 + r2 || d < std::abs(r1 - r2))
    return 0;

  const float along = (r1 * r1 - r2 * r2 + d * d) / (2.0f * d);
  const float h = std::sqrt(std::max(r1 * r1 - along * along, 0.0f));
  const glm::vec2 u = v / d;
  const glm::vec2 mid = c1 + along * u;
  const glm::vec2 left = math::leftOf(u);
  out = {mid + h * left, mid - h * left};
  return 2;
}

void Steering::csc(Motion a, Motion b, int gear, Each out) const
{
  // Between the circles, the straight's ends: turned to the straight's way,
  // Omega2 - Omega1 is (L + 2 r sin mu, r cos mu (s2 - s1)).
  const float side = 2.0f * m_ccRadius * std::cos(m_ccAngle);
  const float along = 2.0f * m_ccRadius * std::sin(m_ccAngle);

  for (int s1 : {1, -1})
    for (int s2 : {1, -1})
    {
      const glm::vec2 o1 = centre(a, s1, End::Start);
      const glm::vec2 o2 = centre(b, s2, End::End);
      const float across = s1 == s2 ? 0.0f : static_cast<float>(s2) * side;
      float d = 0.0f;
      float length = 0.0f;

      if (!straightAcross(o2 - o1, along, across, d, length))
        continue;

      Word w;

      if (!turnInto(turned(a.d, d, s1), s1, gear, true, true, w))
        continue;

      if (length > 1.0e-5f)
        w.push_back({gear, length, 0.0f, 0.0f});

      if (!turnInto(turned(d, b.d, s2), s2, gear, true, true, w))
        continue;

      out(w.view());
    }
}

void Steering::cuspPairCusp(Motion a, Motion b, int gear, Each out) const
{
  std::array<std::array<glm::vec2, 2>, 2> middles;

  for (int s : {1, -1})
  {
    const glm::vec2 o1 = centre(a, s, End::Start);
    const glm::vec2 o4 = centre(b, -s, End::End);
    const int n =
        trapezoid(o1, o4, 2.0f * m_lockRadius, 2.0f * m_ccRadius, middles);

    for (int k = 0; k < n; ++k)
    {
      const auto& [o2, o3] = middles[k];
      const float c1 = cuspTo(o1, o2, s);
      const float meet = meetTo(o2, o3, s);
      const float c2 = cuspTo(o3, o4, -s);
      Word w;

      if (turnInto(turned(a.d, c1, s), s, gear, true, false, w) &&
          turnInto(turned(c1 + PI, meet, s), s, -gear, false, true, w) &&
          turnInto(turned(meet, c2, -s), -s, -gear, true, false, w) &&
          turnInto(turned(c2 + PI, b.d, -s), -s, gear, false, true, w))
        out(w.view());
    }
  }
}

void Steering::cuspStraightCusp(Motion a, Motion b, int gear, Each out) const
{
  // The turns either side of the straight turn a quarter turn, or the
  // clothoid's turn where that's more; alpha is what they turn past a
  // quarter. Each cusp's two circles lie 2 / kappa apart along the straight's
  // way turned by alpha, so laid in the straight's frame the first circle to
  // the last is (4 cos(alpha) / kappa + L + 2 r sin mu, the sideways rest).
  const float alpha = std::max(HALF_PI, m_clothoidTurn) - HALF_PI;
  const float link = 2.0f * m_lockRadius;
  const float side = 2.0f * m_ccRadius * std::cos(m_ccAngle);
  const float along = 2.0f * m_ccRadius * std::sin(m_ccAngle);

  for (int s1 : {1, -1})
    for (int s2 : {1, -1})
    {
      const glm::vec2 o1 = centre(a, s1, End::Start);
      const glm::vec2 o4 = centre(b, s2, End::End);
      const float across = (s1 == s2 ? 0.0f : static_cast<float>(s2) * side) +
                           link * std::sin(alpha) * static_cast<float>(s2 - s1);
      float d = 0.0f;
      float length = 0.0f;

      if (!straightAcross(o4 - o1,
                          2.0f * link * std::cos(alpha) + along,
                          across,
                          d,
                          length))
        continue;

      const glm::vec2 o2 =
          o1 + link * math::directionOf(d - static_cast<float>(s1) * alpha);
      const glm::vec2 o3 =
          o4 - link * math::directionOf(d + static_cast<float>(s2) * alpha);
      const float c1 = cuspTo(o1, o2, s1);
      const float c2 = cuspTo(o3, o4, s2);
      Word w;

      if (!turnInto(turned(a.d, c1, s1), s1, gear, true, false, w) ||
          !turnInto(turned(c1 + PI, d, s1), s1, -gear, false, true, w))
        continue;

      if (length > 1.0e-5f)
        w.push_back({-gear, length, 0.0f, 0.0f});

      if (turnInto(turned(d, c2, s2), s2, -gear, true, false, w) &&
          turnInto(turned(c2 + PI, b.d, s2), s2, gear, false, true, w))
        out(w.view());
    }
}

void Steering::cuspThenPair(Motion a, Motion b, int gear, Each out) const
{
  std::array<glm::vec2, 2> middles;

  for (int s : {1, -1})
  {
    const glm::vec2 o1 = centre(a, s, End::Start);
    const glm::vec2 o3 = centre(b, -s, End::End);
    const int n =
        circlesMeet(o1, 2.0f * m_lockRadius, o3, 2.0f * m_ccRadius, middles);

    for (int k = 0; k < n; ++k)
    {
      const float c = cuspTo(o1, middles[k], s);
      const float meet = meetTo(middles[k], o3, s);
      Word w;

      if (turnInto(turned(a.d, c, s), s, gear, true, false, w) &&
          turnInto(turned(c + PI, meet, s), s, -gear, false, true, w) &&
          turnInto(turned(meet, b.d, -s), -s, -gear, true, true, w))
        out(w.view());
    }
  }
}

void Steering::cuspThenStraight(Motion a, Motion b, int gear, Each out) const
{
  // The turn on from the cusp turns a quarter turn, or the clothoid's turn
  // where that's more; alpha is what it turns past a quarter. The cusp's two
  // circles lie 2 / kappa apart along the straight's way turned by alpha, so
  // laid in the straight's frame the first circle to the last is
  // (2 cos(alpha) / kappa + L + 2 r sin mu, the sideways rest).
  const float alpha = std::max(HALF_PI, m_clothoidTurn) - HALF_PI;
  const float link = 2.0f * m_lockRadius;
  const float side = 2.0f * m_ccRadius * std::cos(m_ccAngle);
  const float along = 2.0f * m_ccRadius * std::sin(m_ccAngle);

  for (int s1 : {1, -1})
    for (int s2 : {1, -1})
    {
      const glm::vec2 o1 = centre(a, s1, End::Start);
      const glm::vec2 o3 = centre(b, s2, End::End);
      const float across = (s1 == s2 ? 0.0f : static_cast<float>(s2) * side) -
                           link * std::sin(alpha) * static_cast<float>(s1);
      float d = 0.0f;
      float length = 0.0f;

      if (!straightAcross(
              o3 - o1, link * std::cos(alpha) + along, across, d, length))
        continue;

      const glm::vec2 o2 =
          o1 + link * math::directionOf(d - static_cast<float>(s1) * alpha);
      const float c = cuspTo(o1, o2, s1);
      Word w;

      if (!turnInto(turned(a.d, c, s1), s1, gear, true, false, w) ||
          !turnInto(turned(c + PI, d, s1), s1, -gear, false, true, w))
        continue;

      if (length > 1.0e-5f)
        w.push_back({-gear, length, 0.0f, 0.0f});

      if (turnInto(turned(d, b.d, s2), s2, -gear, true, true, w))
        out(w.view());
    }
}

float Steering::cuspTo(glm::vec2 from, glm::vec2 to, int sense)
{
  return angleOf(to - from) + static_cast<float>(sense) * HALF_PI;
}

float Steering::meetTo(glm::vec2 from, glm::vec2 to, int sense) const
{
  return angleOf(to - from) + static_cast<float>(sense) * (HALF_PI - m_ccAngle);
}

void Steering::pairCuspPair(Motion a, Motion b, int gear, Each out) const
{
  std::array<std::array<glm::vec2, 2>, 2> middles;

  for (int s : {1, -1})
  {
    const glm::vec2 o1 = centre(a, s, End::Start);
    const glm::vec2 o4 = centre(b, s, End::End);
    const int n =
        trapezoid(o1, o4, 2.0f * m_ccRadius, 2.0f * m_lockRadius, middles);

    for (int k = 0; k < n; ++k)
    {
      const auto& [o2, o3] = middles[k];
      const float m1 = meetTo(o1, o2, s);
      const float c = cuspTo(o2, o3, -s);
      const float m3 = meetTo(o3, o4, -s);
      Word w;

      if (turnInto(turned(a.d, m1, s), s, gear, true, true, w) &&
          turnInto(turned(m1, c, -s), -s, gear, true, false, w) &&
          turnInto(turned(c + PI, m3, -s), -s, -gear, false, true, w) &&
          turnInto(turned(m3, b.d, s), s, -gear, true, true, w))
        out(w.view());
    }
  }
}

bool Steering::straightAcross(glm::vec2 between,
                              float along,
                              float across,
                              float& direction,
                              float& length)
{
  const float dist2 = glm::dot(between, between);

  if (dist2 < 1.0e-12f || dist2 < across * across)
    return false;

  const float x = std::sqrt(std::max(dist2 - across * across, 0.0f));
  direction = angleOf(between) - std::atan2(across, x);
  length = x - along;
  return length >= -1.0e-5f;
}

void Steering::threePoint(Motion a, Motion b, int gear, Each out) const
{
  const float l = 2.0f * m_lockRadius;
  std::array<glm::vec2, 2> middles;

  for (int s : {1, -1})
  {
    const glm::vec2 o1 = centre(a, s, End::Start);
    const glm::vec2 o3 = centre(b, s, End::End);
    const int n = circlesMeet(o1, l, o3, l, middles);

    for (int k = 0; k < n; ++k)
    {
      const float c1 = cuspTo(o1, middles[k], s);
      const float c2 = cuspTo(middles[k], o3, s);
      Word w;

      if (turnInto(turned(a.d, c1, s), s, gear, true, false, w) &&
          turnInto(turned(c1 + PI, c2, s), s, -gear, false, false, w) &&
          turnInto(turned(c2 + PI, b.d, s), s, gear, false, true, w))
        out(w.view());
    }
  }
}

int Steering::trapezoid(glm::vec2 first,
                        glm::vec2 last,
                        float side,
                        float middle,
                        std::array<std::array<glm::vec2, 2>, 2>& out)
{
  const glm::vec2 v = last - first;
  const float d = glm::length(v);

  if (d < 1.0e-6f)
    return 0;

  // The middle side is parallel to first-to-last, the trapezoid symmetric
  // about the perpendicular through its middle.
  const float x = 0.5f * (d - middle);
  const float h2 = side * side - x * x;

  if (h2 < 0.0f)
    return 0;

  const glm::vec2 u = v / d;
  const glm::vec2 left = std::sqrt(h2) * math::leftOf(u);
  out = {std::array<glm::vec2, 2>{first + x * u + left, last - x * u + left},
         std::array<glm::vec2, 2>{first + x * u - left, last - x * u - left}};
  return 2;
}

template <class Out>
bool Steering::turnInto(float deflection,
                        int sense,
                        int gear,
                        bool ccStart,
                        bool ccEnd,
                        Out& out) const
{
  const float need = (static_cast<float>(ccStart) + static_cast<float>(ccEnd)) *
                     m_clothoidTurn;

  // Cusp to cusp with no turn, there's nothing to lay.
  if (!ccStart && !ccEnd && deflection < 1.0e-5f)
    return true;

  if (ccStart && ccEnd && deflection < need)
  {
    // Smaller than its clothoids: an elementary turn, two clothoids of a
    // gentler sharpness, laid so it still ends on the CC circle as Fraichard
    // and Scheuer's do, down to a straight 2 r sin(mu) long for no turn at
    // all.
    if (deflection < 1.0e-6f)
    {
      out.push_back(
          {gear, 2.0f * m_ccRadius * std::sin(m_ccAngle), 0.0f, 0.0f});
      return true;
    }

    // Each clothoid's length for that turn, from the table laid once.
    const float x =
        deflection / need * static_cast<float>(m_elementary->size() - 1);
    const std::size_t i =
        std::min(static_cast<std::size_t>(x), m_elementary->size() - 2);
    const float f = x - static_cast<float>(i);
    const float l =
        (*m_elementary)[i] + f * ((*m_elementary)[i + 1] - (*m_elementary)[i]);
    const float k = static_cast<float>(gear * sense) * deflection / l;
    out.push_back({gear, l, 0.0f, k});
    out.push_back({gear, l, k, 0.0f});
    return true;
  }

  if (deflection < need - 1.0e-5f)
    return false;

  const float k = static_cast<float>(gear * sense) * m_kappa;
  const float lc = m_kappa / m_sigma;

  if (ccStart)
    out.push_back({gear, lc, 0.0f, k});

  if (const float arc = (deflection - need) / m_kappa; arc > 1.0e-5f)
    out.push_back({gear, arc, k, k});

  if (ccEnd)
    out.push_back({gear, lc, k, 0.0f});

  return true;
}

void Steering::twoPoint(Motion a, Motion b, int gear, Each out) const
{
  for (int s : {1, -1})
  {
    const glm::vec2 o1 = centre(a, s, End::Start);
    const glm::vec2 o2 = centre(b, s, End::End);

    if (std::abs(glm::length(o2 - o1) - 2.0f * m_lockRadius) > TOUCHING)
      continue;

    const float c = cuspTo(o1, o2, s);
    Word w;

    if (turnInto(turned(a.d, c, s), s, gear, true, false, w) &&
        turnInto(turned(c + PI, b.d, s), s, -gear, false, true, w))
      out(w.view());
  }
}

TrailerAlong::TrailerAlong(const Towed* trailer,
                           const Segment& seg,
                           float hitch)
    : m_hitch(hitch), m_seg(seg),
      m_steps(trailer
                  ? std::max<int64_t>(1,
                                      static_cast<int64_t>(std::ceil(
                                          seg.length / hitchGrid(*trailer))))
                  : 1),
      m_trailer(trailer)
{
}

float TrailerAlong::end()
{
  while (m_trailer && m_at < m_steps)
    step();

  return m_hitch;
}

float TrailerAlong::between(int part, int parts) const
{
  const float from =
      m_seg.length * static_cast<float>(m_at) / static_cast<float>(m_steps);
  const float to =
      m_seg.length * static_cast<float>(part) / static_cast<float>(parts);
  const float k = m_seg.length > 0.0f
                      ? m_seg.k0 + (m_seg.k1 - m_seg.k0) *
                                       (0.5f * (from + to) / m_seg.length)
                      : m_seg.k0;
  return hitchStep(
      *m_trailer, m_hitch, static_cast<float>(m_seg.gear) * (to - from), k);
}

void TrailerAlong::step()
{
  const float steps = static_cast<float>(m_steps);
  const float k = m_seg.k0 + (m_seg.k1 - m_seg.k0) *
                                 ((static_cast<float>(m_at) + 0.5f) / steps);
  m_hitch = hitchStep(*m_trailer,
                      m_hitch,
                      static_cast<float>(m_seg.gear) * (m_seg.length / steps),
                      k);
  ++m_at;
}

Pose2 advance(Pose2 from, const Segment& seg, float s)
{
  const float g = static_cast<float>(seg.gear);
  const float dk = seg.k1 - seg.k0;

  if (std::abs(dk) < 1.0e-9f || seg.length <= 0.0f)
  {
    // Along the chord, at the heading halfway round: the difference of two
    // sines over a small curvature loses every digit a float has, so a
    // nearly straight arc would drift centimetres a metre.
    const float half = 0.5f * g * seg.k0 * s;
    const float sinc = std::abs(half) < SMALL_TURN ? 1.0f - half * half / 6.0f
                                                   : std::sin(half) / half;
    return {
        from.position + g * s * sinc * math::directionOf(from.heading + half),
        from.heading + 2.0f * half};
  }

  // A clothoid: heading quadratic in s, positions by 3-point Gauss-Legendre
  // over pieces of at most CLOTHOID_STEP, exact to well under a millimetre.
  const int n = std::max(1, static_cast<int>(std::ceil(s / CLOTHOID_STEP)));
  const float h = s / static_cast<float>(n);
  const float rate = dk / seg.length;
  const auto headingAt = [&](float t)
  { return from.heading + g * (seg.k0 * t + 0.5f * rate * t * t); };
  // The outer Gauss nodes' offset from a piece's middle, as a share of the
  // piece: sqrt(3/5) / 2.
  constexpr float NODE = 0.38729833f;
  glm::vec2 p = from.position;

  for (int i = 0; i < n; ++i)
  {
    const float m = (static_cast<float>(i) + 0.5f) * h;
    p += g * h *
         ((5.0f / 18.0f) * math::directionOf(headingAt(m - NODE * h)) +
          (8.0f / 18.0f) * math::directionOf(headingAt(m)) +
          (5.0f / 18.0f) * math::directionOf(headingAt(m + NODE * h)));
  }

  return {p, headingAt(s)};
}

std::vector<Segment> drivenSteps(std::span<const Pose2> poses,
                                 std::span<const float> along,
                                 std::span<const int> gears)
{
  return stepsBetween(std::min({poses.size(), along.size(), gears.size()}),
                      [&](std::size_t k) {
                        return DrivenPoint{.along = along[k],
                                           .gear = gears[k],
                                           .pose = poses[k]};
                      });
}

std::vector<Segment> drivenSteps(const VehiclePath& path)
{
  return stepsBetween(path.points.size(),
                      [&](std::size_t k)
                      {
                        const PathPoint& p = path.points[k];
                        return DrivenPoint{
                            .along = p.s, .gear = p.gear, .pose = p.pose};
                      });
}

float dubinsLength(Pose2 from, Pose2 to, float r)
{
  const double rr = std::max(static_cast<double>(r), 1e-6);
  const double dx = to.position.x - from.position.x;
  const double dy = to.position.y - from.position.y;
  const double d = std::sqrt(dx * dx + dy * dy) / rr;
  const double theta = d > 0.0 ? mod2pi(std::atan2(dy, dx)) : 0.0;
  const double alpha = mod2pi(from.heading - theta);
  const double beta = mod2pi(to.heading - theta);
  const double sa = std::sin(alpha);
  const double sb = std::sin(beta);
  const double ca = std::cos(alpha);
  const double cb = std::cos(beta);
  const double cab = std::cos(alpha - beta);
  double best = std::numeric_limits<double>::infinity();

  // LSL and RSR. With no straight between its arcs the word is one arc, and
  // the straight's heading, an angle of two vanishing numbers, is no guide:
  // the arc is taken whole.
  if (const double p2 = 2.0 + d * d - 2.0 * cab + 2.0 * d * (sa - sb);
      p2 >= 0.0)
  {
    const double t1 = std::atan2(cb - ca, d + sa - sb);
    const double arcs = p2 < RS_ZERO ? mod2pi(beta - alpha)
                                     : mod2pi(t1 - alpha) + mod2pi(beta - t1);
    best = std::min(best, arcs + std::sqrt(p2));
  }

  if (const double p2 = 2.0 + d * d - 2.0 * cab + 2.0 * d * (sb - sa);
      p2 >= 0.0)
  {
    const double t1 = std::atan2(ca - cb, d - sa + sb);
    const double arcs = p2 < RS_ZERO ? mod2pi(alpha - beta)
                                     : mod2pi(alpha - t1) + mod2pi(t1 - beta);
    best = std::min(best, arcs + std::sqrt(p2));
  }

  // LSR and RSL.
  if (const double p2 = -2.0 + d * d + 2.0 * cab + 2.0 * d * (sa + sb);
      p2 >= 0.0)
  {
    const double p = std::sqrt(p2);
    const double t0 = std::atan2(-ca - cb, d + sa + sb) - std::atan2(-2.0, p);
    best = std::min(best, mod2pi(t0 - alpha) + p + mod2pi(t0 - mod2pi(beta)));
  }

  if (const double p2 = -2.0 + d * d + 2.0 * cab - 2.0 * d * (sa + sb);
      p2 >= 0.0)
  {
    const double p = std::sqrt(p2);
    const double t0 = std::atan2(ca + cb, d - sa - sb) - std::atan2(2.0, p);
    best = std::min(best, mod2pi(alpha - t0) + p + mod2pi(beta - t0));
  }

  // RLR and LRL.
  if (const double c = (6.0 - d * d + 2.0 * cab + 2.0 * d * (sa - sb)) / 8.0;
      std::abs(c) <= 1.0)
  {
    const double phi = std::atan2(ca - cb, d - sa + sb);
    const double p = mod2pi(2.0 * RS_PI - std::acos(c));
    const double t = mod2pi(alpha - phi + mod2pi(0.5 * p));
    best = std::min(best, t + p + mod2pi(alpha - beta - t + mod2pi(p)));
  }

  if (const double c = (6.0 - d * d + 2.0 * cab + 2.0 * d * (sb - sa)) / 8.0;
      std::abs(c) <= 1.0)
  {
    const double phi = std::atan2(ca - cb, d + sa - sb);
    const double p = mod2pi(2.0 * RS_PI - std::acos(c));
    const double t = mod2pi(-alpha - phi + 0.5 * p);
    best = std::min(best, t + p + mod2pi(mod2pi(beta) - alpha - t + mod2pi(p)));
  }

  return static_cast<float>(best * rr);
}

Pose2 endOf(Pose2 from, std::span<const Segment> segments)
{
  for (const Segment& seg : segments)
    from = advance(from, seg, seg.length);

  return from;
}

float hitchGrid(const Towed& trailer)
{
  return std::min(
      HITCH_SHARE * std::max(trailer.drawbar, LEAST_DRAWBAR), HITCH_STEP);
}

float hitchStep(const Towed& trailer, float hitch, float ds, float k)
{
  // An off-axle hitch, d(angle) = d(turn) (1 + hitchBehind cos(angle) /
  // drawbar) - d(distance) sin(angle) / drawbar, integrated by RK4 in steps
  // of at most hitchGrid().
  const float hb = trailer.hitchBehind;
  const float db = std::max(trailer.drawbar, LEAST_DRAWBAR);
  const float turn = ds * k;
  const int steps = std::max(
      1,
      static_cast<int>(std::ceil(std::max(std::abs(ds), std::abs(turn) * hb) /
                                 hitchGrid(trailer))));
  const float s = ds / static_cast<float>(steps);
  const float t = turn / static_cast<float>(steps);
  const auto rate = [&](SinCos a)
  { return t * (1.0f + hb * a.c / db) - s * a.s / db; };

  for (int i = 0; i < steps; ++i)
  {
    const SinCos at{.c = std::cos(hitch), .s = std::sin(hitch)};
    const float k1 = rate(at);
    const float k2 = rate(turnedBy(at, 0.5f * k1));
    const float k3 = rate(turnedBy(at, 0.5f * k2));
    const float k4 = rate(turnedBy(at, k3));
    hitch += (k1 + 2.0f * k2 + 2.0f * k3 + k4) / 6.0f;
  }

  return math::wrapAngle(hitch);
}

float backingOf(std::span<const Segment> segments)
{
  float l = 0.0f;

  for (const Segment& seg : segments)
    if (seg.gear < 0)
      l += seg.length;

  return l;
}

float lengthOf(std::span<const Segment> segments)
{
  float l = 0.0f;

  for (const Segment& seg : segments)
    l += seg.length;

  return l;
}

float reedsSheppLength(Pose2 from, Pose2 to, float r)
{
  const double rr = std::max(static_cast<double>(r), 1e-6);
  const double dx = to.position.x - from.position.x;
  const double dy = to.position.y - from.position.y;
  const double c = std::cos(from.heading);
  const double sn = std::sin(from.heading);
  const double x = (c * dx + sn * dy) / rr;
  const double y = (-sn * dx + c * dy) / rr;
  const double phi = wrapPi(to.heading - from.heading);
  // The words driven backwards from the goal: the goal's frame seen from it.
  const double xb = x * std::cos(phi) + y * std::sin(phi);
  const double yb = x * std::sin(phi) - y * std::cos(phi);
  double best = std::numeric_limits<double>::infinity();

  leastOfFour(lpSpLp, x, y, phi, best);
  leastOfFour(lpSpRp, x, y, phi, best);
  leastOfFour(lpRmL, x, y, phi, best);
  leastOfFour(lpRmL, xb, yb, phi, best);
  leastOfFour(lpRupLumRm, x, y, phi, best);
  leastOfFour(lpRumLumRp, x, y, phi, best);
  leastOfFour(lpRmSmLm, x, y, phi, best);
  leastOfFour(lpRmSmRm, x, y, phi, best);
  leastOfFour(lpRmSmLm, xb, yb, phi, best);
  leastOfFour(lpRmSmRm, xb, yb, phi, best);
  leastOfFour(lpRmSLmRp, x, y, phi, best);

  return std::isfinite(best) ? static_cast<float>(best * rr) : 0.0f;
}

std::vector<Segment> reversed(std::span<const Segment> segments)
{
  std::vector<Segment> out(segments.rbegin(), segments.rend());

  for (Segment& seg : out)
  {
    seg.gear = -seg.gear;
    std::swap(seg.k0, seg.k1);
  }

  return out;
}

void sample(VehiclePath& path, float step, const Towed* trailer, int leg)
{
  path.points.clear();
  Pose2 at = path.start;
  float s = 0.0f;
  float hitch = path.startHitch;
  const auto push = [&](Pose2 p, float k, int gear)
  {
    PathPoint pt;
    pt.s = s;
    pt.pose = p;
    pt.curvature = k;
    pt.gear = gear;
    pt.hitch = hitch;
    pt.leg = leg;
    path.points.push_back(pt);
  };
  const auto anyAngle = [](float, float) { return true; };

  if (path.segments.empty())
  {
    push(at, 0.0f, 1);
    return;
  }

  push(at, path.segments.front().k0, path.segments.front().gear);

  for (const Segment& seg : path.segments)
  {
    if (seg.length <= 0.0f)
      continue;

    // A cusp is the same place twice, the second in the new gear with its
    // wheel turned standing.
    if (seg.gear != path.points.back().gear)
      push(at, seg.k0, seg.gear);

    const int n = std::max(1, static_cast<int>(std::ceil(seg.length / step)));
    TrailerAlong along(trailer, seg, hitch);
    float done = 0.0f;

    for (int i = 1; i <= n; ++i)
    {
      const float t =
          seg.length * static_cast<float>(i) / static_cast<float>(n);
      const float k = seg.k0 + (seg.k1 - seg.k0) * (t / seg.length);
      hitch = *along.to(i, n, anyAngle);
      s += t - done;
      done = t;
      push(advance(at, seg, t), k, seg.gear);
    }

    at = advance(at, seg, seg.length);
    path.points.back().pose = at;
  }
}

Pose2 trailerPose(const Towed& trailer, Pose2 pose, float hitch)
{
  const float heading = math::wrapAngle(pose.heading - hitch);
  const glm::vec2 at =
      pose.position - math::directionOf(pose.heading) * trailer.hitchBehind;
  return {at - math::directionOf(heading) * trailer.drawbar, heading};
}

} // namespace sfs::nav::vehicle
