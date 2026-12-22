#include "distanceTable.h"

#include "engine/core/logger/logger.h"
#include "engine/core/math/angles.h"
#include "engine/core/util/hash.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/steering.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace sfs::nav::vehicle
{

namespace
{

/** The most centimetres a cell holds. */
constexpr uint16_t MOST_CENTIMETRES = std::numeric_limits<uint16_t>::max();
/** The most tables kept; past it the one asked for longest ago is let go. */
constexpr std::size_t KEPT_TABLES = 16;
/** Metres the table reaches from its goal at least, either way. */
constexpr float LEAST_HALF = 20.0f;
/** Turning radii the table reaches from its goal at least, either way. */
constexpr float RADII_HALF = 6.0f;
/**
 * What a table's file starts with: its format, its number raised whenever
 * build() lays a table differently, so no file of an older one is read.
 */
constexpr std::string_view FILE_FORMAT = "sfs distance table 1";

} // namespace

DistanceTable::DistanceTable(const Key& key) : m_key(key)
{
  layOut();
  build();
}

float DistanceTable::at(Pose2 p, Pose2 goal) const
{
  const glm::vec2 d = p.position - goal.position;
  const float c = std::cos(goal.heading);
  const float s = std::sin(goal.heading);
  const float x = c * d.x + s * d.y;
  float y = -s * d.x + c * d.y;
  float heading = math::wrapAngle(p.heading - goal.heading);

  // A pose right of the goal's heading reads its mirror's cell.
  if (y < 0.0f)
  {
    y = -y;
    heading = -heading;
  }

  const int ix = static_cast<int>(std::floor((x + m_half) / m_key.cell));
  const int iy = static_cast<int>(std::floor(y / m_key.cell));

  if (ix < 0 || ix >= m_across || iy >= m_left)
    return 0.0f;

  const float bin = TWO_PI / static_cast<float>(m_key.headings);
  const int ih =
      static_cast<int>(std::lround(math::wrapAnglePositive(heading) / bin)) %
      m_key.headings;
  return 0.01f * static_cast<float>(m_centimetres[indexOf(ix, iy, ih)]);
}

DistanceTable::Key DistanceTable::keyOf(float minRadius,
                                        bool reverse,
                                        float cell,
                                        float headingBin)
{
  return {
      .cell = std::max(cell, 0.05f),
      .headings = std::max(
          8,
          static_cast<int>(std::lround(TWO_PI / std::max(headingBin, 1e-3f)))),
      .radius = std::max(minRadius, 0.05f),
      .reverse = reverse};
}

std::shared_ptr<const DistanceTable>
DistanceTable::shared(const Key& key, const std::filesystem::path& folder)
{
  /** A table, read or made once by the first plan that asks for it. */
  struct Slot
  {
    /** What it's made from. */
    Key key;
    /** Set once it's read or made. */
    std::once_flag made;
    /** The table, once it's read or made. */
    std::shared_ptr<const DistanceTable> table;
  };

  static std::mutex mutex;
  static std::vector<std::shared_ptr<Slot>> slots;
  std::shared_ptr<Slot> slot;

  {
    const std::lock_guard lock(mutex);
    const auto it = std::ranges::find_if(
        slots, [&](const std::shared_ptr<Slot>& s) { return s->key == key; });

    // The one asked for last is kept last, so the oldest asked is let go
    // first.
    if (it != slots.end())
    {
      slot = *it;
      slots.erase(it);
    }
    else
    {
      if (slots.size() >= KEPT_TABLES)
        slots.erase(slots.begin());

      slot = std::make_shared<Slot>();
      slot->key = key;
    }

    slots.push_back(slot);
  }

  // Read or made outside the lock, by the first plan to ask; the rest wait
  // for it.
  std::call_once(slot->made, [&] { slot->table = readOrMake(key, folder); });
  return slot->table;
}

void DistanceTable::build()
{
  const float bin = TWO_PI / static_cast<float>(m_key.headings);
  const Pose2 goal{glm::vec2(0.0f), 0.0f};

  for (int ih = 0; ih < m_key.headings; ++ih)
    for (int iy = 0; iy < m_left; ++iy)
      for (int ix = 0; ix < m_across; ++ix)
      {
        const Pose2 p{{-m_half + (static_cast<float>(ix) + 0.5f) * m_key.cell,
                       (static_cast<float>(iy) + 0.5f) * m_key.cell},
                      static_cast<float>(ih) * bin};
        const float metres = m_key.reverse
                                 ? reedsSheppLength(p, goal, m_key.radius)
                                 : dubinsLength(p, goal, m_key.radius);
        const float cm = std::floor(std::max(metres, 0.0f) * 100.0f);
        m_centimetres[indexOf(ix, iy, ih)] = static_cast<uint16_t>(
            std::min(cm, static_cast<float>(MOST_CENTIMETRES)));
      }

  erode();
}

std::vector<uint8_t> DistanceTable::bytesOf(const Key& key)
{
  std::vector<uint8_t> out;
  const auto put = [&](const void* from, std::size_t size)
  {
    const auto* bytes = static_cast<const uint8_t*>(from);
    out.insert(out.end(), bytes, bytes + size);
  };
  const uint8_t reverse = key.reverse ? 1 : 0;
  put(&key.cell, sizeof(key.cell));
  put(&key.headings, sizeof(key.headings));
  put(&key.radius, sizeof(key.radius));
  put(&reverse, sizeof(reverse));
  return out;
}

void DistanceTable::erode()
{
  const std::vector<uint16_t> was = m_centimetres;
  const int bins = m_key.headings;

  for (int ih = 0; ih < bins; ++ih)
    for (int iy = 0; iy < m_left; ++iy)
      for (int ix = 0; ix < m_across; ++ix)
      {
        uint16_t least = was[indexOf(ix, iy, ih)];

        for (int dh = -1; dh <= 1; ++dh)
          for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
              const int jx = ix + dx;
              int jy = iy + dy;
              int jh = ih + dh;

              // Across the mirror line the neighbour is the mirror of the cell
              // there: the same row, its heading mirrored.
              if (jy < 0)
              {
                jy = -jy - 1;
                jh = -jh;
              }

              if (jx < 0 || jx >= m_across || jy >= m_left)
                continue;

              jh = ((jh % bins) + bins) % bins;
              least = std::min(least, was[indexOf(jx, jy, jh)]);
            }

        m_centimetres[indexOf(ix, iy, ih)] = least;
      }
}

void DistanceTable::layOut()
{
  m_half = std::max(LEAST_HALF, RADII_HALF * m_key.radius);
  m_across =
      std::max(1, static_cast<int>(std::ceil(2.0f * m_half / m_key.cell)));
  m_left = std::max(1, static_cast<int>(std::ceil(m_half / m_key.cell)));
  m_centimetres.assign(static_cast<std::size_t>(m_across) *
                           static_cast<std::size_t>(m_left) *
                           static_cast<std::size_t>(m_key.headings),
                       0);
}

std::shared_ptr<const DistanceTable>
DistanceTable::load(const std::filesystem::path& file,
                    const Key& key,
                    std::span<const uint8_t> bytes)
{
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(file, error);

  if (error)
    return nullptr;

  std::vector<char> read(static_cast<std::size_t>(size));
  std::ifstream in(file, std::ios::binary);

  if (!in.read(read.data(), static_cast<std::streamsize>(read.size())))
    return nullptr;

  std::size_t at = 0;
  const auto take = [&](void* into, std::size_t count)
  {
    if (read.size() - at < count)
      return false;

    std::memcpy(into, read.data() + at, count);
    at += count;
    return true;
  };
  const auto bad = [&](std::string_view why)
  {
    LOG_WARN(std::format(
        "Navigation: the distance table {} isn't read, {}; it's made again",
        file.string(),
        why));
    return nullptr;
  };

  // The checksum, over everything before it, first: a file cut short or
  // changed is never read further.
  constexpr std::size_t SUM = sizeof(uint64_t);

  if (read.size() < FILE_FORMAT.size() + SUM)
    return bad("as it's cut short");

  uint64_t sum = 0;
  std::memcpy(&sum, read.data() + read.size() - SUM, SUM);

  if (fnv1a64(std::string_view(read.data(), read.size() - SUM)) != sum)
    return bad("as its checksum is wrong");

  if (std::string_view(read.data(), FILE_FORMAT.size()) != FILE_FORMAT)
    return bad("as it's of another format");

  at = FILE_FORMAT.size();
  uint32_t keySize = 0;

  if (!take(&keySize, sizeof(keySize)) || keySize != bytes.size() ||
      read.size() - at < keySize ||
      std::memcmp(read.data() + at, bytes.data(), keySize) != 0)
    return bad("as it was made for another rig");

  at += keySize;
  auto table = std::shared_ptr<DistanceTable>(new DistanceTable());
  table->m_key = key;
  table->layOut();
  uint64_t cells = 0;

  if (!take(&cells, sizeof(cells)) || cells != table->m_centimetres.size())
    return bad("as its cells aren't its layout's");

  if (!take(table->m_centimetres.data(),
            table->m_centimetres.size() * sizeof(uint16_t)))
    return bad("as it's cut short");

  if (at + SUM != read.size())
    return bad("as it's longer than a table");

  return table;
}

std::shared_ptr<const DistanceTable>
DistanceTable::readOrMake(const Key& key, const std::filesystem::path& folder)
{
  if (folder.empty())
    return std::make_shared<DistanceTable>(key);

  const std::vector<uint8_t> bytes = bytesOf(key);
  const std::string_view text(
      reinterpret_cast<const char*>(bytes.data()), bytes.size());
  const std::filesystem::path file =
      folder / std::format("{:016x}.distance", fnv1a64(text));

  if (std::shared_ptr<const DistanceTable> read = load(file, key, bytes))
    return read;

  const auto made = std::make_shared<DistanceTable>(key);
  made->save(file, bytes);
  return made;
}

void DistanceTable::save(const std::filesystem::path& file,
                         std::span<const uint8_t> bytes) const
{
  std::string out(FILE_FORMAT);
  out.reserve(out.size() + bytes.size() +
              m_centimetres.size() * sizeof(uint16_t) + 32);
  const auto put = [&](const void* from, std::size_t size)
  { out.append(static_cast<const char*>(from), size); };
  const auto keySize = static_cast<uint32_t>(bytes.size());
  put(&keySize, sizeof(keySize));
  put(bytes.data(), bytes.size());
  const auto cells = static_cast<uint64_t>(m_centimetres.size());
  put(&cells, sizeof(cells));
  put(m_centimetres.data(), m_centimetres.size() * sizeof(uint16_t));
  const uint64_t sum = fnv1a64(out);
  put(&sum, sizeof(sum));

  // Written beside it under a name of this writer's own, as runs side by side
  // may write the same table, then moved over it whole.
  std::error_code error;
  std::filesystem::create_directories(file.parent_path(), error);
  const std::filesystem::path part =
      std::filesystem::path(file).concat(std::format(
          ".{:x}.part",
          hashCombine(
              mix64(static_cast<uint64_t>(
                  std::chrono::steady_clock::now().time_since_epoch().count())),
              std::hash<std::thread::id>{}(std::this_thread::get_id()))));
  bool written = false;

  {
    std::ofstream to(part, std::ios::binary | std::ios::trunc);
    to.write(out.data(), static_cast<std::streamsize>(out.size()));
    to.close();
    written = !to.fail();
  }

  if (written)
    std::filesystem::rename(part, file, error);

  if (written && !error)
    return;

  LOG_WARN(std::format("Navigation: the distance table {} can't be written{}; "
                       "it's made again next run",
                       file.string(),
                       error ? " (" + error.message() + ")" : ""));
  std::filesystem::remove(part, error);
}

} // namespace sfs::nav::vehicle
