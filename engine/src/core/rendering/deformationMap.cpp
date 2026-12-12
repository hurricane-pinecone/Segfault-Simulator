#include "engine/core/rendering/deformationMap.h"

#include "engine/core/rendering/mesh.h"
#include "engine/core/util/profiling.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

constexpr int TILE_TEXELS = DeformationMap::TILE * DeformationMap::TILE;
// Offsets nearer 0 than this (metres) are flat ground.
constexpr float FLAT = 0.0005f;
// A texel the deformer's underside is within this of (metres) is under it:
// it neither rises in a ridge nor counts as clear ground.
constexpr float UNDER = 0.01f;
// A texel this far down (metres) is a rut already: soil isn't pushed up
// into it.
constexpr float IN_RUT = 0.005f;

// A texel the soil rises at beside what's pressed, and how much of it.
struct Rise
{
  glm::ivec2 texel;
  float weight;
};

// What pressing works in, kept between presses (one for each thread) so it
// doesn't allocate each time.
struct PressScratch
{
  std::vector<uint8_t> held;
  std::vector<float> height;
  std::vector<uint8_t> pressed;
  std::vector<Rise> rises;
  std::vector<glm::ivec2> source;
  std::vector<uint8_t> under;
  std::vector<float> was;
};

// None found yet: a texel index far beyond any grid's.
constexpr int FAR_AWAY = std::numeric_limits<int>::max() / 4;

int floorDiv(int value, int by)
{
  return value >= 0 ? value / by : -((-value + by - 1) / by);
}

PressScratch& pressScratch()
{
  thread_local PressScratch scratch;
  return scratch;
}

// The square of the distance between two texels.
int distance2(glm::ivec2 a, glm::ivec2 b)
{
  const glm::ivec2 d = a - b;
  return d.x * d.x + d.y * d.y;
}

// One sweep of nearestPressed()'s distance transform, `step` 1 from the first
// row and column, -1 from the last: each texel takes its neighbours' nearest
// (the one before it in its row, and the three beside it in the row before)
// where nearer than its own.
void sweepNearest(std::vector<glm::ivec2>& source, glm::ivec2 size, int step)
{
  const int y0 = step > 0 ? 0 : size.y - 1;
  const int x0 = step > 0 ? 0 : size.x - 1;

  for (int y = y0; y >= 0 && y < size.y; y += step)
  {
    glm::ivec2* row = source.data() + std::size_t(y) * size.x;
    const int before = y - step;
    const glm::ivec2* last = before >= 0 && before < size.y
                                 ? source.data() + std::size_t(before) * size.x
                                 : nullptr;

    for (int x = x0; x >= 0 && x < size.x; x += step)
    {
      const glm::ivec2 here(x, y);
      glm::ivec2& best = row[x];
      int bestDistance = best.x == FAR_AWAY ? 0 : distance2(here, best);
      const auto consider = [&](glm::ivec2 theirs)
      {
        if (theirs.x == FAR_AWAY)
          return;

        const int distance = distance2(here, theirs);

        if (best.x == FAR_AWAY || distance < bestDistance)
        {
          best = theirs;
          bestDistance = distance;
        }
      };
      const int back = x - step;
      const int ahead = x + step;
      const bool hasBack = back >= 0 && back < size.x;

      if (hasBack)
        consider(row[back]);

      if (!last)
        continue;

      if (hasBack)
        consider(last[back]);

      consider(last[x]);

      if (ahead >= 0 && ahead < size.x)
        consider(last[ahead]);
    }
  }
}

// Each texel's nearest pressed one (`size` texels from `origin`, in a
// footprint `across` texels wide; those pressed are in `first` to `last`),
// into `source` as its place from `origin` (FAR_AWAY: none): two sweeps of
// a distance transform.
void nearestPressed(const std::vector<uint8_t>& pressed,
                    int across,
                    glm::ivec2 first,
                    glm::ivec2 last,
                    glm::ivec2 origin,
                    glm::ivec2 size,
                    std::vector<glm::ivec2>& source)
{
  source.assign(std::size_t(size.x) * size.y, glm::ivec2(FAR_AWAY));

  for (int y = first.y; y <= last.y; ++y)
    for (int x = first.x; x <= last.x; ++x)
      if (pressed[std::size_t(y) * across + x])
        source[std::size_t(y - origin.y) * size.x + x - origin.x] =
            glm::ivec2(x, y) - origin;

  sweepNearest(source, size, 1);
  sweepNearest(source, size, -1);
}

// A texel's index in its tile.
int indexInTile(glm::ivec2 texel)
{
  const glm::ivec2 tile(floorDiv(texel.x, DeformationMap::TILE),
                        floorDiv(texel.y, DeformationMap::TILE));
  const glm::ivec2 local = texel - tile * DeformationMap::TILE;
  return local.y * DeformationMap::TILE + local.x;
}

// How much of the soil pushed out rises at a texel `distance` from its
// nearest pressed one (`from` the way to it), within `reach` texels: most
// near the edge, and with the deformer moving (`moving` fast, its `heading`)
// to the sides only, none ahead (it would only be pressed again next frame,
// piling up in waves) or behind.
float riseWeight(float distance,
                 int reach,
                 glm::ivec2 from,
                 float moving,
                 glm::vec2 heading)
{
  float weight = 1.0f - (distance - 1.0f) / static_cast<float>(reach);

  if (moving > 1e-6f)
  {
    const glm::vec2 out = -glm::vec2(from) / std::max(distance, 1e-6f);
    weight *=
        std::clamp(1.0f - 1.25f * std::abs(glm::dot(out, heading)), 0.0f, 1.0f);
  }

  return weight;
}

// Two neighbouring texels of slump()'s heights (a, b) evened out where
// they're steeper than `most` (a texel's rise), but not between two held
// ones, nor where both are below `floor`: half the excess each way (all of
// it into or out of the free one beside a held one), and a little less, so
// it settles.
void settle(std::vector<float>& height,
            const std::vector<uint8_t>& held,
            std::size_t a,
            std::size_t b,
            float most,
            float floor)
{
  const float drop = height[a] - height[b];

  if (std::abs(drop) <= most || (held[a] && held[b]) ||
      std::max(height[a], height[b]) < floor)
    return;

  float move = (std::abs(drop) - most) * 0.4f * (drop > 0 ? 1.0f : -1.0f);

  if (held[a] || held[b])
    move *= 2.0f;

  if (!held[a])
    height[a] -= move;

  if (!held[b])
    height[b] += move;
}

// slump()'s heights (`size` texels) evened out a few times over: each texel
// with the one after it along x, then along y (settle()).
void settleAll(std::vector<float>& height,
               const std::vector<uint8_t>& held,
               glm::ivec2 size,
               float most,
               float floor)
{
  const std::size_t across = std::size_t(size.x);

  for (int pass = 0; pass < 3; ++pass)
    for (int y = 0; y < size.y; ++y)
    {
      const std::size_t row = std::size_t(y) * across;
      const bool lastRow = y + 1 >= size.y;

      for (std::size_t x = 0; x < across; ++x)
      {
        if (x + 1 < across)
          settle(height, held, row + x, row + x + 1, most, floor);

        if (!lastRow)
          settle(height, held, row + x, row + x + across, most, floor);
      }
    }
}

} // namespace

float redAt(const TextureData& image, glm::vec2 uv)
{
  if (image.empty() ||
      image.rgba.size() < std::size_t(image.width) * image.height * 4)
    return 0.0f;

  const glm::vec2 at = glm::clamp(uv, glm::vec2(0.0f), glm::vec2(1.0f)) *
                           glm::vec2(image.width, image.height) -
                       0.5f;
  const glm::ivec2 low(glm::floor(at));
  const glm::vec2 f = at - glm::vec2(low);
  const auto texel = [&](int x, int y)
  {
    x = std::clamp(x, 0, static_cast<int>(image.width) - 1);
    y = std::clamp(y, 0, static_cast<int>(image.height) - 1);
    return image.rgba[(std::size_t(y) * image.width + x) * 4] / 255.0f;
  };
  return glm::mix(
      glm::mix(texel(low.x, low.y), texel(low.x + 1, low.y), f.x),
      glm::mix(texel(low.x, low.y + 1), texel(low.x + 1, low.y + 1), f.x),
      f.y);
}

namespace
{

struct Reader
{
  std::span<const uint8_t> bytes;
  std::size_t at = 0;
  bool ok = true;

  uint64_t varint()
  {
    uint64_t value = 0;

    for (int shift = 0; shift < 64; shift += 7)
    {
      if (at >= bytes.size())
        break;

      const uint8_t byte = bytes[at++];
      value |= static_cast<uint64_t>(byte & 0x7f) << shift;

      if (!(byte & 0x80))
        return value;
    }

    ok = false;
    return 0;
  }
  int64_t signedValue()
  {
    const uint64_t raw = varint();
    return static_cast<int64_t>(raw >> 1) ^ -static_cast<int64_t>(raw & 1);
  }
  float number()
  {
    if (at + 4 > bytes.size())
    {
      ok = false;
      return 0.0f;
    }

    float value = 0.0f;
    std::memcpy(&value, bytes.data() + at, 4);
    at += 4;
    return value;
  }
};

constexpr uint8_t MAGIC[4] = {'S', 'F', 'D', 'M'};
constexpr uint8_t VERSION = 1;

// Bytes for save(): unsigned LEB128, and signed values zigzagged into it.
void putVarint(std::vector<uint8_t>& out, uint64_t value)
{
  while (value >= 0x80)
  {
    out.push_back(static_cast<uint8_t>(value | 0x80));
    value >>= 7;
  }

  out.push_back(static_cast<uint8_t>(value));
}

void putSigned(std::vector<uint8_t>& out, int64_t value)
{
  putVarint(
      out,
      (static_cast<uint64_t>(value) << 1) ^ static_cast<uint64_t>(value >> 63));
}

void putFloat(std::vector<uint8_t>& out, float value)
{
  uint8_t bytes[4];
  std::memcpy(bytes, &value, 4);
  out.insert(out.end(), bytes, bytes + 4);
}

} // namespace

DeformationMap::DeformationMap(float texel) : m_texel(std::max(texel, 1e-3f)) {}

glm::vec2 DeformationMap::centerOf(glm::ivec2 texel) const
{
  return (glm::vec2(texel) + 0.5f) * m_texel;
}

glm::ivec2 DeformationMap::texelOf(glm::vec2 point) const
{
  return glm::ivec2(glm::floor(point / m_texel));
}

glm::ivec2 DeformationMap::tileOf(glm::ivec2 texel)
{
  return {floorDiv(texel.x, TILE), floorDiv(texel.y, TILE)};
}

int64_t DeformationMap::keyOf(glm::ivec2 tile)
{
  return (static_cast<int64_t>(tile.y) << 32) ^
         static_cast<int64_t>(static_cast<uint32_t>(tile.x));
}

namespace
{
glm::ivec2 tileOfKey(int64_t key)
{
  return {static_cast<int32_t>(static_cast<uint32_t>(key)),
          static_cast<int32_t>(key >> 32)};
}
} // namespace

bool DeformationMap::anyTileIn(glm::ivec2 first, glm::ivec2 count) const
{
  if (count.x <= 0 || count.y <= 0 || m_tiles.empty())
    return false;

  // Whichever is fewer: the block's tiles looked up, or the map's checked.
  if (static_cast<std::size_t>(count.x) * static_cast<std::size_t>(count.y) <
      m_tiles.size())
  {
    for (int y = 0; y < count.y; ++y)
      for (int x = 0; x < count.x; ++x)
        if (m_tiles.contains(keyOf(first + glm::ivec2(x, y))))
          return true;

    return false;
  }

  for (const auto& [key, tile] : m_tiles)
  {
    const glm::ivec2 at = tileOfKey(key) - first;

    if (at.x >= 0 && at.y >= 0 && at.x < count.x && at.y < count.y)
      return true;
  }

  return false;
}

float DeformationMap::at(glm::ivec2 texel) const
{
  const Tile* tile = tileAt(tileOf(texel));
  return tile ? (*tile)[indexInTile(texel)] : 0.0f;
}

float DeformationMap::at(glm::ivec2 texel, Cursor& cursor)
{
  const glm::ivec2 tile = tileOf(texel);

  if (const int64_t key = keyOf(tile); key != cursor.key)
  {
    cursor.key = key;
    cursor.tile = tileAt(tile);
  }

  return cursor.tile ? (*cursor.tile)[indexInTile(texel)] : 0.0f;
}

void DeformationMap::clear(glm::vec2 low, glm::vec2 high)
{
  const glm::vec2 corners[4] = {low, {high.x, low.y}, high, {low.x, high.y}};
  clear(corners);
}

void DeformationMap::clear(std::span<const glm::vec2> polygon)
{
  if (polygon.size() < 3)
    return;

  glm::vec2 low = polygon[0];
  glm::vec2 high = polygon[0];

  for (const glm::vec2& p : polygon)
  {
    low = glm::min(low, p);
    high = glm::max(high, p);
  }

  const auto inside = [&](glm::vec2 p)
  {
    bool in = false;

    for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++)
    {
      const glm::vec2 a = polygon[i];
      const glm::vec2 b = polygon[j];

      if ((a.y > p.y) != (b.y > p.y) &&
          p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x)
        in = !in;
    }

    return in;
  };
  const glm::ivec2 from = tileOf(texelOf(low));
  const glm::ivec2 to = tileOf(texelOf(high));
  std::vector<glm::ivec2> touched;

  for (int ty = from.y; ty <= to.y; ++ty)
    for (int tx = from.x; tx <= to.x; ++tx)
    {
      Tile* tile = tileAt({tx, ty});

      if (!tile)
        continue;

      bool any = false;

      for (int y = 0; y < TILE; ++y)
        for (int x = 0; x < TILE; ++x)
        {
          float& value = (*tile)[y * TILE + x];

          if (value != 0.0f &&
              inside(centerOf(glm::ivec2(tx, ty) * TILE + glm::ivec2(x, y))))
          {
            value = 0.0f;
            any = true;
          }
        }

      if (any)
      {
        markChanged(keyOf({tx, ty}));
        touched.push_back({tx, ty});
      }
    }

  dropFlat(touched);
}

void DeformationMap::clearAll()
{
  for (const auto& [key, tile] : m_tiles)
    markChanged(key);

  m_tiles.clear();
  m_deepest = 0.0f;
}

void DeformationMap::dropFlat(std::span<const glm::ivec2> tiles)
{
  for (const glm::ivec2 tile : tiles)
  {
    const auto it = m_tiles.find(keyOf(tile));

    if (it == m_tiles.end())
      continue;

    if (std::all_of(it->second.begin(),
                    it->second.end(),
                    [](float v) { return std::abs(v) < FLAT; }))
      m_tiles.erase(it);
  }

  if (m_tiles.empty())
    m_deepest = 0.0f;
}

void DeformationMap::halves(glm::ivec2 tile, std::span<uint16_t> out) const
{
  const Tile* from = tileAt(tile);
  const std::size_t count = std::min<std::size_t>(out.size(), TILE_TEXELS);

  if (!from)
  {
    std::fill(out.begin(), out.begin() + count, uint16_t(0));
    return;
  }

  for (std::size_t i = 0; i < count; ++i)
    out[i] = toHalf((*from)[i]);
}

bool DeformationMap::load(std::span<const uint8_t> bytes)
{
  m_tiles.clear();
  m_deepest = 0.0f;
  m_changed.clear();

  if (bytes.size() < 5 ||
      !std::equal(std::begin(MAGIC), std::end(MAGIC), bytes.begin()) ||
      bytes[4] != VERSION)
    return false;

  Reader in{bytes, 5};
  const float texel = in.number();
  const float deepest = in.number();
  const uint64_t tiles = in.varint();

  if (!in.ok || texel <= 0.0f || tiles > (uint64_t(1) << 24))
    return false;

  std::unordered_map<int64_t, Tile> read;

  for (uint64_t t = 0; t < tiles && in.ok; ++t)
  {
    glm::ivec2 at;
    at.x = static_cast<int>(in.signedValue());
    at.y = static_cast<int>(in.signedValue());
    Tile tile(TILE_TEXELS, 0.0f);
    int i = 0;
    int64_t last = 0;

    while (i < TILE_TEXELS && in.ok)
    {
      const uint64_t flat = in.varint();
      const uint64_t values = in.varint();

      if (flat + values == 0 || i + flat + values > uint64_t(TILE_TEXELS))
      {
        in.ok = false;
        break;
      }

      i += static_cast<int>(flat);

      for (uint64_t k = 0; k < values; ++k)
      {
        last += in.signedValue();
        tile[i++] = static_cast<float>(last) / 1000.0f;
      }
    }

    read.emplace(keyOf(at), std::move(tile));
  }

  if (!in.ok)
    return false;

  m_texel = texel;
  m_deepest = std::min(deepest, 0.0f);
  m_tiles = std::move(read);

  for (const auto& [key, tile] : m_tiles)
    markChanged(key);

  return true;
}

std::vector<float>
DeformationMap::lowestOver(glm::vec2 origin, float texel, glm::ivec2 size) const
{
  std::vector<float> out(
      std::size_t(std::max(size.x, 0)) * std::max(size.y, 0), 0.0f);

  if (out.empty() || texel <= 0.0f)
    return out;

  for (const auto& [key, tile] : m_tiles)
  {
    const glm::ivec2 corner = tileOfKey(key) * TILE;

    for (int y = 0; y < TILE; ++y)
      for (int x = 0; x < TILE; ++x)
      {
        const float value = tile[y * TILE + x];

        if (value >= 0.0f)
          continue;

        const glm::ivec2 at(
            glm::floor((centerOf(corner + glm::ivec2(x, y)) - origin) / texel));

        if (at.x < 0 || at.y < 0 || at.x >= size.x || at.y >= size.y)
          continue;

        float& lowest = out[std::size_t(at.y) * size.x + at.x];
        lowest = std::min(lowest, value);
      }
  }

  return out;
}

DeformationMap::Tile& DeformationMap::makeTile(glm::ivec2 tile)
{
  Tile& made = m_tiles[keyOf(tile)];

  if (made.empty())
    made.assign(TILE_TEXELS, 0.0f);

  return made;
}

void DeformationMap::markChanged(int64_t key)
{
  m_changed.insert(key);
  m_revised.insert(key);
}

float DeformationMap::press(const Footprint& footprint,
                            const PressSettings& settings)
{
  const std::size_t count = std::size_t(std::max(footprint.size.x, 0)) *
                            std::max(footprint.size.y, 0);

  if (footprint.empty() || footprint.target.size() != count)
    return 0.0f;

  // Down to the targets: what's under the deformer, and what it pressed.
  Cursor cursor;
  PressScratch& scratch = pressScratch();
  std::vector<uint8_t>& under = scratch.under;
  std::vector<uint8_t>& pressed = scratch.pressed;
  under.assign(count, 0);
  pressed.assign(count, 0);
  float pressedOut = 0.0f; // summed heights
  // The rectangle of those pressed (in the footprint).
  glm::ivec2 first(std::numeric_limits<int>::max());
  glm::ivec2 last(std::numeric_limits<int>::lowest());

  for (int y = 0; y < footprint.size.y; ++y)
    for (int x = 0; x < footprint.size.x; ++x)
    {
      const std::size_t i = std::size_t(y) * footprint.size.x + x;
      float target = footprint.target[i];

      if (std::isnan(target))
        continue;

      const glm::ivec2 texel = footprint.from + glm::ivec2(x, y);
      const float now = at(texel, cursor);
      const float cover = footprint.coverage.size() == count
                              ? std::clamp(footprint.coverage[i], 0.0f, 1.0f)
                              : 1.0f;

      if (target > now + UNDER)
        continue;

      if (cover > 0.0f)
        under[i] = 1;

      // Part of it pressed: part way down.
      target = std::max(
          now + (std::min(target, now) - now) * cover, -DEEPEST_DEFORMATION);

      if (target >= now)
        continue;

      set(texel, target, cursor);
      pressedOut += now - target;
      pressed[i] = 1;
      first = glm::min(first, glm::ivec2(x, y));
      last = glm::max(last, glm::ivec2(x, y));
    }

  const float area = m_texel * m_texel;

  if (pressedOut > 0.0f && settings.ridge > 0.0f)
  {
    SFS_PROFILE_SCOPE("deformation/push up");
    pushUp(footprint, under, pressed, first, last, pressedOut, settings);
  }

  if (pressedOut > 0.0f)
  {
    SFS_PROFILE_SCOPE("deformation/slump");
    slump(footprint, under, first, last, settings);
  }

  return pressedOut * area;
}

void DeformationMap::pushUp(const Footprint& footprint,
                            const std::vector<uint8_t>& under,
                            const std::vector<uint8_t>& pressed,
                            glm::ivec2 first,
                            glm::ivec2 last,
                            float pressedOut,
                            const PressSettings& settings)
{
  // The soil pushed out rises around what was pressed, within its reach:
  // most near the edge and to the sides of the way it's going, not into
  // ruts or under the deformer itself.
  const int reach =
      std::max(1, static_cast<int>(std::lround(settings.ridgeWidth / m_texel)));
  const float moving = glm::length(settings.motion);
  const glm::vec2 heading =
      moving > 1e-6f ? settings.motion / moving : glm::vec2(0.0f);
  PressScratch& scratch = pressScratch();
  std::vector<Rise>& rises = scratch.rises;
  rises.clear();
  Cursor cursor;
  float total = 0.0f;
  // Each texel's nearest pressed one, over those pressed and their reach
  // (from `origin`, in the footprint).
  const glm::ivec2 origin = first - reach;
  const glm::ivec2 size = last - first + 1 + 2 * reach;
  std::vector<glm::ivec2>& source = scratch.source;
  nearestPressed(pressed, footprint.size.x, first, last, origin, size, source);

  for (int y = origin.y; y < origin.y + size.y; ++y)
    for (int x = origin.x; x < origin.x + size.x; ++x)
    {
      const bool inside =
          x >= 0 && y >= 0 && x < footprint.size.x && y < footprint.size.y;

      if (inside && under[std::size_t(y) * footprint.size.x + x])
        continue;

      // The nearest texel pressed.
      const glm::ivec2 here = glm::ivec2(x, y) - origin;
      const glm::ivec2 nearestAt =
          source[std::size_t(here.y) * size.x + here.x];

      if (nearestAt.x == FAR_AWAY)
        continue;

      const glm::ivec2 from = nearestAt - here;
      const int nearest = distance2(here, nearestAt);
      const float distance = std::sqrt(static_cast<float>(nearest));

      if (distance > static_cast<float>(reach))
        continue;

      const glm::ivec2 texel = footprint.from + glm::ivec2(x, y);
      const float now = at(texel, cursor);

      if (now < -IN_RUT || now >= settings.ridgeMost)
        continue;

      const float weight = riseWeight(distance, reach, from, moving, heading);

      if (weight <= 0.0f)
        continue;

      rises.push_back({texel, weight});
      total += weight;
    }

  if (total <= 0.0f)
    return;

  const float share = pressedOut * std::clamp(settings.ridge, 0.0f, 1.0f);

  for (const Rise& rise : rises)
  {
    const float now = at(rise.texel, cursor);
    set(rise.texel,
        std::min(now + share * rise.weight / total, settings.ridgeMost),
        cursor);
  }
}

void DeformationMap::relax(float smooth, float fade)
{
  smooth = std::clamp(smooth, 0.0f, 1.0f);
  fade = std::clamp(fade, 0.0f, 1.0f);

  if ((smooth <= 0.0f && fade <= 0.0f) || m_tiles.empty())
    return;

  std::unordered_map<int64_t, Tile> next;
  next.reserve(m_tiles.size());

  for (const auto& [key, tile] : m_tiles)
  {
    const glm::ivec2 corner = tileOfKey(key) * TILE;
    Tile out(TILE_TEXELS);

    for (int y = 0; y < TILE; ++y)
      for (int x = 0; x < TILE; ++x)
      {
        const bool inner = x > 0 && y > 0 && x < TILE - 1 && y < TILE - 1;
        float sum = 0.0f;

        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx)
            sum += inner ? tile[(y + dy) * TILE + x + dx]
                         : at(corner + glm::ivec2(x + dx, y + dy));

        const float here = tile[y * TILE + x];
        out[y * TILE + x] = glm::mix(here, sum / 9.0f, smooth) * (1.0f - fade);
      }

    next.emplace(key, std::move(out));
  }

  m_tiles = std::move(next);
  std::vector<glm::ivec2> all;

  for (const auto& [key, tile] : m_tiles)
  {
    markChanged(key);
    all.push_back(tileOfKey(key));
  }

  dropFlat(all);
}

void DeformationMap::relax(std::span<const glm::ivec2> tiles,
                           std::span<const glm::vec4> corners)
{
  const std::size_t count = std::min(tiles.size(), corners.size());
  std::vector<glm::ivec2> done;
  Tile out(TILE_TEXELS);

  for (std::size_t t = 0; t < count; ++t)
  {
    const glm::vec4 c =
        glm::clamp(corners[t], glm::vec4(0.0f), glm::vec4(1.0f));

    if (std::max(std::max(c.x, c.y), std::max(c.z, c.w)) <= 0.0f)
      continue;

    Tile* tile = tileAt(tiles[t]);

    if (!tile)
      continue;

    // Its neighbours, looked up once (null: flat there).
    const Tile* around[3][3];

    for (int dy = -1; dy <= 1; ++dy)
      for (int dx = -1; dx <= 1; ++dx)
        around[dy + 1][dx + 1] = tileAt(tiles[t] + glm::ivec2(dx, dy));

    const auto valueAt = [&](int x, int y)
    {
      const int tx = static_cast<int>(x >= 0) + static_cast<int>(x >= TILE);
      const int ty = static_cast<int>(y >= 0) + static_cast<int>(y >= TILE);
      const Tile* from = around[ty][tx];

      if (!from)
        return 0.0f;

      return (*from)[std::size_t((y + TILE) % TILE) * TILE + (x + TILE) % TILE];
    };
    const float last = static_cast<float>(TILE - 1);

    for (int y = 0; y < TILE; ++y)
    {
      const float v = static_cast<float>(y) / last;
      const float left = glm::mix(c.x, c.z, v), right = glm::mix(c.y, c.w, v);

      for (int x = 0; x < TILE; ++x)
      {
        const std::size_t i = std::size_t(y) * TILE + x;
        const float here = (*tile)[i];
        const float smooth =
            glm::mix(left, right, static_cast<float>(x) / last);

        if (smooth <= 0.0f)
        {
          out[i] = here;
          continue;
        }

        const bool inner = x > 0 && y > 0 && x < TILE - 1 && y < TILE - 1;
        float sum = 0.0f;

        for (int dy = -1; dy <= 1; ++dy)
          for (int dx = -1; dx <= 1; ++dx)
            sum +=
                inner ? (*tile)[i + dy * TILE + dx] : valueAt(x + dx, y + dy);

        out[i] = glm::mix(here, sum / 9.0f, smooth);
      }
    }

    tile->swap(out);
    markChanged(keyOf(tiles[t]));
    done.push_back(tiles[t]);
  }

  dropFlat(done);
}

float DeformationMap::sample(glm::vec2 point) const
{
  const glm::vec2 at = point / m_texel - 0.5f;
  const glm::ivec2 low(glm::floor(at));
  const glm::vec2 f = at - glm::vec2(low);
  const float a = this->at(low);
  const float b = this->at(low + glm::ivec2(1, 0));
  const float c = this->at(low + glm::ivec2(0, 1));
  const float d = this->at(low + glm::ivec2(1, 1));
  return glm::mix(glm::mix(a, b, f.x), glm::mix(c, d, f.x), f.y);
}

std::vector<uint8_t> DeformationMap::save() const
{
  std::vector<uint8_t> out(std::begin(MAGIC), std::end(MAGIC));
  out.push_back(VERSION);
  putFloat(out, m_texel);
  putFloat(out, m_deepest);
  putVarint(out, m_tiles.size());

  for (const auto& [key, tile] : m_tiles)
  {
    const glm::ivec2 at = tileOfKey(key);
    putSigned(out, at.x);
    putSigned(out, at.y);
    // Millimetres, as runs: how many flat, then how many not, each of those
    // as its step from the one before.
    int i = 0;
    int64_t last = 0;

    while (i < TILE_TEXELS)
    {
      const auto mm = [&](int k)
      { return static_cast<int64_t>(std::lround(tile[k] * 1000.0f)); };
      int flat = 0;

      while (i + flat < TILE_TEXELS && mm(i + flat) == 0)
        ++flat;

      int values = 0;

      while (i + flat + values < TILE_TEXELS && mm(i + flat + values) != 0)
        ++values;

      putVarint(out, static_cast<uint64_t>(flat));
      putVarint(out, static_cast<uint64_t>(values));

      for (int k = i + flat; k < i + flat + values; ++k)
      {
        putSigned(out, mm(k) - last);
        last = mm(k);
      }

      i += flat + values;
    }
  }

  return out;
}

void DeformationMap::set(glm::ivec2 texel, float offset)
{
  const glm::ivec2 tile = tileOf(texel);
  Tile* existing = tileAt(tile);

  if (!existing && std::abs(offset) < FLAT)
    return;

  Tile& into = existing ? *existing : makeTile(tile);
  into[indexInTile(texel)] = offset;
  m_deepest = std::min(m_deepest, offset);
  markChanged(keyOf(tile));
}

void DeformationMap::set(glm::ivec2 texel, float offset, Cursor& cursor)
{
  const glm::ivec2 tile = tileOf(texel);
  const int64_t key = keyOf(tile);

  if (key != cursor.key)
  {
    cursor.key = key;
    cursor.tile = tileAt(tile);
  }

  if (!cursor.tile && std::abs(offset) < FLAT)
    return;

  if (!cursor.tile)
    cursor.tile = &makeTile(tile);

  (*cursor.tile)[indexInTile(texel)] = offset;
  m_deepest = std::min(m_deepest, offset);

  if (cursor.changed != key)
  {
    markChanged(key);
    cursor.changed = key;
  }
}

void DeformationMap::slump(const Footprint& footprint,
                           const std::vector<uint8_t>& under,
                           glm::ivec2 first,
                           glm::ivec2 last,
                           const PressSettings& settings)
{
  // Around what was pressed (and its ridge), each pair of neighbours
  // steeper than `steepest` evens out by moving soil from the higher to the
  // lower, a few times over: walls a texel apart a rut's depth high would
  // stand in steps, and soil doesn't. What's under the deformer is held.
  const int margin =
      std::max(
          1, static_cast<int>(std::lround(settings.ridgeWidth / m_texel))) +
      2;
  const glm::ivec2 from = footprint.from + first - margin;
  const glm::ivec2 size = last - first + 1 + 2 * margin;
  PressScratch& scratch = pressScratch();
  std::vector<float>& height = scratch.height;
  std::vector<uint8_t>& held = scratch.held;
  height.resize(std::size_t(size.x) * size.y);
  held.resize(height.size());
  Cursor cursor;

  for (int y = 0; y < size.y; ++y)
    for (int x = 0; x < size.x; ++x)
    {
      const std::size_t i = std::size_t(y) * size.x + x;
      height[i] = at(from + glm::ivec2(x, y), cursor);
      const glm::ivec2 in = glm::ivec2(x, y) + first - margin;
      held[i] = in.x >= 0 && in.y >= 0 && in.x < footprint.size.x &&
                in.y < footprint.size.y &&
                under[std::size_t(in.y) * footprint.size.x + in.x];
    }

  std::vector<float>& was = scratch.was;
  was.assign(height.begin(), height.end());
  const float most = std::max(settings.steepest, 0.1f) * m_texel;
  // A tyre's: the floor it's on (the bottom `tread` of it) left alone.
  float floor = -std::numeric_limits<float>::infinity();

  if (settings.tread > 0.0f)
    floor = *std::min_element(height.begin(), height.end()) + settings.tread;

  settleAll(height, held, size, most, floor);

  for (int y = 0; y < size.y; ++y)
    for (int x = 0; x < size.x; ++x)
    {
      const std::size_t i = std::size_t(y) * size.x + x;

      if (std::abs(height[i] - was[i]) > 1e-5f)
        set(from + glm::ivec2(x, y),
            std::max(height[i], -DEEPEST_DEFORMATION),
            cursor);
    }
}

void DeformationMap::stamp(glm::vec2 center,
                           float heading,
                           glm::vec2 size,
                           float depth,
                           const TextureData* shape,
                           const PressSettings& settings)
{
  size = glm::max(size, glm::vec2(m_texel));

  if (depth <= 0.0f)
    return;

  const glm::vec2 along(std::cos(heading), std::sin(heading));
  const glm::vec2 across(-along.y, along.x);
  const glm::vec2 half =
      glm::abs(along) * size.x * 0.5f + glm::abs(across) * size.y * 0.5f;
  Footprint footprint;
  footprint.from = texelOf(center - half);
  footprint.size = texelOf(center + half) - footprint.from + 1;
  footprint.target.assign(std::size_t(footprint.size.x) * footprint.size.y,
                          std::numeric_limits<float>::quiet_NaN());
  const float surface = sample(center);

  for (int y = 0; y < footprint.size.y; ++y)
    for (int x = 0; x < footprint.size.x; ++x)
    {
      const glm::vec2 offset =
          centerOf(footprint.from + glm::ivec2(x, y)) - center;
      // Across its length and width, -0.5 to 0.5.
      const glm::vec2 local(
          glm::dot(offset, along) / size.x, glm::dot(offset, across) / size.y);

      if (std::abs(local.x) > 0.5f || std::abs(local.y) > 0.5f)
        continue;

      float deep = 0.0f;

      if (shape)
        // Its top ahead, its right to the heading's right.
        deep = redAt(*shape, glm::vec2(0.5f - local.y, 0.5f - local.x));
      else
      {
        const float r = 4.0f * glm::dot(local, local);
        deep = r < 1.0f ? std::sqrt(1.0f - r) : 0.0f;
      }

      if (deep > 0.02f)
        footprint.target[std::size_t(y) * footprint.size.x + x] =
            surface - depth * deep;
    }

  press(footprint, settings);
}

void DeformationMap::takeChanged(std::vector<glm::ivec2>& out)
{
  out.clear();
  out.reserve(m_changed.size());

  for (const int64_t key : m_changed)
    out.push_back(tileOfKey(key));

  m_changed.clear();
}

std::vector<glm::ivec2> DeformationMap::takeRevised()
{
  std::vector<glm::ivec2> out;
  out.reserve(m_revised.size());

  for (const int64_t key : m_revised)
    out.push_back(tileOfKey(key));

  m_revised.clear();
  return out;
}

DeformationMap::Tile* DeformationMap::tileAt(glm::ivec2 tile)
{
  const auto it = m_tiles.find(keyOf(tile));
  return it != m_tiles.end() ? &it->second : nullptr;
}

const DeformationMap::Tile* DeformationMap::tileAt(glm::ivec2 tile) const
{
  const auto it = m_tiles.find(keyOf(tile));
  return it != m_tiles.end() ? &it->second : nullptr;
}

std::vector<glm::ivec2> DeformationMap::tiles() const
{
  std::vector<glm::ivec2> out;
  out.reserve(m_tiles.size());

  for (const auto& [key, tile] : m_tiles)
    out.push_back(tileOfKey(key));

  return out;
}

uint16_t toHalf(float value) { return glm::packHalf1x16(value); }

} // namespace sfs
