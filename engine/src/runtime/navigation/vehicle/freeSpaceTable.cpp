#include "freeSpaceTable.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/flatHashMap.h"
#include "engine/core/util/hash.h"
#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/grid.h"
#include "engine/runtime/navigation/planningState.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/steering.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"
#include "engine/runtime/navigation/vehicleParams.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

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
#include <optional>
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

/** Seconds a table's unit stands for. */
constexpr float SECONDS_UNIT = 1.0f / 64.0f;
/** What a cell no way was found from holds. */
constexpr uint16_t NOT_FOUND = std::numeric_limits<uint16_t>::max();
/** Radians between the trailer angles a motion's angle map is laid at. */
constexpr float HITCH_SPACING = 0.002f;
/** A motion's metres, in cells: enough that each leaves the cell it's from. */
constexpr float MOTION_CELLS = 1.5f;
/** The most tables kept; past it the one asked for longest ago is let go. */
constexpr std::size_t KEPT_TABLES = 16;
/**
 * What a table's file starts with: its format, its number raised whenever
 * build() lays a table differently, so no file of an older one is read.
 */
constexpr std::string_view FILE_FORMAT = "sfs free-space table 2";

/**
 * Seconds in the table's units, rounded down, so the table never says more
 * than the time it was given.
 * @param secs the seconds
 * @return the units, below NOT_FOUND
 */
uint16_t unitsOf(float secs)
{
  const float units = std::floor(std::max(secs, 0.0f) / SECONDS_UNIT);
  return static_cast<uint16_t>(
      std::min(units, static_cast<float>(NOT_FOUND - 1)));
}

} // namespace

GoalKind GoalKind::of(const Goal& goal, bool towing)
{
  const bool straight = towing && goal.hitch && std::abs(*goal.hitch) <= 1e-6f;
  return GoalKind{.arriveGear = goal.arriveGear,
                  .straight = straight,
                  .tolerance = straight ? goal.hitchTolerance : 0.0f};
}

std::vector<GoalKind> GoalKind::ofAll(std::span<const Goal> goals, bool towing)
{
  std::vector<GoalKind> out;
  out.reserve(goals.size());

  for (const Goal& g : goals)
    out.push_back(of(g, towing));

  return out;
}

int64_t FreeSpaceLayout::indexOf(Pose2 p, float hitch, Pose2 goal) const
{
  const glm::vec2 f = math::directionOf(goal.heading);
  const glm::vec2 d = p.position - goal.position;
  const float x = glm::dot(d, f);
  const float y = glm::dot(d, math::leftOf(f));
  const float heading = p.heading - goal.heading;

  if (y < 0.0f)
    return indexOfLocal(x, -y, -heading, -hitch);

  return indexOfLocal(x, y, heading, hitch);
}

int64_t FreeSpaceLayout::indexOfLocal(float x,
                                      float y,
                                      float heading,
                                      float hitch) const
{
  const int ix = static_cast<int>(std::floor((x + window) / cell));
  const int iy = static_cast<int>(std::floor(y / cell));
  const int ip = static_cast<int>(std::floor((hitch + hitchMost) / hitchCell));

  if (ix < 0 || ix >= across || iy < 0 || iy >= left || ip < 0 || ip >= hitches)
    return -1;

  const int ih = headingBin(heading, headings, false);
  return ((static_cast<int64_t>(iy) * across + ix) * headings + ih) * hitches +
         ip;
}

FreeSpaceLayout FreeSpaceLayout::of(const Motions& rig)
{
  const Tunables& t = rig.request.tunables;
  const VehicleModel& v = rig.request.vehicle;
  FreeSpaceLayout l;
  l.cell = 2.0f * std::max(t.cell, 0.05f);
  l.headings = std::max(
      1, static_cast<int>(std::lround(TWO_PI / std::max(t.headingBin, 0.01f))));
  l.hitchMost = v.trailer
                    ? std::max(v.trailer->forwardLimit, v.trailer->reverseLimit)
                    : 0.0f;
  // Bins laid evenly either side of straight, so mirroring one gives another.
  l.hitches =
      std::max(1,
               static_cast<int>(std::ceil(
                   2.0f * l.hitchMost / (0.5f * std::max(t.hitchBin, 0.01f)))));
  l.hitchCell =
      std::max(2.0f * l.hitchMost, 0.01f) / static_cast<float>(l.hitches);
  // As far as a window's turning room round its goal (layPlan's windowOf()),
  // so a first window round a goal is guided by the table all through it.
  l.window = std::max(
      NEAR_GOAL_RADII * rig.minRadius,
      std::max(rig.request.margin, 0.0f) + 2.0f * rig.minRadius + rig.length);
  l.left = std::max(1, static_cast<int>(std::ceil(l.window / l.cell)));
  l.across = 2 * l.left;
  return l;
}

FreeSpaceTable::FreeSpaceTable(const Motions& rig, const GoalKind& goal)
    : m_goal(goal), m_layout(FreeSpaceLayout::of(rig))
{
  build(rig);
}

float FreeSpaceTable::at(Pose2 p, float hitch, Pose2 goal, float scale) const
{
  const int64_t i = m_layout.indexOf(p, hitch, goal);

  if (i < 0)
    return 0.0f;

  const uint16_t units = m_secs[static_cast<std::size_t>(i)];
  return units == NOT_FOUND ? 0.0f
                            : static_cast<float>(units) * SECONDS_UNIT * scale;
}

std::shared_ptr<const FreeSpaceTable>
FreeSpaceTable::readOrMake(const Motions& rig,
                           const GoalKind& goal,
                           const std::filesystem::path& folder)
{
  if (folder.empty())
    return std::make_shared<FreeSpaceTable>(rig, goal);

  const std::vector<uint8_t> bytes = bytesOf(keyOf(rig, goal));
  const std::string_view text(
      reinterpret_cast<const char*>(bytes.data()), bytes.size());
  const std::filesystem::path file =
      folder / std::format("{:016x}.table", fnv1a64(text));

  if (std::shared_ptr<const FreeSpaceTable> read =
          load(file, bytes, goal, FreeSpaceLayout::of(rig)))
    return read;

  const auto made = std::make_shared<FreeSpaceTable>(rig, goal);
  made->save(file, bytes);
  return made;
}

std::shared_ptr<const FreeSpaceTable>
FreeSpaceTable::shared(const Motions& rig, const GoalKind& goal)
{
  /** A table, read or made once by the first plan that asks for it. */
  struct Slot
  {
    /** What it's made from. */
    Key key;
    /** Set once it's read or made. */
    std::once_flag made;
    /** The table, once it's read or made. */
    std::shared_ptr<const FreeSpaceTable> table;
  };

  static std::mutex mutex;
  static std::vector<std::shared_ptr<Slot>> slots;
  Key key = keyOf(rig, goal);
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
      slot->key = std::move(key);
    }

    slots.push_back(slot);
  }

  // Read or made outside the lock, by the first plan to ask; the rest wait
  // for it.
  std::call_once(slot->made,
                 [&]
                 {
                   const PlanRequest& q = rig.request;
                   slot->table =
                       readOrMake(rig,
                                  goal,
                                  q.state ? q.state->settings().tableCache
                                          : std::filesystem::path());
                 });
  return slot->table;
}

void FreeSpaceTable::build(const Motions& rig)
{
  std::vector<Motion> motions = motionsOf(rig, m_layout);

  for (Motion& m : motions)
    layHitches(rig, m_layout, m);

  m_secs.assign(m_layout.size(), NOT_FOUND);

  // The poses still within the last stretch into the goal, in its gear, are
  // kept apart from the rest: one free to drive either way never stands in
  // for one that must keep to that gear.
  FlatHashMap<uint32_t, uint16_t> arriving;
  std::vector<uint32_t> arrivingCells;
  const float freeFrom = m_goal.arriveGear != 0 ? rig.length : 0.0f;
  // Dijkstra's search with a bucket for each unit of time (Dial's): a pose is
  // worked once its bucket is reached, none being quicker by then.
  std::vector<std::vector<Open>> buckets;
  std::size_t queued = 0;

  const auto offer = [&](Open o)
  {
    const int64_t cell = m_layout.indexOfLocal(o.x, o.y, o.heading, o.hitch);

    if (cell < 0)
      return;

    o.cell = static_cast<uint32_t>(cell);
    const uint16_t units = unitsOf(o.secs);
    uint16_t* held = &m_secs[static_cast<std::size_t>(cell)];

    if (o.run < freeFrom)
    {
      const auto [at, added] = arriving.tryEmplace(o.cell, NOT_FOUND);
      held = at;

      if (added)
        arrivingCells.push_back(o.cell);
    }

    if (units >= *held)
      return;

    *held = units;

    if (units >= buckets.size())
      buckets.resize(static_cast<std::size_t>(units) + 1);

    buckets[units].push_back(o);
    ++queued;
  };

  // From the goal at every trailer angle it may be stood at.
  const float half = m_goal.straight ? m_goal.tolerance : m_layout.hitchMost;
  const float spacing = 0.5f * m_layout.hitchCell;

  for (float hitch = -half; hitch <= half + 1e-6f; hitch += spacing)
    offer({.hitch = std::min(hitch, half)});

  for (std::size_t at = 0; queued > 0; ++at)
  {
    // Poses added to the bucket being worked, as a motion under a unit long
    // adds them, are worked in turn.
    for (std::size_t k = 0; k < buckets[at].size(); ++k)
    {
      --queued;
      const Open o = buckets[at][k];
      const bool free = o.run >= freeFrom;
      const uint16_t held = free ? m_secs[o.cell] : *arriving.find(o.cell);

      // A quicker pose has taken its cell since it was queued.
      if (unitsOf(o.secs) != held)
        continue;

      const glm::vec2 f = math::directionOf(o.heading);
      const glm::vec2 l = math::leftOf(f);

      for (const Motion& m : motions)
      {
        if (!free && m.gear != m_goal.arriveGear)
          continue;

        const float hitch = startHitch(m, o.hitch);

        if (std::isnan(hitch))
          continue;

        Open from{.heading = math::wrapAngle(o.heading - m.turn),
                  .hitch = hitch,
                  .run = free ? o.run : o.run + m.length,
                  .secs = o.secs + m.secs,
                  .x = o.x - f.x * m.back.x - l.x * m.back.y,
                  .y = o.y - f.y * m.back.x - l.y * m.back.y};

        // Right of the goal's heading, the mirrored pose takes the same time.
        if (from.y < 0.0f)
        {
          from.y = -from.y;
          from.heading = -from.heading;
          from.hitch = -from.hitch;
        }

        offer(from);
      }
    }

    std::vector<Open>().swap(buckets[at]);
  }

  // A pose on the last stretch in may be the quickest of its cell.
  for (const uint32_t cell : arrivingCells)
    m_secs[cell] = std::min(m_secs[cell], *arriving.find(cell));

  erode();
}

std::vector<uint8_t> FreeSpaceTable::bytesOf(const Key& key)
{
  std::vector<uint8_t> out;
  out.reserve(256 + key.motions.size() * 7 * sizeof(float));
  const auto put = [&](const auto value)
  {
    const auto* first = reinterpret_cast<const uint8_t*>(&value);
    out.insert(out.end(), first, first + sizeof(value));
  };

  put(key.checkStep);
  put(key.goal.arriveGear);
  put(key.goal.straight);
  put(key.goal.tolerance);
  const FreeSpaceLayout& l = key.layout;
  put(l.across);
  put(l.cell);
  put(l.headings);
  put(l.hitchCell);
  put(l.hitchMost);
  put(l.hitches);
  put(l.left);
  put(l.window);
  put(key.length);
  put(static_cast<uint32_t>(key.motions.size()));

  for (const Motion& m : key.motions)
  {
    put(m.back.x);
    put(m.back.y);
    put(m.gear);
    put(m.k);
    put(m.length);
    put(m.secs);
    put(m.turn);
  }

  put(key.trailer.has_value());

  if (key.trailer)
  {
    const Towed& t = *key.trailer;

    for (const float f : {t.box.back,
                          t.box.bottom,
                          t.box.front,
                          t.box.half,
                          t.box.shift,
                          t.box.top,
                          t.drawbar,
                          t.forwardLimit,
                          t.hitchBehind,
                          t.reverseLimit})
      put(f);
  }

  return out;
}

void FreeSpaceTable::erode()
{
  const FreeSpaceLayout& l = m_layout;
  const std::size_t hitches = static_cast<std::size_t>(l.hitches);
  const std::size_t headings = static_cast<std::size_t>(l.headings);
  const std::size_t across = static_cast<std::size_t>(l.across);
  const std::size_t left = static_cast<std::size_t>(l.left);
  const std::size_t perHeading = hitches;
  const std::size_t perX = headings * perHeading;
  const std::size_t perY = across * perX;
  std::vector<uint16_t> was;

  // The least of each cell and its neighbours along one axis, `count` cells
  // `stride` apart, wrapping round when `round`.
  const auto pass = [&](std::size_t count, std::size_t stride, bool round)
  {
    was = m_secs;

    for (std::size_t i = 0; i < m_secs.size(); ++i)
    {
      const std::size_t at = (i / stride) % count;
      const std::size_t base = i - at * stride;
      uint16_t least = was[i];

      if (at > 0 || round)
        least =
            std::min(least, was[base + ((at + count - 1) % count) * stride]);

      if (at + 1 < count || round)
        least = std::min(least, was[base + ((at + 1) % count) * stride]);

      m_secs[i] = least;
    }
  };

  pass(hitches, 1, false);
  pass(headings, perHeading, true);
  pass(across, perX, false);
  pass(left, perY, false);

  // Across the goal's line, a cell's neighbour is the mirror of the one on
  // its own side, its heading and its trailer's angle turned the other way.
  was = m_secs;

  for (std::size_t x = 0; x < across; ++x)
    for (std::size_t h = 0; h < headings; ++h)
      for (std::size_t p = 0; p < hitches; ++p)
      {
        const std::size_t i = x * perX + h * perHeading + p;
        const std::size_t mirror =
            x * perX + (headings - 1 - h) * perHeading + (hitches - 1 - p);
        m_secs[i] = std::min(was[i], was[mirror]);
      }
}

FreeSpaceTable::Key FreeSpaceTable::keyOf(const Motions& rig,
                                          const GoalKind& goal)
{
  const FreeSpaceLayout layout = FreeSpaceLayout::of(rig);
  return Key{.checkStep = rig.request.tunables.checkStep,
             .goal = goal,
             .layout = layout,
             .length = rig.length,
             .motions = motionsOf(rig, layout),
             .trailer = rig.request.vehicle.trailer};
}

void FreeSpaceTable::layHitches(const Motions& rig,
                                const FreeSpaceLayout& layout,
                                Motion& m)
{
  m.hitchFrom.clear();
  rig.hitchesBack(
      m.gear, m.k, m.length, 1, layout.hitchMost, HITCH_SPACING, m.hitchFrom);
}

std::shared_ptr<const FreeSpaceTable>
FreeSpaceTable::load(const std::filesystem::path& file,
                     std::span<const uint8_t> key,
                     const GoalKind& goal,
                     const FreeSpaceLayout& layout)
{
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(file, error);

  if (error)
    return nullptr;

  std::vector<char> bytes(static_cast<std::size_t>(size));
  std::ifstream in(file, std::ios::binary);

  if (!in.read(bytes.data(), static_cast<std::streamsize>(bytes.size())))
    return nullptr;

  std::size_t at = 0;
  const auto take = [&](void* into, std::size_t count)
  {
    if (bytes.size() - at < count)
      return false;

    std::memcpy(into, bytes.data() + at, count);
    at += count;
    return true;
  };
  const auto bad = [&](std::string_view why)
  {
    LOG_WARN(std::format("Navigation: the free-space table {} isn't read, {}; "
                         "it's made again",
                         file.string(),
                         why));
    return nullptr;
  };

  // The checksum, over everything before it, first: a file cut short or
  // changed is never read further.
  constexpr std::size_t SUM = sizeof(uint64_t);

  if (bytes.size() < FILE_FORMAT.size() + SUM)
    return bad("as it's cut short");

  uint64_t sum = 0;
  std::memcpy(&sum, bytes.data() + bytes.size() - SUM, SUM);

  if (fnv1a64(std::string_view(bytes.data(), bytes.size() - SUM)) != sum)
    return bad("as its checksum is wrong");

  if (std::string_view(bytes.data(), FILE_FORMAT.size()) != FILE_FORMAT)
    return bad("as it's of another format");

  at = FILE_FORMAT.size();
  uint32_t keySize = 0;

  if (!take(&keySize, sizeof(keySize)) || keySize != key.size() ||
      bytes.size() - at < keySize ||
      std::memcmp(bytes.data() + at, key.data(), keySize) != 0)
    return bad("as it was made for another rig");

  at += keySize;
  auto table = std::shared_ptr<FreeSpaceTable>(new FreeSpaceTable());
  table->m_goal = goal;
  table->m_layout = layout;
  uint64_t cells = 0;

  if (!take(&cells, sizeof(cells)) || cells != layout.size())
    return bad("as its cells aren't its layout's");

  table->m_secs.resize(layout.size());

  if (!take(table->m_secs.data(), table->m_secs.size() * sizeof(uint16_t)))
    return bad("as it's cut short");

  if (at + SUM != bytes.size())
    return bad("as it's longer than a table");

  return table;
}

std::vector<FreeSpaceTable::Motion>
FreeSpaceTable::motionsOf(const Motions& rig, const FreeSpaceLayout& layout)
{
  const float length = MOTION_CELLS * layout.cell;
  std::vector<float> bends = {0.0f};

  for (const Steering& level : rig.levels)
  {
    bends.push_back(level.kappa());
    bends.push_back(-level.kappa());
  }

  std::vector<Motion> out;
  out.reserve(2 * bends.size());

  for (const int gear : {1, -1})
  {
    if (!rig.mayDrive(gear))
      continue;

    for (const float k : bends)
    {
      const float along = static_cast<float>(gear) * length;
      const float turn = k * along;
      const glm::vec2 end =
          std::abs(k) > 1e-6f
              ? glm::vec2(std::sin(turn) / k, (1.0f - std::cos(turn)) / k)
              : glm::vec2(along, 0.0f);
      const glm::vec2 f = math::directionOf(-turn);
      out.push_back(
          {.back = f * end.x + math::leftOf(f) * end.y,
           .gear = gear,
           .k = k,
           .length = length,
           .secs = length / rig.speedFor(gear, k, 0.0f) * rig.gearCost(gear),
           .turn = turn});
    }
  }

  return out;
}

void FreeSpaceTable::save(const std::filesystem::path& file,
                          std::span<const uint8_t> key) const
{
  std::string out(FILE_FORMAT);
  out.reserve(out.size() + key.size() + m_secs.size() * sizeof(uint16_t) + 32);
  const auto put = [&](const void* from, std::size_t size)
  { out.append(static_cast<const char*>(from), size); };
  const auto keySize = static_cast<uint32_t>(key.size());
  put(&keySize, sizeof(keySize));
  put(key.data(), key.size());
  const auto cells = static_cast<uint64_t>(m_secs.size());
  put(&cells, sizeof(cells));
  put(m_secs.data(), m_secs.size() * sizeof(uint16_t));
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

  LOG_WARN(std::format("Navigation: the free-space table {} can't be "
                       "written{}; it's made again next run",
                       file.string(),
                       error ? " (" + error.message() + ")" : ""));
  std::filesystem::remove(part, error);
}

float FreeSpaceTable::startHitch(const Motion& m, float hitch) const
{
  // Without a trailer there's one angle, straight, and it stays so.
  if (m.hitchFrom.size() < 2)
    return m.hitchFrom.empty() ? std::numeric_limits<float>::quiet_NaN()
                               : m.hitchFrom.front();

  const float u = (hitch + m_layout.hitchMost) / HITCH_SPACING;
  const auto last = static_cast<float>(m.hitchFrom.size() - 1);

  if (!(u >= 0.0f && u <= last))
    return std::numeric_limits<float>::quiet_NaN();

  const std::size_t i =
      std::min(static_cast<std::size_t>(u), m.hitchFrom.size() - 2);
  const float t = u - static_cast<float>(i);
  return m.hitchFrom[i] + (m.hitchFrom[i + 1] - m.hitchFrom[i]) * t;
}

float freeSpaceSeconds(
    const Motions& rig,
    std::span<const std::shared_ptr<const FreeSpaceTable>> tables,
    std::span<const Goal> goals,
    Pose2 p,
    float hitch)
{
  if (tables.empty())
    return 0.0f;

  const float floor = std::min(rig.floor, 1.0f);
  float least = std::numeric_limits<float>::infinity();

  for (std::size_t gi = 0; gi < tables.size() && gi < goals.size(); ++gi)
    least = std::min(least, tables[gi]->at(p, hitch, goals[gi].pose, floor));

  return least;
}

} // namespace sfs::nav::vehicle
