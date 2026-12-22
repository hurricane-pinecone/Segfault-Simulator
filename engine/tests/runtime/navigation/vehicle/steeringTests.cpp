#include "../../../testHarness.h"
#include "engine/core/math/angles.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace sfs::nav;
using namespace sfs::nav::vehicle;

namespace
{
// Curvature continuous along a word except at a cusp (standing).
bool continuous(const std::vector<Segment>& w)
{
  for (std::size_t i = 1; i < w.size(); ++i)
    if (w[i].gear == w[i - 1].gear && std::abs(w[i].k0 - w[i - 1].k1) > 1e-5f)
      return false;

  return !w.empty() && std::abs(w.front().k0) < 1e-6f &&
         std::abs(w.back().k1) < 1e-6f;
}
// The word's family in Reeds-Shepp's letters: a turn C, a straight S, a cusp
// |. Turns of one sense in one gear are one turn; the turn on from a cusp is
// told apart from a straight by its curvature.
std::string familyOf(const std::vector<Segment>& w)
{
  std::string out;
  int gear = 0;
  int sense = 0;

  for (const Segment& s : w)
  {
    if (s.length <= 0.0f)
      continue;

    if (gear != 0 && s.gear != gear)
    {
      out += '|';
      sense = 0;
    }

    gear = s.gear;
    const float k = s.k0 + s.k1;

    if (std::abs(s.k0) < 1e-7f && std::abs(s.k1) < 1e-7f)
    {
      out += 'S';
      sense = 0;
      continue;
    }

    const int now = (k > 0.0f) == (s.gear > 0) ? 1 : -1;

    if (now != sense)
      out += 'C';

    sense = now;
  }

  return out;
}

// The heading a word's turn starting at segment i turns through, to the end
// of its run of segments of one gear and sense.
float turnOf(const std::vector<Segment>& w, std::size_t i)
{
  float turn = 0.0f;
  const int gear = w[i].gear;
  const bool left = (w[i].k0 + w[i].k1 > 0.0f) == (gear > 0);

  for (; i < w.size() && w[i].gear == gear; ++i)
  {
    if (std::abs(w[i].k0) < 1e-7f && std::abs(w[i].k1) < 1e-7f)
      break;

    if (((w[i].k0 + w[i].k1 > 0.0f) == (gear > 0)) != left)
      break;

    turn += 0.5f * std::abs(w[i].k0 + w[i].k1) * w[i].length;
  }

  return turn;
}

// No segment changes curvature faster than the clothoids do.
bool sharpEnough(const std::vector<Segment>& w, float sigma)
{
  for (const Segment& s : w)
    if (s.length > 0 && std::abs(s.k1 - s.k0) / s.length > sigma * 1.001f)
      return false;

  return true;
}
} // namespace

int main()
{
  const Steering steer(1.0f / 4.6f, 0.23f);

  TEST("a CC turn should start and end on its CC circle")
  {
    std::vector<Segment> w;
    CHECK(steer.turn(1.2f, 1, 1, true, true, w));
    const Pose2 e = endOf({}, w);
    // Its circle's centre, seen from the start: (r sin mu, r cos mu).
    const glm::vec2 c{steer.ccRadius() * std::sin(steer.ccAngle()),
                      steer.ccRadius() * std::cos(steer.ccAngle())};
    CHECK(std::abs(glm::length(e.position - c) - steer.ccRadius()) < 1e-3f);
    CHECK(std::abs(sfs::math::wrapAngle(e.heading - 1.2f)) < 1e-4f);
    CHECK(steer.ccRadius() > 4.6f);
  }

  TEST("a turn smaller than its clothoids should still end on its CC circle")
  {
    const glm::vec2 c{steer.ccRadius() * std::sin(steer.ccAngle()),
                      steer.ccRadius() * std::cos(steer.ccAngle())};

    for (float d : {0.0f,
                    0.05f,
                    0.5f * steer.clothoidTurn(),
                    1.9f * steer.clothoidTurn()})
    {
      std::vector<Segment> w;
      CHECK(steer.turn(d, 1, 1, true, true, w));
      const Pose2 e = endOf({}, w);
      CHECK(std::abs(glm::length(e.position - c) - steer.ccRadius()) < 2e-3f);
      CHECK(std::abs(sfs::math::wrapAngle(e.heading - d)) < 1e-4f);
      CHECK(sharpEnough(w, steer.sigma()));
    }
  }

  TEST("every word should end exactly at the goal, curvature continuous")
  {
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    int pairs = 0, withWords = 0, bad = 0, sharp = 0;

    for (int i = 0; i < 300; ++i)
    {
      const Pose2 a{{0, 0}, u(rng) * PI};
      const Pose2 b{{25.0f * u(rng), 25.0f * u(rng)}, u(rng) * PI};
      ++pairs;
      const auto words = steer.paths(a, b, {});
      withWords += !words.empty();

      for (const auto& w : words)
      {
        const Pose2 e = endOf(a, w);
        bad += glm::length(e.position - b.position) > 0.02f ||
               std::abs(sfs::math::wrapAngle(e.heading - b.heading)) > 0.01f ||
               !continuous(w);
        sharp += !sharpEnough(w, steer.sigma());
      }
    }

    CHECK(withWords == pairs);
    std::printf("  (words: %d pairs, bad %d)\n", pairs, bad);
    CHECK(bad == 0);
    CHECK(sharp == 0);
  }

  TEST("every Reeds-Shepp family should be laid, each solved: the turn on "
       "from a cusp into a straight a quarter turn")
  {
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::set<std::string> seen;
    int quarters = 0, offQuarter = 0;

    for (int i = 0; i < 600; ++i)
    {
      const Pose2 a{{0, 0}, u(rng) * PI};
      const Pose2 b{{12.0f * u(rng), 12.0f * u(rng)}, u(rng) * PI};

      for (const auto& w : steer.paths(a, b, {}))
      {
        const std::string family = familyOf(w);
        seen.insert(family);

        if (family != "C|CSC" && family != "C|CSC|C")
          continue;

        // The turn after the first cusp, which runs into the straight.
        std::size_t k = 1;

        while (w[k].gear == w[0].gear)
          ++k;

        ++quarters;
        offQuarter += std::abs(turnOf(w, k) - 0.5f * PI) > 1e-3f;
      }
    }

    for (const char* family : {"CSC",
                               "CCC",
                               "C|C|C",
                               "C|CC",
                               "CC|C",
                               "CC|CC",
                               "C|CC|C",
                               "C|CSC",
                               "CSC|C",
                               "C|CSC|C"})
    {
      std::printf("  %s: %s\n", family, seen.count(family) ? "laid" : "none");
      CHECK(seen.count(family) == 1);
    }

    CHECK(quarters > 0);
    CHECK(offQuarter == 0);
  }

  TEST("two turns meeting at a cusp, where their circles touch, should be "
       "laid as a C|C word")
  {
    std::vector<Segment> made;
    CHECK(steer.turn(1.0f, 1, 1, true, false, made));
    CHECK(steer.turn(0.8f, 1, -1, false, true, made));
    const Pose2 a{{0, 0}, 0.3f};
    const Pose2 b = endOf(a, made);
    bool found = false;

    for (const auto& w : steer.paths(a, b, {}))
      found = found || (familyOf(w) == "C|C" &&
                        glm::length(endOf(a, w).position - b.position) < 0.02f);

    CHECK(found);
  }

  TEST("forward only should give forward words alone")
  {
    const auto words =
        steer.paths({{0, 0}, 0.0f},
                    {{20, 6}, 0.5f},
                    {.cusps = false, .forward = true, .reverse = false});
    CHECK(!words.empty());

    for (const auto& w : words)
      for (const Segment& s : w)
        CHECK(s.gear == 1);
  }

  TEST("turning round in a lane should find a three-point turn")
  {
    // Facing back the way it came, a metre to the side: no forward word fits
    // in less than a loop; C|C|C does it in place.
    const auto words = steer.paths({{0, 0}, 0.0f}, {{0, 1}, PI}, {});
    float shortest = 1e9f;
    int cuspy = 0;

    for (const auto& w : words)
    {
      int cusps = 0;

      for (std::size_t i = 1; i < w.size(); ++i)
        cusps += w[i].gear != w[i - 1].gear;

      if (cusps == 2)
      {
        ++cuspy;
        shortest = std::min(shortest, lengthOf(w));
      }
    }

    CHECK(cuspy > 0);
    CHECK(shortest < 20.0f);
  }

  TEST("a path should sample to its end, the trailer swinging back straight")
  {
    VehiclePath p;
    p.start = {{0, 0}, 0};
    std::vector<Segment> w;
    steer.turn(1.5f, 1, 1, true, true, w);
    w.push_back({1, 30.0f, 0, 0});
    p.segments = w;
    Towed t;
    sample(p, 0.1f, &t);
    CHECK(glm::length(p.points.back().pose.position -
                      endOf(p.start, w).position) < 1e-4f);
    CHECK(std::abs(p.points.back().hitch) < 0.05f);
    CHECK(std::abs(p.points.back().s - lengthOf(w)) < 1e-3f);
  }

  // Backing a trailer is unstable, so its angle must be one state however a
  // way is walked: at its grid points, a segment's end among them, the same
  // to the bit whatever the steps a walk takes along it, and a path's
  // samples hold that angle.
  TEST("a trailer's angle along a segment should be the same however it's "
       "walked, and its samples should hold it")
  {
    Towed t;
    t.drawbar = 3.0f;
    std::vector<Segment> w;
    steer.turn(1.2f, 1, -1, true, true, w);
    w.push_back({-1, 6.0f, 0, 0});
    const auto any = [](float, float) { return true; };

    for (const Segment& seg : w)
    {
      TrailerAlong whole(&t, seg, 0.1f);
      const float end = whole.end();

      for (const int parts : {1, 3, 7, 20, 41})
      {
        TrailerAlong walked(&t, seg, 0.1f);
        float last = 0.0f;

        for (int i = 1; i <= parts; ++i)
          last = *walked.to(i, parts, any);

        CHECK(last == end);
      }
    }

    VehiclePath p;
    p.start = {{0, 0}, 0};
    p.startHitch = 0.1f;
    p.segments = w;
    sample(p, hitchGrid(t), &t);
    float hitch = 0.1f;

    for (const Segment& seg : w)
      hitch = TrailerAlong(&t, seg, hitch).end();

    CHECK(p.points.back().hitch == hitch);
    // A walk stopped where its trailer would pass a limit stops there.
    TrailerAlong limited(&t, w.back(), 0.5f);
    CHECK(!limited.to(1, 1, [](float, float now) { return now < 0.55f; }));
  }

  TEST("the Dubins and Reeds-Shepp lengths should be the known closed forms "
       "where they're known")
  {
    const float r = 2.0f;
    const Pose2 origin{{0.0f, 0.0f}, 0.0f};
    // Straight ahead: the straight, in either gear.
    CHECK(std::abs(dubinsLength(origin, {{10.0f, 0.0f}, 0.0f}, r) - 10.0f) <
          1e-4f);
    CHECK(std::abs(reedsSheppLength(origin, {{10.0f, 0.0f}, 0.0f}, r) - 10.0f) <
          1e-4f);
    // Straight behind: backed straight with cusps free; forward only, a full
    // turn round besides, the goal too far behind for a CCC word.
    const Pose2 behind{{-10.0f, 0.0f}, 0.0f};
    CHECK(std::abs(reedsSheppLength(origin, behind, r) - 10.0f) < 1e-4f);
    CHECK(std::abs(dubinsLength(origin, behind, r) - (10.0f + TWO_PI * r)) <
          1e-3f);
    // A quarter turn and a half turn on full lock: the arc alone.
    const Pose2 quarter{{r, r}, 0.5f * PI};
    CHECK(std::abs(dubinsLength(origin, quarter, r) - 0.5f * PI * r) < 1e-4f);
    CHECK(std::abs(reedsSheppLength(origin, quarter, r) - 0.5f * PI * r) <
          1e-4f);
    const Pose2 half{{0.0f, 2.0f * r}, PI};
    CHECK(std::abs(dubinsLength(origin, half, r) - PI * r) < 1e-4f);
    CHECK(reedsSheppLength(origin, half, r) <= PI * r + 1e-4f);
    CHECK(reedsSheppLength(origin, half, r) >= 2.0f * r - 1e-4f);
    // Standing still: nothing.
    CHECK(dubinsLength(origin, origin, r) < 1e-4f);
    CHECK(reedsSheppLength(origin, origin, r) < 1e-4f);
  }

  TEST("the Dubins and Reeds-Shepp lengths should keep their symmetries: "
       "moved, turned, mirrored and scaled alike, Reeds-Shepp the same either "
       "way round, and never longer than Dubins")
  {
    std::mt19937 rng(23);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float r = 4.6f;
    int moved = 0;
    int mirrored = 0;
    int scaled = 0;
    int swapped = 0;
    int longer = 0;

    for (int i = 0; i < 400; ++i)
    {
      const Pose2 a{{20.0f * u(rng), 20.0f * u(rng)}, u(rng) * PI};
      const Pose2 b{{20.0f * u(rng), 20.0f * u(rng)}, u(rng) * PI};
      const float dubins = dubinsLength(a, b, r);
      const float rs = reedsSheppLength(a, b, r);
      const float tolerance = 1e-3f * std::max(1.0f, dubins);

      // Both poses moved and turned about the origin alike.
      const float turn = u(rng) * PI;
      const glm::vec2 shift{30.0f * u(rng), 30.0f * u(rng)};
      const auto place = [&](Pose2 p)
      {
        const glm::vec2 d = sfs::math::directionOf(turn);
        return Pose2{{d.x * p.position.x - d.y * p.position.y + shift.x,
                      d.y * p.position.x + d.x * p.position.y + shift.y},
                     p.heading + turn};
      };
      moved +=
          std::abs(dubinsLength(place(a), place(b), r) - dubins) > tolerance ||
          std::abs(reedsSheppLength(place(a), place(b), r) - rs) > tolerance;

      // Mirrored across the x axis.
      const auto mirror = [](Pose2 p) {
        return Pose2{{p.position.x, -p.position.y}, -p.heading};
      };
      mirrored +=
          std::abs(dubinsLength(mirror(a), mirror(b), r) - dubins) >
              tolerance ||
          std::abs(reedsSheppLength(mirror(a), mirror(b), r) - rs) > tolerance;

      // Positions and radius scaled alike.
      const auto grow = [](Pose2 p) {
        return Pose2{2.5f * p.position, p.heading};
      };
      scaled +=
          std::abs(dubinsLength(grow(a), grow(b), 2.5f * r) - 2.5f * dubins) >
              2.5f * tolerance ||
          std::abs(reedsSheppLength(grow(a), grow(b), 2.5f * r) - 2.5f * rs) >
              2.5f * tolerance;

      // A Reeds-Shepp path driven backwards is one from its end to its start.
      swapped += std::abs(reedsSheppLength(b, a, r) - rs) > tolerance;
      longer += rs > dubins + tolerance;
    }

    std::printf("  (moved %d, mirrored %d, scaled %d, swapped %d, longer "
                "%d)\n",
                moved,
                mirrored,
                scaled,
                swapped,
                longer);
    CHECK(moved == 0);
    CHECK(mirrored == 0);
    CHECK(scaled == 0);
    CHECK(swapped == 0);
    CHECK(longer == 0);
  }

  TEST("the Dubins and Reeds-Shepp lengths should bound every CC word below: "
       "the forward words by Dubins, every word by Reeds-Shepp")
  {
    std::mt19937 rng(31);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float r = 1.0f / steer.kappa();
    int words = 0;
    int belowDubins = 0;
    int belowRs = 0;

    for (int i = 0; i < 300; ++i)
    {
      const Pose2 a{{0.0f, 0.0f}, u(rng) * PI};
      const Pose2 b{{25.0f * u(rng), 25.0f * u(rng)}, u(rng) * PI};
      const float dubins = dubinsLength(a, b, r);
      const float rs = reedsSheppLength(a, b, r);

      for (const auto& w : steer.paths(a, b, {}))
      {
        ++words;
        belowRs += lengthOf(w) < rs - 1e-3f * std::max(1.0f, rs);
      }

      for (const auto& w : steer.paths(
               a, b, {.cusps = false, .forward = true, .reverse = false}))
        belowDubins += lengthOf(w) < dubins - 1e-3f * std::max(1.0f, dubins);
    }

    std::printf("  (%d words: %d below Reeds-Shepp, %d forward below "
                "Dubins)\n",
                words,
                belowRs,
                belowDubins);
    CHECK(words > 0);
    CHECK(belowRs == 0);
    CHECK(belowDubins == 0);
  }

  return testing::report("steeringTests");
}
