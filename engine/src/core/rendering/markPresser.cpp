#include "engine/core/rendering/markPresser.h"

#include "engine/core/rendering/groundSurface.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/util/profiling.h"

#include <glm/glm/common.hpp>
#include <glm/glm/geometric.hpp>

#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>

namespace sfs
{

namespace
{

// How far a tyre's lugs stand proud (metres): a rut's floor that deep is
// left as its lugs marked it when its walls slump (PressSettings::tread).
constexpr float TREAD = 0.03f;
// Most presses for a mesh along the way it went since it last pressed
// (sliding, and rolling: each of more places, their lowest, if there are
// more).
constexpr int MOST_SWEEPS = 16;
constexpr int MOST_ROLLS = 4;
// The ground under a deformer is looked up at the corners of blocks of this
// many texels square (groundUnder()).
constexpr int GROUND_BLOCK = 4;

} // namespace

float SoftnessPatch::at(glm::vec2 point) const
{
  if (softness.empty())
    return 1.0f;

  const glm::vec2 last(size - 1);
  const glm::vec2 f =
      glm::clamp((point - origin) / spacing, glm::vec2(0.0f), last);
  const glm::ivec2 low = glm::min(glm::ivec2(f), glm::max(size - 2, 0));
  const glm::ivec2 high = glm::min(low + 1, size - 1);
  const glm::vec2 t = f - glm::vec2(low);
  const auto value = [this](int x, int y)
  { return softness[std::size_t(y) * size.x + x]; };
  return glm::mix(glm::mix(value(low.x, low.y), value(high.x, low.y), t.x),
                  glm::mix(value(low.x, high.y), value(high.x, high.y), t.x),
                  t.y);
}

void MarkPresser::press(DeformationMap& map,
                        const GroundSurface& surface,
                        const MarkPress& press)
{
  const Underside* bottom = &press.bottom;

  if (press.mesh)
  {
    SFS_PROFILE_SCOPE("deformation/underside");
    underside(*press.mesh, press.model, press.below, map.texel(), m_under);
    bottom = &m_under;
  }

  if (bottom->empty())
    return;

  const Ground ground{.map = map, .surface = surface, .press = press};
  placesAlong(press, map.texel());

  // All it goes over, and the ground under that.
  const Underside* over = bottom;

  if (m_shifts.size() > 1)
  {
    lowestOf(*bottom, m_shifts, m_swept);
    over = &m_swept;
  }

  groundUnder(ground, *over);
  pressAlong(ground, *bottom, *over);
}

const MarkPresser::Corner& MarkPresser::cornerAt(const Ground& ground,
                                                 const Underside& bottom,
                                                 int x,
                                                 int y,
                                                 int across)
{
  Corner& corner = m_corners[std::size_t(y) * across + x];

  if (corner.asked)
    return corner;

  corner.asked = true;
  const glm::vec2 point =
      ground.map.centerOf(bottom.from + glm::ivec2(x, y) * GROUND_BLOCK);
  corner.on = ground.surface.at(point, corner.triangle).has_value();
  corner.softness = glm::clamp(ground.press.softness.at(point), 0.0f, 1.0f);
  return corner;
}

float MarkPresser::footprintOf(const Ground& ground,
                               const Underside& piece,
                               glm::ivec2 from,
                               const Underside& over)
{
  // Each texel pressed down to its sink below the underside, deeper on soft
  // soil and where the tread presses.
  const MarkPress& press = ground.press;
  const glm::vec2 forward = glm::normalize(glm::vec2(press.model[0]) + 1e-9f);
  const glm::vec2 side(-forward.y, forward.x);
  const float response = glm::clamp(press.softnessResponse, 0.0f, 1.0f);
  m_footprint.from = from;
  m_footprint.size = piece.size;
  m_footprint.target.assign(
      piece.bottom.size(), std::numeric_limits<float>::quiet_NaN());
  m_footprint.coverage.assign(piece.coverage.begin(), piece.coverage.end());
  float deepest = 0.0f;

  for (int y = 0; y < piece.size.y; ++y)
    for (int x = 0; x < piece.size.x; ++x)
    {
      const std::size_t i = std::size_t(y) * piece.size.x + x;
      const glm::ivec2 at = from + glm::ivec2(x, y) - over.from;
      const std::size_t under = std::size_t(at.y) * over.size.x + at.x;

      if (std::isnan(piece.bottom[i]) || std::isnan(m_groundHeight[under]))
        continue;

      const float soft = m_groundSoftness[under];
      const float sink = press.sink * glm::mix(1.0f, soft, response);
      float pattern = 0.0f;

      if (press.tread)
      {
        const glm::vec2 c = ground.map.centerOf(from + glm::ivec2(x, y));
        const float size = glm::max(press.treadSize, 0.01f);
        const glm::vec2 uv =
            glm::vec2(glm::dot(c, forward), glm::dot(c, side)) / size;
        pattern = redAt(*press.tread, glm::fract(uv)) * press.treadDepth * soft;
      }

      m_footprint.target[i] =
          piece.bottom[i] - m_groundHeight[under] - sink - pattern;
      deepest = glm::min(deepest, m_footprint.target[i]);
    }

  return deepest;
}

void MarkPresser::groundInBlock(const Ground& ground,
                                const Underside& bottom,
                                glm::ivec2 first,
                                glm::ivec2 last,
                                const Corner* const (&corners)[4])
{
  const glm::ivec2 size = bottom.size;
  bool oneTriangle = true;

  for (const Corner* corner : corners)
    oneTriangle =
        oneTriangle && corner->on && corner->triangle == corners[0]->triangle;

  for (int y = first.y; y < last.y; ++y)
    for (int x = first.x; x < last.x; ++x)
    {
      const std::size_t i = std::size_t(y) * size.x + x;

      if (std::isnan(bottom.bottom[i]))
        continue;

      const glm::vec2 point =
          ground.map.centerOf(bottom.from + glm::ivec2(x, y));

      if (oneTriangle)
        m_groundHeight[i] =
            ground.surface.heightOn(corners[0]->triangle, point);
      else if (const std::optional<GroundSurface::Point> here =
                   ground.surface.at(point))
        m_groundHeight[i] = here->height;

      const glm::vec2 f = glm::vec2(glm::ivec2(x, y) - first) /
                          static_cast<float>(GROUND_BLOCK);
      m_groundSoftness[i] =
          glm::mix(glm::mix(corners[0]->softness, corners[1]->softness, f.x),
                   glm::mix(corners[2]->softness, corners[3]->softness, f.x),
                   f.y);
    }
}

void MarkPresser::groundUnder(const Ground& ground, const Underside& bottom)
{
  // Looked up at the corners of blocks of GROUND_BLOCK x GROUND_BLOCK texels
  // (each once, and only around texels under the deformer). Where a block's
  // corners are all on one of the surface's triangles, the texels between
  // are on its plane (else each is looked up); the softness is the corners'
  // between them (the same, where it's the same at all four: a game's
  // softness is asked for once a block, not for each texel).
  const glm::ivec2 size = bottom.size;
  const glm::ivec2 blocks = (size + GROUND_BLOCK - 1) / GROUND_BLOCK;
  const int across = blocks.x + 1;
  m_corners.assign(std::size_t(across) * (blocks.y + 1), Corner{});
  const std::size_t count = std::size_t(size.x) * size.y;
  m_groundHeight.assign(count, std::numeric_limits<float>::quiet_NaN());
  m_groundSoftness.assign(count, 0.0f);

  for (int by = 0; by < blocks.y; ++by)
    for (int bx = 0; bx < blocks.x; ++bx)
    {
      const glm::ivec2 first = glm::ivec2(bx, by) * GROUND_BLOCK;
      const glm::ivec2 last = glm::min(first + GROUND_BLOCK, size);
      bool any = false;

      for (int y = first.y; y < last.y && !any; ++y)
        for (int x = first.x; x < last.x && !any; ++x)
          any = !std::isnan(bottom.bottom[std::size_t(y) * size.x + x]);

      if (!any)
        continue;

      const Corner* const corners[4] = {
          &cornerAt(ground, bottom, bx, by, across),
          &cornerAt(ground, bottom, bx + 1, by, across),
          &cornerAt(ground, bottom, bx, by + 1, across),
          &cornerAt(ground, bottom, bx + 1, by + 1, across)};
      groundInBlock(ground, bottom, first, last, corners);
    }
}

void MarkPresser::lowestOf(const Underside& here,
                           std::span<const glm::ivec2> shifts,
                           Underside& out)
{
  glm::ivec2 low(std::numeric_limits<int>::max());
  glm::ivec2 high(std::numeric_limits<int>::lowest());

  for (const glm::ivec2 shift : shifts)
  {
    low = glm::min(low, here.from - shift);
    high = glm::max(high, here.from + here.size - shift);
  }

  out.from = low;
  out.size = high - low;
  out.bottom.assign(std::size_t(out.size.x) * out.size.y,
                    std::numeric_limits<float>::quiet_NaN());
  out.coverage.assign(out.bottom.size(), 0.0f);

  for (const glm::ivec2 shift : shifts)
  {
    const glm::ivec2 at = here.from - shift - out.from;

    for (int y = 0; y < here.size.y; ++y)
      for (int x = 0; x < here.size.x; ++x)
      {
        const std::size_t from = std::size_t(y) * here.size.x + x;
        const float z = here.bottom[from];

        if (std::isnan(z))
          continue;

        const std::size_t to = std::size_t(at.y + y) * out.size.x + at.x + x;

        if (std::isnan(out.bottom[to]) || z < out.bottom[to])
          out.bottom[to] = z;

        out.coverage[to] = glm::max(out.coverage[to], here.coverage[from]);
      }
  }
}

void MarkPresser::placesAlong(const MarkPress& press, float texel)
{
  // Pressed all along the way it went since it last pressed, its underside
  // moved back along it: sliding (a blade's edge), at each texel, so each
  // blade cuts a groove, not a row of dimples, and the soil it pushes aside
  // rises evenly along it; rolling, at each stride, where it went further
  // than two in a step, so its track's unbroken.
  const float moved = glm::length(press.motion);
  int places = 1;

  if (moved > 1e-6f && moved < press.farthest)
  {
    const float each = press.rolled ? press.stride : texel;

    if (!press.rolled || moved > 2.0f * press.stride)
      places = static_cast<int>(std::ceil(moved / glm::max(each, texel)));
  }

  m_shifts.clear();

  for (int k = 1; k <= places; ++k)
  {
    const glm::ivec2 shift =
        k >= places ? glm::ivec2(0)
                    : glm::ivec2(glm::round(
                          press.motion *
                          (1.0f - static_cast<float>(k) / places) / texel));

    if (m_shifts.empty() || shift != m_shifts.back())
      m_shifts.push_back(shift);
  }
}

void MarkPresser::pressAlong(const Ground& ground,
                             const Underside& bottom,
                             const Underside& over)
{
  // At most MOST_SWEEPS (MOST_ROLLS) presses, each of an even share of the
  // places along the way (their lowest) if there are more.
  const MarkPress& press = ground.press;
  const int count = static_cast<int>(m_shifts.size());
  const int presses = glm::min(count, press.rolled ? MOST_ROLLS : MOST_SWEEPS);
  const float ridgeMost = glm::max(0.01f, press.sunk * 0.4f);
  PressSettings settings;
  settings.motion = press.motion;
  settings.ridge = press.ridge;
  settings.ridgeWidth = glm::max(0.15f, press.sunk * 2.5f);
  settings.tread = press.rolled ? TREAD : 0.0f;

  for (int k = 0; k < presses; ++k)
  {
    // This press's share of the places: one, or the lowest of several.
    const int first = k * count / presses;
    const int end = (k + 1) * count / presses;
    const Underside* piece = &bottom;
    glm::ivec2 from = bottom.from - m_shifts[first];

    if (end - first > 1)
    {
      lowestOf(
          bottom,
          std::span<const glm::ivec2>(m_shifts).subspan(first, end - first),
          m_piece);
      piece = &m_piece;
      from = m_piece.from;
    }

    const float deepest = footprintOf(ground, *piece, from, over);
    // A wheel sunk deep (in mud) pushes its ridge up higher.
    settings.ridgeMost =
        press.rolled ? glm::max(ridgeMost, -0.4f * deepest) : ridgeMost;
    SFS_PROFILE_SCOPE("deformation/map press");
    ground.map.press(m_footprint, settings);
  }
}

} // namespace sfs
