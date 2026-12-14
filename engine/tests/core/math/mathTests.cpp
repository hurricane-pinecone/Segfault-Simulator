#include "../../testHarness.h"
#include "engine/core/math/angles.h"
#include "engine/core/math/approach.h"
#include "engine/core/math/randomDraws.h"
#include "engine/core/math/vectors.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <random>
#include <vector>

using namespace sfs;

namespace
{
bool near(float a, float b, float tolerance = 1e-5f)
{
  return testing::approx(a, b, tolerance);
}

bool near(const glm::vec2& a, const glm::vec2& b, float tolerance = 1e-5f)
{
  return glm::length(a - b) <= tolerance;
}
} // namespace

int main()
{
  TEST("wrapAngle should bring any angle into (-pi, pi]")
  {
    CHECK(near(math::wrapAngle(0.5f), 0.5f));
    CHECK(near(math::wrapAngle(math::PI), math::PI));
    CHECK(near(math::wrapAngle(-math::PI), math::PI));
    CHECK(near(math::wrapAngle(1.5f * math::PI), -0.5f * math::PI));
    CHECK(near(math::wrapAngle(-1.5f * math::PI), 0.5f * math::PI));
    CHECK(near(math::wrapAngle(10.0f * math::TWO_PI + 0.25f), 0.25f, 1e-4f));
    CHECK(near(math::wrapAngle(-7.0f * math::TWO_PI - 0.25f), -0.25f, 1e-4f));
  }

  TEST("wrapAnglePositive should bring any angle into [0, 2 pi)")
  {
    CHECK(near(math::wrapAnglePositive(-0.5f), math::TWO_PI - 0.5f));
    CHECK(near(math::wrapAnglePositive(math::TWO_PI), 0.0f));
    CHECK(
        near(math::wrapAnglePositive(5.0f * math::TWO_PI + 1.0f), 1.0f, 1e-4f));
    const float tiny = math::wrapAnglePositive(-1e-9f);
    CHECK(tiny >= 0.0f && tiny < math::TWO_PI);
  }

  TEST("deltaAngle should give the shortest turn, across the wrap")
  {
    CHECK(near(math::deltaAngle(0.1f, 0.4f), 0.3f));
    CHECK(near(math::deltaAngle(0.4f, 0.1f), -0.3f));
    // From just short of pi to just past -pi is a small turn forwards.
    CHECK(
        near(math::deltaAngle(math::PI - 0.1f, -math::PI + 0.1f), 0.2f, 1e-4f));
  }

  TEST("moveTowardsAngle should turn the short way and stop at the target")
  {
    CHECK(near(math::moveTowardsAngle(0.0f, 1.0f, 0.25f), 0.25f));
    CHECK(near(math::moveTowardsAngle(0.0f, -1.0f, 0.25f), -0.25f));
    CHECK(near(math::moveTowardsAngle(0.0f, 0.1f, 0.25f), 0.1f));
    // Across the wrap: from 3 towards -3 turns up through pi.
    const float turned = math::moveTowardsAngle(3.0f, -3.0f, 0.1f);
    CHECK(near(turned, 3.1f));
    CHECK(near(math::moveTowardsAngle(3.1f, -3.1f, 0.2f), -3.1f));
  }

  TEST("headings and directions should agree with each other and yaw")
  {
    CHECK(near(math::directionOf(0.0f), glm::vec2(1.0f, 0.0f)));
    CHECK(near(math::directionOf(0.5f * math::PI), glm::vec2(0.0f, 1.0f)));
    CHECK(near(math::headingOf(glm::vec2(0.0f, 2.0f)), 0.5f * math::PI));
    CHECK(near(math::headingOf(math::directionOf(2.0f)), 2.0f));
    CHECK(near(math::yawOf(math::yawRotation(1.2f)), 1.2f));
    CHECK(near(math::yawOf(math::yawRotation(-2.5f)), -2.5f));
    const glm::vec3 faced =
        math::yawRotation(0.5f * math::PI) * glm::vec3(1.0f, 0.0f, 0.0f);
    CHECK(glm::length(faced - glm::vec3(0.0f, 1.0f, 0.0f)) < 1e-5f);
  }

  TEST("moveTowards should step at most maxStep without overshooting")
  {
    CHECK(near(math::moveTowards(0.0f, 10.0f, 3.0f), 3.0f));
    CHECK(near(math::moveTowards(10.0f, 0.0f, 3.0f), 7.0f));
    CHECK(near(math::moveTowards(9.0f, 10.0f, 3.0f), 10.0f));
    const glm::vec2 stepped =
        math::moveTowards(glm::vec2(0.0f), glm::vec2(3.0f, 4.0f), 1.0f);
    CHECK(near(stepped, glm::vec2(0.6f, 0.8f)));
    CHECK(near(math::moveTowards(glm::vec2(0.0f), glm::vec2(3.0f, 4.0f), 9.0f),
               glm::vec2(3.0f, 4.0f)));
    CHECK(near(math::moveTowards(glm::vec2(1.0f), glm::vec2(1.0f), 0.0f),
               glm::vec2(1.0f)));
  }

  TEST("damp should come out the same however the time is split")
  {
    const float whole = math::damp(0.0f, 10.0f, 3.0f, 1.0f);
    float stepped = 0.0f;

    for (int i = 0; i < 60; ++i)
      stepped = math::damp(stepped, 10.0f, 3.0f, 1.0f / 60.0f);

    CHECK(near(whole, stepped, 1e-4f));
    CHECK(near(whole, 10.0f - 10.0f * std::exp(-3.0f), 1e-5f));
    CHECK(near(math::damp(4.0f, 10.0f, 0.0f, 1.0f), 4.0f));
    const glm::vec3 slowed =
        math::damp(glm::vec3(8.0f, 0.0f, 0.0f), glm::vec3(0.0f), 1.0f, 1.0f);
    CHECK(near(slowed.x, 8.0f * std::exp(-1.0f)));
  }

  TEST("inverseLerp and remap should map between ranges, unclamped")
  {
    CHECK(near(math::inverseLerp(10.0f, 20.0f, 15.0f), 0.5f));
    CHECK(near(math::inverseLerp(10.0f, 20.0f, 30.0f), 2.0f));
    CHECK(near(math::inverseLerp(5.0f, 5.0f, 9.0f), 0.0f));
    CHECK(near(math::remap(5.0f, 0.0f, 10.0f, 100.0f, 200.0f), 150.0f));
    CHECK(near(math::remap(5.0f, 0.0f, 10.0f, 200.0f, 100.0f), 150.0f));
  }

  TEST("normalizeOr should give the fallback for vectors with no direction")
  {
    CHECK(near(math::normalizeOr(glm::vec2(3.0f, 4.0f), glm::vec2(0.0f)),
               glm::vec2(0.6f, 0.8f)));
    CHECK(near(math::normalizeOr(glm::vec2(0.0f), glm::vec2(1.0f, 0.0f)),
               glm::vec2(1.0f, 0.0f)));
    const glm::vec3 none =
        math::normalizeOr(glm::vec3(1e-9f), glm::vec3(0.0f, 0.0f, 1.0f));
    CHECK(none.z == 1.0f);
    CHECK(near(math::leftOf(glm::vec2(1.0f, 0.0f)), glm::vec2(0.0f, 1.0f)));
  }

  TEST("random draws should repeat for a seed and stay in their ranges")
  {
    std::minstd_rand a(42);
    std::minstd_rand b(42);

    for (int i = 0; i < 100; ++i)
      CHECK(math::randomRange(a, -2.0f, 3.0f) ==
            math::randomRange(b, -2.0f, 3.0f));

    std::mt19937 generator(7);
    std::vector<int> counts(5, 0);

    for (int i = 0; i < 5000; ++i)
    {
      const float unit = math::random01(generator);
      CHECK(unit >= 0.0f && unit < 1.0f);
      const float ranged = math::randomRange(generator, 2.0f, 4.0f);
      CHECK(ranged >= 2.0f && ranged < 4.0f);
      const float angle = math::randomAngle(generator);
      CHECK(angle >= 0.0f && angle < math::TWO_PI);
      const std::size_t index = math::randomIndex(generator, counts.size());
      CHECK(index < counts.size());
      ++counts[index];
    }

    // Every index comes up about as often as the others.
    for (const int count : counts)
      CHECK(count > 850 && count < 1150);

    CHECK(math::randomIndex(generator, 0) == 0);
    CHECK(!math::randomChance(generator, 0.0f));
    CHECK(math::randomChance(generator, 1.0f));
  }

  TEST("a weighted pick should land on each item as often as its weight")
  {
    const std::array<float, 4> weights{1.0f, 0.0f, 3.0f, -2.0f};
    const auto weightOf = [&weights](std::size_t i) { return weights[i]; };

    // The weighted items split [0, 1): a quarter, then three quarters; the
    // weightless ones never land.
    CHECK(math::weightedIndex(weights.size(), weightOf, 0.0f) == 0u);
    CHECK(math::weightedIndex(weights.size(), weightOf, 0.24f) == 0u);
    CHECK(math::weightedIndex(weights.size(), weightOf, 0.26f) == 2u);
    CHECK(math::weightedIndex(weights.size(), weightOf, 0.9999f) == 2u);
    CHECK(math::weightedIndex(weights.size(), weightOf, 1.0f) == 2u);

    const auto none = [](std::size_t) { return 0.0f; };
    CHECK(math::weightedIndex(3, none, 0.5f) == 3u);
    CHECK(math::weightedIndex(0, none, 0.5f) == 0u);

    std::minstd_rand generator(11);
    std::array<int, 4> counts{};

    for (int i = 0; i < 4000; ++i)
      ++counts[math::randomWeighted(generator, weights.size(), weightOf)];

    CHECK(counts[1] == 0 && counts[3] == 0);
    CHECK(counts[0] > 900 && counts[0] < 1100);
    CHECK(counts[2] > 2900 && counts[2] < 3100);
  }

  TEST("random points should land in their shapes, spread over the area")
  {
    std::minstd_rand generator(3);
    int innerHalf = 0;
    const int draws = 4000;

    for (int i = 0; i < draws; ++i)
    {
      CHECK(near(
          glm::length(math::randomOnCircle(generator, 2.0f)), 2.0f, 1e-4f));
      const float inRing =
          glm::length(math::randomInRing(generator, 1.0f, 3.0f));
      CHECK(inRing >= 1.0f - 1e-4f && inRing <= 3.0f + 1e-4f);
      const float inDisc = glm::length(math::randomInCircle(generator, 1.0f));
      CHECK(inDisc <= 1.0f + 1e-5f);
      innerHalf += inDisc < std::sqrt(0.5f) ? 1 : 0;
      CHECK(near(
          glm::length(math::randomOnSphere(generator, 2.0f)), 2.0f, 1e-4f));
      CHECK(glm::length(math::randomInSphere(generator, 1.5f)) <= 1.5f + 1e-4f);
    }

    // Half a unit disc's area is within sqrt(1/2) of its middle.
    CHECK(innerHalf > draws * 0.45f && innerHalf < draws * 0.55f);
  }

  return testing::report("mathTests");
}
