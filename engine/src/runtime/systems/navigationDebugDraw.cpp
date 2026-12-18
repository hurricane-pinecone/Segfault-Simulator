#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/runtime/facilities/debugDraw.h"
#include "engine/runtime/navigation/agentKind.h"
#include "engine/runtime/navigation/agentState.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/space.h"
#include "engine/runtime/systems/navigationSystem.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

/** The height debug lines are drawn at, in metres. */
constexpr float LINE_HEIGHT = 0.15f;

/**
 * A debug line colour.
 * @param r red, 0 to 1
 * @param g green, 0 to 1
 * @param b blue, 0 to 1
 * @param a opacity, 0 to 1
 * @return the colour, packed for debugDraw()
 */
uint32_t color(float r, float g, float b, float a = 1.0f)
{
  return facility::DebugDraw::pack({r, g, b, a});
}

/**
 * Draws a footprint's outline.
 * @param lines where it's drawn
 * @param f the footprint
 * @param z the height it's drawn at
 * @param c its colour
 */
void drawFootprint(facility::DebugDraw lines,
                   const nav::Footprint& f,
                   float z,
                   uint32_t c)
{
  const std::array<glm::vec2, 4> p = nav::cornersOf(f);

  for (int i = 0; i < 4; ++i)
    lines.line(glm::vec3(p[i], z), glm::vec3(p[(i + 1) % 4], z), c);
}

} // namespace

std::vector<ModuleSetting> NavigationSystem::settings()
{
  std::vector<ModuleSetting> out;
  const bool debug = debugFeatures::enabled();
  const auto toggle = [&](const char* label, bool& value)
  {
    ModuleSetting s;
    s.label = label;
    s.type = ModuleSetting::Type::Bool;
    s.enabled = debug;
    s.getBool = [&value] { return value; };
    s.setBool = [&value](bool v) { value = v; };
    out.push_back(std::move(s));
  };
  toggle("Draw paths", m_drawPaths);
  toggle("Draw claims", m_drawClaims);
  toggle("Draw blocked ways", m_drawBlocked);
  {
    ModuleSetting s;
    s.label = "Agents";
    s.type = ModuleSetting::Type::Text;
    s.getText = [this]
    {
      using State = nav::AgentStatus;
      // How many are in each state, Blocked being the last.
      std::array<int, static_cast<std::size_t>(State::Blocked) + 1> n{};
      int agents = 0;

      forEachTracked(
          [&](Entity::EntityId, const std::optional<Tracked>& t)
          {
            const NavAgentState* a =
                t->entity.getComponent<const NavAgentState>();

            if (!t->inFleet || !a)
              return;

            ++n[static_cast<std::size_t>(a->status)];
            ++agents;
          });

      const auto count = [&](State state)
      { return std::to_string(n[static_cast<std::size_t>(state)]); };
      return std::to_string(agents) + " (" + count(State::Moving) +
             " moving, " + count(State::Planning) + " planning, " +
             count(State::Yielding) + " giving way, " + count(State::Blocked) +
             " blocked)";
    };
    out.push_back(std::move(s));
  }
  forEachTracked(
      [&](Entity::EntityId id, const std::optional<Tracked>& t)
      {
        if (!t->inFleet)
          return;

        ModuleSetting s;
        s.label = "Agent " + std::to_string(id);
        s.type = ModuleSetting::Type::Text;
        s.getText = [this, id = id]
        {
          const NavAgentState* a = registry->getComponent<const NavAgentState>(
              registry->getEntity(id));

          if (!a)
            return std::string("gone");

          char buf[160];
          std::snprintf(buf,
                        sizeof buf,
                        "%s, %.1f m/s, plans %d (for traffic %d)",
                        nav::toString(a->status),
                        std::abs(a->speed()),
                        a->counters.plans,
                        a->counters.replans);
          return std::string(buf);
        };
        out.push_back(std::move(s));
      });

  return out;
}

void NavigationSystem::draw()
{
  if (!debugFeatures::enabled() ||
      !(m_drawPaths || m_drawClaims || m_drawBlocked))
    return;

  const facility::DebugDraw lines = debugDraw();

  if (!lines.enabled())
    return;

  forEachTracked(
      [&](Entity::EntityId id, const std::optional<Tracked>& t)
      {
        if (!t->inFleet)
          return;

        if (m_drawPaths)
          drawPaths(lines, id);

        if (m_drawClaims)
          drawClaims(lines, id);

        const NavAgentState* a = t->entity.getComponent<const NavAgentState>();

        if (m_drawBlocked && a && a->status == nav::AgentStatus::Blocked)
          drawBlocked(lines, id);
      });
}

void NavigationSystem::drawBlocked(facility::DebugDraw lines,
                                   Entity::EntityId id) const
{
  const NavAgentState* a =
      registry->getComponent<const NavAgentState>(registry->getEntity(id));

  if (!a)
    return;

  const uint32_t red = color(1.0f, 0.1f, 0.1f);
  const float z = LINE_HEIGHT + 0.05f;

  for (const nav::Footprint& f : a->footprint())
    drawFootprint(lines, f, z, red);

  for (const nav::Space::Hit& h : a->blockers)
  {
    lines.line(glm::vec3(h.point + glm::vec2(-0.5f, -0.5f), LINE_HEIGHT),
               glm::vec3(h.point + glm::vec2(0.5f, 0.5f), LINE_HEIGHT),
               red);
    lines.line(glm::vec3(h.point + glm::vec2(-0.5f, 0.5f), LINE_HEIGHT),
               glm::vec3(h.point + glm::vec2(0.5f, -0.5f), LINE_HEIGHT),
               red);
    lines.line(glm::vec3(h.point, 0.0f), glm::vec3(h.point, 3.0f), red);
  }
}

void NavigationSystem::drawClaims(facility::DebugDraw lines,
                                  Entity::EntityId id) const
{
  const NavAgentState* a =
      registry->getComponent<const NavAgentState>(registry->getEntity(id));

  if (!a)
    return;

  const uint32_t mine = a->status == nav::AgentStatus::Yielding
                            ? color(1.0f, 0.9f, 0.1f)
                            : color(0.6f, 0.6f, 1.0f, 0.6f);

  for (const nav::Footprint& f : a->footprint())
    drawFootprint(lines, f, LINE_HEIGHT, mine);

  const nav::AgentPath* path = a->path();

  if (!path)
    return;

  // Its footprint every 2 m along the stretch it claims ahead.
  const float s0 = a->along();
  const float ahead = 8.0f * std::max(1.0f, std::abs(a->speed()));
  float last = -1e9f;

  for (const nav::AgentPath::Sample& p : path->samples)
  {
    if (p.s <= s0 || p.s - last < 2.0f || p.s - s0 >= ahead)
      continue;

    last = p.s;

    for (const nav::Footprint& f : a->kind->footprint(a->spec, p.pose, p.hitch))
      drawFootprint(lines, f, LINE_HEIGHT, color(0.6f, 0.6f, 1.0f, 0.3f));
  }
}

void NavigationSystem::drawPaths(facility::DebugDraw lines,
                                 Entity::EntityId id) const
{
  const NavAgentState* a =
      registry->getComponent<const NavAgentState>(registry->getEntity(id));

  if (!a)
    return;

  if (const nav::AgentPath* path = a->path())
  {
    // A line every half metre or so, coloured by gear.
    const uint32_t forward = color(0.2f, 0.9f, 0.3f);
    const uint32_t back = color(1.0f, 0.55f, 0.1f);
    const std::vector<nav::AgentPath::Sample>& s = path->samples;
    float last = -1.0f;
    std::size_t from = 0;

    for (std::size_t k = 1; k < s.size(); ++k)
    {
      if (s[k].s - last < 0.5f && k + 1 != s.size())
        continue;

      lines.line(glm::vec3(s[from].pose.position, LINE_HEIGHT),
                 glm::vec3(s[k].pose.position, LINE_HEIGHT),
                 s[k].gear < 0 ? back : forward);
      from = k;
      last = s[k].s;
    }
  }

  for (const nav::AgentGoal& g : a->goals)
  {
    const glm::vec2 f = math::directionOf(g.pose.heading);
    lines.line(glm::vec3(g.pose.position, LINE_HEIGHT),
               glm::vec3(g.pose.position + 2.0f * f, LINE_HEIGHT),
               color(0.3f, 0.6f, 1.0f));
  }
}

} // namespace sfs
