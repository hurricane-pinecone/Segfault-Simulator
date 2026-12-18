#include "engine/runtime/navigation/laneCost.h"

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/laneGraph.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace sfs::nav
{

namespace
{

/** The most lanes near a point one price reads. */
constexpr std::size_t MOST_BESIDE = 32;

/** The least m/s a lane is priced at, so no price is ever infinite. */
constexpr float LEAST_SPEED = 0.1f;

/**
 * Metres two lanes' lines must be apart for one to be beside the other; a
 * lane driven both ways is two lanes on one line.
 */
constexpr float SAME_LINE = 0.1f;

} // namespace

LaneCost::LaneCost(std::shared_ptr<const LaneGraph> lanes,
                   float offSpeed,
                   float topSpeed,
                   const Prices& prices)
    : m_lanes(std::move(lanes)), m_offSpeed(offSpeed), m_prices(prices),
      m_topSpeed(topSpeed)
{
  if (!m_lanes)
    return;

  for (const LaneGraph::Lane& lane : m_lanes->lanes())
    m_floor = std::min(m_floor, own(lane));

  m_reach = std::max(
      1.5f * m_lanes->widest(), 0.5f * m_lanes->widest() + m_prices.vergeWidth);
}

float LaneCost::factor(Pose2 pose, int) const
{
  if (!m_lanes)
    return 1.0f;

  std::array<LaneGraph::Beside, MOST_BESIDE> near;
  const std::span<const LaneGraph::Beside> found(
      near.data(), m_lanes->beside(pose.position, m_reach, near));
  const std::vector<LaneGraph::Lane>& lanes = m_lanes->lanes();
  const float crossing = std::sin(m_prices.crossAngle);
  const LaneGraph::Beside* firstOn = nullptr;
  float cheapest = std::numeric_limits<float>::infinity();
  bool crossed = false;
  bool verge = false;

  for (const LaneGraph::Beside& b : found)
  {
    const LaneGraph::Lane& lane = lanes[static_cast<std::size_t>(b.lane)];
    const float half = 0.5f * lane.width;

    if (b.distance > half)
    {
      verge = verge || b.distance <= half + m_prices.vergeWidth;
      continue;
    }

    cheapest = std::min(cheapest, own(lane));

    // Lanes crossing, neither running with the first lane it's on nor
    // against it, are a junction.
    if (!firstOn)
    {
      firstOn = &b;
      continue;
    }

    crossed = crossed || crossOf(firstOn->way, b.way) > crossing;
  }

  if (!firstOn)
    return verge ? 1.0f + m_prices.verge : 1.0f;

  if (crossed)
    return cheapest;

  // The lanes it's on run one line's way or against it: its own lane is the
  // nearest along that line going its way, the other the nearest against it.
  const glm::vec2 ownWay =
      glm::dot(firstOn->way, math::directionOf(pose.heading)) >= 0.0f
          ? firstOn->way
          : -firstOn->way;
  const LaneGraph::Beside* ownLane = nullptr;
  const LaneGraph::Beside* otherLane = nullptr;

  for (const LaneGraph::Beside& b : found)
  {
    if (crossOf(ownWay, b.way) > crossing)
      continue;

    const LaneGraph::Beside*& nearest =
        glm::dot(b.way, ownWay) >= 0.0f ? ownLane : otherLane;

    if (!nearest || b.distance < nearest->distance)
      nearest = &b;
  }

  if (!ownLane)
    return cheapest;

  // Its own lane may be another road's, just off the one it's on: it never
  // pays less than the lanes it's on.
  const float base =
      std::max(own(lanes[static_cast<std::size_t>(ownLane->lane)]), cheapest);

  if (!otherLane)
    return base;

  // Across its own lane's left, its own line at 0: the other lane's line is
  // where the point is plus how far the point is on the other's left, which
  // is its own lane's right.
  const float otherAt = ownLane->across + otherLane->across;
  const float apart = std::abs(otherAt);

  if (apart < SAME_LINE)
    return base;

  const float toward = otherAt > 0.0f ? ownLane->across : -ownLane->across;
  return base +
         m_prices.otherLane * std::clamp(toward / (0.5f * apart), 0.0f, 2.0f);
}

void LaneCost::raster(glm::vec2 origin,
                      float cell,
                      int width,
                      int height,
                      int,
                      std::vector<float>& out) const
{
  // Lane by lane, over the cells round each segment of its line, so only the
  // cells near a lane are looked at.
  out.assign(
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 1.0f);

  if (!m_lanes)
    return;

  const glm::vec2 top =
      origin +
      glm::vec2(static_cast<float>(width), static_cast<float>(height)) * cell;
  const float halfDiagonal = 0.5f * std::numbers::sqrt2_v<float> * cell;

  for (const LaneGraph::Lane& lane : m_lanes->lanes())
  {
    const float reach = 0.5f * lane.width + halfDiagonal;
    const float price = own(lane);

    for (std::size_t i = 0; i + 1 < lane.line.size(); ++i)
    {
      const glm::vec2 a = lane.line[i];
      const glm::vec2 b = lane.line[i + 1];
      const glm::vec2 lo = glm::max(glm::min(a, b) - reach, origin);
      const glm::vec2 hi = glm::min(glm::max(a, b) + reach, top);

      if (lo.x >= hi.x || lo.y >= hi.y)
        continue;

      const glm::ivec2 from =
          glm::max(glm::ivec2(glm::floor((lo - origin) / cell)), glm::ivec2(0));
      const glm::ivec2 to =
          glm::min(glm::ivec2(glm::floor((hi - origin) / cell)),
                   glm::ivec2(width - 1, height - 1));

      for (int y = from.y; y <= to.y; ++y)
        for (int x = from.x; x <= to.x; ++x)
        {
          const glm::vec2 middle =
              origin +
              (glm::vec2(static_cast<float>(x), static_cast<float>(y)) + 0.5f) *
                  cell;
          const glm::vec2 near = glm::mix(a, b, projectOnSegment(middle, a, b));

          if (glm::distance(middle, near) > reach)
            continue;

          float& f = out[static_cast<std::size_t>(y) *
                             static_cast<std::size_t>(width) +
                         static_cast<std::size_t>(x)];
          f = std::min(f, price);
        }
    }
  }
}

float LaneCost::crossOf(glm::vec2 a, glm::vec2 b)
{
  return std::abs(a.x * b.y - a.y * b.x);
}

float LaneCost::own(const LaneGraph::Lane& lane) const
{
  const float speed = std::max(std::min(lane.speed, m_topSpeed), LEAST_SPEED);
  return std::clamp(m_offSpeed / speed, m_prices.ownLeast, m_prices.ownMost);
}

} // namespace sfs::nav
