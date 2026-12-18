#include "../../testHarness.h"
#include "engine/runtime/navigation/coarseGraph.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <vector>

using namespace sfs::nav;

namespace
{
const Rect kArea{{-10.0f, -40.0f}, {50.0f, 40.0f}};

// A fence across x = 20, from y = -30 to 30, with a gap `gap` wide round
// y = `at`.
BoxSpace fence(float gap, float at = 0.0f)
{
  const float lo = at - 0.5f * gap, hi = at + 0.5f * gap;
  std::vector<SolidOutline> s;
  s.push_back({.centre = {20.0f, 0.5f * (-30.0f + lo)},
               .half = {0.1f, 0.5f * (lo + 30.0f)},
               .id = 1,
               .top = 1.2f});
  s.push_back({.centre = {20.0f, 0.5f * (hi + 30.0f)},
               .half = {0.1f, 0.5f * (30.0f - hi)},
               .id = 2,
               .top = 1.2f});
  return BoxSpace(s);
}

// Whether a polyline passes x = 20 within `tol` of y = `at`.
bool crossesNear(const std::vector<glm::vec2>& line, float at, float tol)
{
  for (std::size_t i = 1; i < line.size(); ++i)
  {
    const glm::vec2 a = line[i - 1], b = line[i];

    if ((a.x - 20.0f) * (b.x - 20.0f) > 0.0f || a.x == b.x)
      continue;

    const float t = (20.0f - a.x) / (b.x - a.x);

    if (std::abs(a.y + t * (b.y - a.y) - at) <= tol)
      return true;
  }

  return false;
}
} // namespace

int main()
{
  TEST("clearance should be the distance to the nearest solid")
  {
    const BoxSpace s = fence(4.0f);
    const auto g = CoarseGraph::build(s, kArea);
    CHECK(g->clearance({20.0f, 10.0f}) < 0.2f); // in the fence
    CHECK(std::abs(g->clearance({15.0f, 10.0f}) - 4.9f) < 0.3f);
    CHECK(std::abs(g->clearance({20.0f, 0.0f}) - 2.0f) < 0.3f); // gap middle
  }

  TEST("a route should go through the gate the rig fits")
  {
    const BoxSpace s = fence(3.0f, 12.0f);
    const auto g = CoarseGraph::build(s, kArea);
    std::vector<Pose2> narrows;
    const auto line = g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.3f, &narrows);
    CHECK(line.size() >= 3u);
    CHECK(crossesNear(line, 12.0f, 0.5f));
    CHECK(line.front() == glm::vec2(0.0f, 0.0f));
    CHECK(line.back() == glm::vec2(40.0f, 0.0f));
    // The gate is tight: a pose in its middle, facing through it.
    bool inGate = false;

    for (const Pose2& p : narrows)
      inGate =
          inGate || (glm::length(p.position - glm::vec2(20.0f, 12.0f)) < 0.4f &&
                     std::abs(std::cos(p.heading)) > 0.6f);

    CHECK(inGate);
  }

  TEST("a rig too wide for the only gate should get no corridor")
  {
    const BoxSpace s = fence(2.0f);
    const auto g = CoarseGraph::build(s, {{-10.0f, -30.0f}, {50.0f, 30.0f}});
    CHECK(g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.6f).empty());
    CHECK(!g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 0.8f).empty());
  }

  TEST("of two gates it should take the one the rig fits")
  {
    std::vector<SolidOutline> s;
    // A fence with a narrow gap at y = 0 and a wide one at y = 20.
    s.push_back({.centre = {20.0f, -15.5f},
                 .half = {0.1f, 14.5f},
                 .id = 1,
                 .top = 1.2f});
    s.push_back({.centre = {20.0f, 9.25f},
                 .half = {0.1f, 8.75f},
                 .id = 2,
                 .top = 1.2f});
    s.push_back(
        {.centre = {20.0f, 26.5f}, .half = {0.1f, 3.5f}, .id = 3, .top = 1.2f});
    const BoxSpace space(s);
    const auto g =
        CoarseGraph::build(space, {{-10.0f, -30.0f}, {50.0f, 30.0f}});
    const auto wide = g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.4f);
    CHECK(crossesNear(wide, 20.5f, 2.0f));
    const auto narrow = g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 0.4f);
    CHECK(crossesNear(narrow, 0.0f, 0.6f));
  }

  TEST("a route should keep off ground barred for it, through another gate, "
       "and be none when every gate is barred")
  {
    // A fence with gates 4 m wide at y = 0 and y = 20, running past the
    // ground the graph covers at both ends.
    std::vector<SolidOutline> s;
    s.push_back({.centre = {20.0f, -17.0f},
                 .half = {0.1f, 15.0f},
                 .id = 1,
                 .top = 1.2f});
    s.push_back(
        {.centre = {20.0f, 10.0f}, .half = {0.1f, 8.0f}, .id = 2, .top = 1.2f});
    s.push_back(
        {.centre = {20.0f, 27.0f}, .half = {0.1f, 5.0f}, .id = 3, .top = 1.2f});
    const BoxSpace space(s);
    const auto g =
        CoarseGraph::build(space, {{-10.0f, -30.0f}, {50.0f, 30.0f}});
    const auto open = g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f);
    CHECK(crossesNear(open, 0.0f, 1.0f));
    const CoarseGraph::Bar nearGate[] = {
        {.centre = {20.0f, 0.0f}, .radius = 3.0f}};
    const auto round =
        g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f, nullptr, 0.6f, nearGate);
    CHECK(!round.empty());
    CHECK(crossesNear(round, 20.0f, 1.0f));
    CHECK(round.front() == glm::vec2(0.0f, 0.0f));
    CHECK(round.back() == glm::vec2(40.0f, 0.0f));
    const CoarseGraph::Bar both[] = {
        {.centre = {20.0f, 0.0f}, .radius = 3.0f},
        {.centre = {20.0f, 20.0f}, .radius = 3.0f}};
    CHECK(g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f, nullptr, 0.6f, both)
              .empty());
  }

  TEST("an edge a game adds should draw the route along it")
  {
    const BoxSpace s(std::vector<SolidOutline>{});
    const auto g = CoarseGraph::build(s, {{-10.0f, -20.0f}, {50.0f, 20.0f}});
    const auto plain = g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f);
    CHECK(plain.size() == 2u); // open ground: straight there
    g->addEdge({0.0f, 0.0f}, {20.0f, 8.0f}, 0.3f);
    g->addEdge({20.0f, 8.0f}, {40.0f, 0.0f}, 0.3f);
    const auto worn = g->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f);
    float far = 0.0f;

    for (const glm::vec2& p : worn)
      far = std::max(far, p.y);

    CHECK(far > 5.0f);
  }

  TEST("withEdges should make the graph with new edges (worn tracks come "
       "and go) as one built with them would be, leaving the old graph as it "
       "was")
  {
    const BoxSpace s(std::vector<SolidOutline>{});
    const auto g0 = CoarseGraph::build(s, {{-10.0f, -20.0f}, {50.0f, 20.0f}});
    const CoarseGraph::Edge up{{0.0f, 0.0f}, {20.0f, 8.0f}, 0.3f, 3.0f};
    const CoarseGraph::Edge down{{20.0f, 8.0f}, {40.0f, 0.0f}, 0.3f, 3.0f};
    const CoarseGraph::Edge under{{0.0f, 0.0f}, {20.0f, -9.0f}, 0.25f, 3.0f};
    const CoarseGraph::Edge back{{20.0f, -9.0f}, {40.0f, 0.0f}, 0.25f, 3.0f};
    const auto g1 = g0->withEdges({up, down});
    // `up` is gone.
    const auto g2 = g1->withEdges({down, under, back});
    const auto fresh =
        CoarseGraph::build(s, {{-10.0f, -20.0f}, {50.0f, 20.0f}});
    fresh->addEdge(down.a, down.b, down.factor, down.width);
    fresh->addEdge(under.a, under.b, under.factor, under.width);
    fresh->addEdge(back.a, back.b, back.factor, back.width);
    const auto viaUp = g1->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f);
    const auto viaUnder = g2->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f);
    const auto built = fresh->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f);
    float most = 0.0f, least = 0.0f;

    for (const glm::vec2& p : viaUp)
      most = std::max(most, p.y);

    for (const glm::vec2& p : viaUnder)
      least = std::min(least, p.y);

    CHECK(most > 5.0f);
    CHECK(least < -5.0f);
    CHECK(viaUnder.size() == built.size());
    bool same = viaUnder.size() == built.size();

    for (std::size_t k = 0; same && k < built.size(); ++k)
      same = glm::length(viaUnder[k] - built[k]) < 1e-5f;

    CHECK(same);
    CHECK(g2->edges().size() == 3u);
    // The one it was made from as it was: open ground, straight there.
    CHECK(g0->route({0.0f, 0.0f}, {40.0f, 0.0f}, 1.0f).size() == 2u);
    CHECK(g1->edges().size() == 2u);
  }

  return testing::report("coarseGraphTests");
}
