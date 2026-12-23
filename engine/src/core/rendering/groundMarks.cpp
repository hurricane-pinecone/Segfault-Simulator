#include "engine/core/rendering/groundMarks.h"

#include "engine/core/rendering/groundSurface.h"
#include "engine/core/util/profiling.h"

#include <glm/glm/common.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <cmath>
#include <type_traits>
#include <utility>
#include <variant>

namespace sfs
{

namespace
{

constexpr int TILE = DeformationMap::TILE;
// Offsets this close are the same (metres): a flat texel, or one nothing's
// changed since.
constexpr float SAME = 1.0e-4f;
// The least weathering that's worth doing.
constexpr float LEAST_WEATHER = 1.0e-4f;

int64_t keyOf(glm::ivec2 tile)
{
  return (int64_t(tile.x) << 32) | uint32_t(tile.y);
}

// Rounded down, below zero too.
glm::ivec2 floorDiv(glm::ivec2 value, int by)
{
  return glm::ivec2(glm::floor(glm::vec2(value) / float(by)));
}

// Values on a grid, blended between them; past its edges, the nearest's.
float gridAt(const std::vector<float>& values,
             glm::vec2 origin,
             glm::ivec2 size,
             float spacing,
             glm::vec2 point)
{
  const glm::vec2 f = glm::clamp(
      (point - origin) / spacing, glm::vec2(0.0f), glm::vec2(size - 1));
  const glm::ivec2 low(f);
  const glm::ivec2 high = glm::min(low + 1, size - 1);
  const glm::vec2 t = f - glm::vec2(low);
  const auto value = [&](int x, int y)
  { return values[std::size_t(y) * size.x + x]; };
  return glm::mix(glm::mix(value(low.x, low.y), value(high.x, low.y), t.x),
                  glm::mix(value(low.x, high.y), value(high.x, high.y), t.x),
                  t.y);
}

// Whether a point's inside a polygon (its corners in order).
bool inside(const std::vector<glm::vec2>& area, glm::vec2 point)
{
  bool in = false;

  for (std::size_t i = 0, j = area.size() - 1; i < area.size(); j = i++)
  {
    const glm::vec2 a = area[i];
    const glm::vec2 b = area[j];

    if ((a.y > point.y) != (b.y > point.y) &&
        point.x < (b.x - a.x) * (point.y - a.y) / (b.y - a.y) + a.x)
      in = !in;
  }

  return in;
}

// Whether a grid's values are all there.
bool whole(const std::vector<float>& values, glm::ivec2 size, float spacing)
{
  return size.x > 0 && size.y > 0 && spacing > 0.0f &&
         values.size() == std::size_t(size.x) * size.y;
}

} // namespace

float GroundMarks::texelOf(int level)
{
  return DEFORMATION_TEXEL * static_cast<float>(SCALES[level]);
}

GroundMarks::Windows GroundMarks::windowsRound(glm::vec2 centre)
{
  Windows windows;

  for (int level = 0; level < LEVELS; ++level)
  {
    const float block = texelOf(level) * BLOCK;
    windows[level] =
        (glm::ivec2(glm::round(centre / block)) - WINDOW / BLOCK / 2) * BLOCK;
  }

  return windows;
}

GroundMarks::Shown GroundMarks::work(const Work& work)
{
  for (const MarkStep& step : work.steps)
    std::visit(
        [&](const auto& mark)
        {
          using Mark = std::decay_t<decltype(mark)>;

          if constexpr (std::is_same_v<Mark, MarkPress>)
          {
            if (work.surface)
              m_presser.press(m_map, *work.surface, mark);
          }
          else if constexpr (std::is_same_v<Mark, GroundImprint>)
            imprint(mark, work.mostImprints);
          else if constexpr (std::is_same_v<Mark, GroundLevelling>)
            level(mark);
          else
            weather(mark);
        },
        step);

  weatherSome();
  m_map.takeChanged(m_changed);
  coarsen();

  Shown shown;
  shown.changed = !m_changed.empty();
  shown.deepest = m_map.deepest();
  shown.bare = m_map.empty();
  shown.more = !m_weathering.empty();
  constexpr int WIDEST = TILE / SCALES.back();
  shown.marked = m_map.anyTileIn(
      floorDiv(work.windows.back(), WIDEST), glm::ivec2(WINDOW / WIDEST));
  shown.near = m_map.anyTileIn(
      floorDiv(work.windows[0], TILE), glm::ivec2(WINDOW / TILE));
  shown.windows = work.windows;

  if (work.fresh)
    m_windows.reset();

  SFS_PROFILE_SCOPE("deformation/windows");

  for (int level = 0; level < LEVELS; ++level)
    window(work, level, shown);

  m_windows = work.windows;
  return shown;
}

bool GroundMarks::block(const Block& block, std::vector<uint16_t>& halves) const
{
  // The tiles over it, as many each way as its scale, each giving so many
  // texels.
  const int tiles = SCALES[block.level];
  const int across = TILE / tiles;
  const glm::ivec2 first = floorDiv(block.from, across);

  if (!m_map.anyTileIn(first, glm::ivec2(tiles)))
    return false;

  const std::size_t start = halves.size();
  halves.resize(start + std::size_t(BLOCK) * BLOCK, 0);

  if (block.level == 0)
  {
    m_map.halves(first, std::span(halves).subspan(start));
    return true;
  }

  for (int ty = 0; ty < tiles; ++ty)
    for (int tx = 0; tx < tiles; ++tx)
    {
      const auto at = m_coarse.find(keyOf(first + glm::ivec2(tx, ty)));

      if (at == m_coarse.end())
        continue;

      const std::vector<float>& values = at->second[block.level - 1];

      for (int y = 0; y < across; ++y)
        for (int x = 0; x < across; ++x)
          halves[start + std::size_t(ty * across + y) * BLOCK + tx * across +
                 x] = toHalf(values[y * across + x]);
    }

  return true;
}

void GroundMarks::coarsen()
{
  for (const glm::ivec2 tile : m_changed)
  {
    if (!m_map.anyTileIn(tile, glm::ivec2(1)))
    {
      m_coarse.erase(keyOf(tile));
      continue;
    }

    Coarse& coarse = m_coarse[keyOf(tile)];

    // Each from the one before it.
    for (int level = 1; level < LEVELS; ++level)
    {
      const int step = SCALES[level] / SCALES[level - 1];
      const int across = TILE / SCALES[level];
      const int finer = TILE / SCALES[level - 1];
      const float share = 1.0f / static_cast<float>(step * step);
      std::vector<float>& values = coarse[level - 1];
      values.assign(std::size_t(across) * across, 0.0f);

      for (int y = 0; y < finer; ++y)
        for (int x = 0; x < finer; ++x)
          values[y / step * across + x / step] +=
              share * (level == 1 ? m_map.at(tile * TILE + glm::ivec2(x, y))
                                  : coarse[level - 2][y * finer + x]);
    }
  }
}

void GroundMarks::imprint(const GroundImprint& mark, std::size_t most)
{
  if (mark.depth <= 0.0f)
    return;

  PressSettings rim;
  rim.ridge = mark.ridge;
  rim.ridgeMost = mark.ridgeMost;
  rim.ridgeWidth = mark.ridgeWidth;

  // The ground it's in and its rim, as it was and as it's left.
  const float reach =
      0.5f * glm::length(mark.size) + mark.ridgeWidth + 2.0f * m_map.texel();
  Kept kept;
  kept.from = m_map.texelOf(mark.centre - reach);
  kept.size = m_map.texelOf(mark.centre + reach) - kept.from + 1;
  const auto read = [&](std::vector<float>& into)
  {
    into.reserve(std::size_t(kept.size.x) * kept.size.y);

    for (int y = 0; y < kept.size.y; ++y)
      for (int x = 0; x < kept.size.x; ++x)
        into.push_back(m_map.at(kept.from + glm::ivec2(x, y)));
  };
  read(kept.before);
  m_map.stamp(
      mark.centre, mark.heading, mark.size, mark.depth, mark.shape.get(), rim);
  read(kept.after);
  m_imprints.push_back(std::move(kept));

  while (m_imprints.size() > most)
    smoothOldest();
}

void GroundMarks::level(const GroundLevelling& mark)
{
  if (mark.area.size() < 3 || mark.depth <= 0.0f)
    return;

  const bool shared = whole(mark.share, mark.size, mark.spacing);
  glm::vec2 low = mark.area.front();
  glm::vec2 high = low;

  for (const glm::vec2 corner : mark.area)
  {
    low = glm::min(low, corner);
    high = glm::max(high, corner);
  }

  const glm::ivec2 from = m_map.texelOf(low);
  const glm::ivec2 to = m_map.texelOf(high);
  const glm::ivec2 lastTile = DeformationMap::tileOf(to);

  // Only its tiles with marks in them.
  for (glm::ivec2 tile = DeformationMap::tileOf(from); tile.y <= lastTile.y;
       ++tile.y)
    for (tile.x = DeformationMap::tileOf(from).x; tile.x <= lastTile.x;
         ++tile.x)
    {
      if (!m_map.anyTileIn(tile, glm::ivec2(1)))
        continue;

      const glm::ivec2 first = glm::max(from, tile * TILE);
      const glm::ivec2 last = glm::min(to, tile * TILE + TILE - 1);

      for (int y = first.y; y <= last.y; ++y)
        for (int x = first.x; x <= last.x; ++x)
        {
          const float now = m_map.at({x, y});

          if (now == 0.0f)
            continue;

          const glm::vec2 point = m_map.centerOf({x, y});

          if (!inside(mark.area, point))
            continue;

          const float share =
              shared
                  ? gridAt(
                        mark.share, mark.origin, mark.size, mark.spacing, point)
                  : 1.0f;

          if (share <= 0.0f)
            continue;

          const float worked =
              now < 0.0f ? glm::min(now + mark.depth, 0.0f) : 0.0f;
          m_map.set({x, y}, glm::mix(now, worked, glm::min(share, 1.0f)));
        }
    }
}

void GroundMarks::smoothOldest()
{
  const Kept& old = m_imprints.front();
  std::size_t i = 0;

  for (int y = 0; y < old.size.y; ++y)
    for (int x = 0; x < old.size.x; ++x, ++i)
    {
      const glm::ivec2 texel = old.from + glm::ivec2(x, y);

      if (std::abs(m_map.at(texel) - old.after[i]) < SAME)
        m_map.set(texel, old.before[i]);
    }

  m_imprints.pop_front();
}

void GroundMarks::weather(const GroundWeathering& mark)
{
  if (!whole(mark.amount, mark.size, mark.spacing))
    return;

  // Whatever the last weather hadn't reached yet has this one's instead.
  m_weather = mark;
  m_weathering = m_map.tiles();
}

void GroundMarks::weatherSome()
{
  m_tiles.clear();
  m_corners.clear();

  while (!m_weathering.empty() && m_tiles.size() < MOST_WEATHERED)
  {
    const glm::ivec2 tile = m_weathering.back();
    m_weathering.pop_back();
    const glm::vec2 low = m_map.centerOf(tile * TILE);
    const glm::vec2 high = m_map.centerOf(tile * TILE + TILE - 1);
    const auto amount = [this](glm::vec2 point)
    {
      return glm::clamp(gridAt(m_weather.amount,
                               m_weather.origin,
                               m_weather.size,
                               m_weather.spacing,
                               point),
                        0.0f,
                        1.0f);
    };
    const glm::vec4 corners(amount(low),
                            amount({high.x, low.y}),
                            amount({low.x, high.y}),
                            amount(high));

    if (glm::all(glm::lessThan(corners, glm::vec4(LEAST_WEATHER))))
      continue;

    m_tiles.push_back(tile);
    m_corners.push_back(corners);
  }

  if (!m_tiles.empty())
    m_map.relax(m_tiles, m_corners);
}

void GroundMarks::window(const Work& work, int level, Shown& shown)
{
  constexpr int BLOCKS = WINDOW / BLOCK;
  std::vector<bool>& drawn = m_drawn[level];

  // New textures start flat.
  if (!m_windows)
    drawn.assign(std::size_t(BLOCKS) * BLOCKS, false);

  // Which of its blocks changed: those over a changed tile.
  std::vector<bool> changed(std::size_t(BLOCKS) * BLOCKS, false);
  const glm::ivec2 first = floorDiv(work.windows[level], BLOCK);
  const int tiles = SCALES[level];

  for (const glm::ivec2 tile : m_changed)
    if (const glm::ivec2 at = floorDiv(tile, tiles) - first;
        at.x >= 0 && at.y >= 0 && at.x < BLOCKS && at.y < BLOCKS)
      changed[std::size_t(at.y) * BLOCKS + at.x] = true;

  for (int y = 0; y < BLOCKS; ++y)
    for (int x = 0; x < BLOCKS; ++x)
    {
      const glm::ivec2 here = first + glm::ivec2(x, y);
      bool come = true;

      if (m_windows)
      {
        const glm::ivec2 was = here - floorDiv((*m_windows)[level], BLOCK);
        come = was.x < 0 || was.y < 0 || was.x >= BLOCKS || was.y >= BLOCKS;
      }

      if (!come && !changed[std::size_t(y) * BLOCKS + x])
        continue;

      // Where it wraps to: written if it has marks, or had some there.
      const glm::ivec2 wrapped = ((here % BLOCKS) + BLOCKS) % BLOCKS;
      const std::size_t slot = std::size_t(wrapped.y) * BLOCKS + wrapped.x;
      const Block block{.from = here * BLOCK, .level = level};
      const bool marked = this->block(block, shown.halves);

      if (!marked && !drawn[slot])
        continue;

      if (!marked)
        shown.halves.resize(
            shown.halves.size() + std::size_t(BLOCK) * BLOCK, 0);

      drawn[slot] = marked;
      shown.blocks.push_back(block);
    }
}

} // namespace sfs
