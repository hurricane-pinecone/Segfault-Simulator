#include "systems/TownSystem.h"

#include <engine/core/assets/prefabRef.h>
#include <engine/core/components/transformComponent.h>
#include <engine/core/ecs/entity.h>
#include <engine/core/ecs/query.h>
#include <engine/core/ecs/queryView.h>
#include <engine/core/hierarchy/hierarchy.h>
#include <engine/core/logger/logger.h>
#include <engine/core/util/random.h>
#include <engine/runtime/facilities/assets.h>
#include <engine/runtime/facilities/prefabs.h>
#include "components/Explosive.h"
#include "components/Leader.h"
#include "components/Tile.h"
#include "data/BlockSpec.h"
#include "data/Events.h"
#include "data/Settings.h"
#include "data/Town.h"
#include "data/TownSpec.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace rotgut
{

namespace
{
// The most slots a tile has whose spending is kept (bits of a word).
constexpr int MOST_SLOTS = 64;

// The ways a tile's draws are told apart.
enum Draw : uint64_t
{
  BLOCK = 1,
  TURN = 2,
  SLOT = 16,
};

// A well-mixed 64-bit hash of `value` (splitmix64's finish).
uint64_t mix(uint64_t value)
{
  value += 0x9e3779b97f4a7c15ull;
  value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ull;
  value = (value ^ (value >> 27)) * 0x94d049bb133111ebull;
  return value ^ (value >> 31);
}

// A tile's key: its grid place, as one number.
uint64_t keyOf(int x, int y)
{
  return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) |
         static_cast<uint32_t>(y);
}

// A draw for a tile, the same each time: `what` tells its draws apart.
uint64_t draw(uint32_t seed, int x, int y, uint64_t what)
{
  return mix(mix(mix(seed ^ keyOf(x, y)) + what));
}

// A draw as a number from 0 to 1.
float unit(uint64_t drawn)
{
  return static_cast<float>(drawn >> 40) / static_cast<float>(1ull << 24);
}

// How far `at` is from the tile's square, metres (0 inside it).
float distanceTo(const glm::vec2& at, const glm::vec2& lo, const glm::vec2& hi)
{
  return glm::length(glm::max(glm::max(lo - at, at - hi), glm::vec2(0.0f)));
}
} // namespace

void TownSystem::create()
{
  registerComponent<Tile>();
  Town& town = registry->addSceneData<Town>();
  town.seed = sfs::random::Stream::named("town")();
}

void TownSystem::update(double)
{
  const Settings* settings = registry->sceneData<const Settings>();
  const TownSpec* spec = settings ? settings->town.get() : nullptr;

  if (!spec || spec->blocks.empty() || spec->tileSize <= 0.0f)
    return;

  bool found = false;
  glm::vec2 player{0.0f};

  for (const sfs::TransformComponent& transform :
       registry->query<sfs::With<Leader>, const sfs::TransformComponent>())
  {
    player = glm::vec2(transform.position);
    found = true;
  }

  if (!found)
    return;

  const float size = spec->tileSize;
  m_leaving.clear();

  for (auto [entity, tile] : getEntities<const Tile>())
  {
    const glm::vec2 lo = glm::vec2(tile.x, tile.y) * size;

    if (distanceTo(player, lo, lo + size) > spec->unloadDistance)
      m_leaving.push_back(entity);
  }

  for (const sfs::Entity& tile : m_leaving)
    clear(tile, *spec);

  // The nearest tile in reach not yet made, if any.
  const int reach = static_cast<int>(std::ceil(spec->loadDistance / size));
  const int px = static_cast<int>(std::floor(player.x / size));
  const int py = static_cast<int>(std::floor(player.y / size));
  float nearest = std::numeric_limits<float>::max();
  int bestX = 0, bestY = 0;

  for (int y = py - reach; y <= py + reach; ++y)
    for (int x = px - reach; x <= px + reach; ++x)
    {
      const glm::vec2 lo = glm::vec2(x, y) * size;
      const float away = distanceTo(player, lo, lo + size);

      if (away > spec->loadDistance || away >= nearest)
        continue;

      bool made = false;

      for (const Tile& tile : getEntities<const Tile>())
        made = made || (tile.x == x && tile.y == y);

      if (made)
        continue;

      nearest = away;
      bestX = x;
      bestY = y;
    }

  if (nearest < std::numeric_limits<float>::max())
    make(bestX, bestY, *spec);
}

void TownSystem::clear(const sfs::Entity& tile, const TownSpec& spec)
{
  const Tile* made = tile.getComponent<const Tile>();

  if (!made)
    return;

  // What still could blow up; the rest of what could has.
  uint64_t intact = 0;

  for (const TileSlot& slot :
       sfs::hierarchy::childrenOf<const TileSlot, sfs::With<Explosive>>(tile))
    if (slot.slot < MOST_SLOTS)
      intact |= 1ull << slot.slot;

  if (const uint64_t spent = made->explosives & ~intact)
    registry->sceneData<Town>()->spent[keyOf(made->x, made->y)] |= spent;

  const glm::vec2 lo = glm::vec2(made->x, made->y) * spec.tileSize;
  send(TileClearedEvent{lo, lo + spec.tileSize});
  prefabs().despawn(tile);
}

void TownSystem::make(int x, int y, const TownSpec& spec)
{
  const Town* town = registry->sceneData<const Town>();

  if (!town)
    return;

  // Its block, by weight.
  float total = 0.0f;

  for (std::size_t i = 0; i < spec.blocks.size(); ++i)
    if (const BlockSpec* block = spec.blocks.get(i))
      total += std::max(block->weight, 0.0f);

  const BlockSpec* block = nullptr;
  float pick = unit(draw(town->seed, x, y, BLOCK)) * total;

  for (std::size_t i = 0; i < spec.blocks.size() && !block; ++i)
    if (const BlockSpec* candidate = spec.blocks.get(i))
    {
      pick -= std::max(candidate->weight, 0.0f);

      if (pick <= 0.0f)
        block = candidate;
    }

  if (!block)
  {
    LOG_WARN("Rotgut: the town has no block to put at a tile");
    return;
  }

  // Its ground, turned a quarter at random about its middle.
  const float turn =
      90.0f * static_cast<float>(draw(town->seed, x, y, TURN) % 4);
  sfs::TransformComponent placed;
  placed.position = glm::vec3((glm::vec2(x, y) + 0.5f) * spec.tileSize, 0.0f);
  placed.rotation =
      glm::angleAxis(glm::radians(turn), glm::vec3(0.0f, 0.0f, 1.0f));
  const sfs::Entity tile = prefabs().spawn(block->ground, placed);

  if (!tile.isValid())
    return;

  const auto spentHere = town->spent.find(keyOf(x, y));
  const uint64_t spent = spentHere == town->spent.end() ? 0 : spentHere->second;
  uint64_t explosives = 0;
  int slot = 0;

  for (const PropSlot& prop : block->slots)
    place(tile, x, y, slot++, prop, 0.0f, spent, explosives);

  // The roadside's, along each side in turn, in the tile's own frame.
  for (int side = 0; side < 4; ++side)
    for (const PropSlot& prop : spec.roadside)
      place(tile, x, y, slot++, prop, 90.0f * side - turn, spent, explosives);

  tile.addComponent<Tile>(Tile{x, y, explosives});
}

void TownSystem::place(const sfs::Entity& tile,
                       int x,
                       int y,
                       int slot,
                       const PropSlot& spec,
                       float turn,
                       uint64_t spent,
                       uint64_t& explosives)
{
  const Town* town = registry->sceneData<const Town>();

  if (spec.choices.empty() || !town)
    return;

  const uint64_t drawn = draw(town->seed, x, y, SLOT + slot);

  if (unit(drawn) >= spec.chance)
    return;

  const uint64_t again = mix(drawn);
  const sfs::PrefabRef& prefab = spec.choices[again % spec.choices.size()];
  const float jitter = (unit(mix(again)) * 2.0f - 1.0f) * spec.yawJitter;
  const glm::quat frame =
      glm::angleAxis(glm::radians(turn), glm::vec3(0.0f, 0.0f, 1.0f));
  sfs::TransformComponent placed;
  placed.position = frame * spec.at;
  placed.rotation = glm::angleAxis(
      glm::radians(turn + spec.yaw + jitter), glm::vec3(0.0f, 0.0f, 1.0f));
  const sfs::Entity prop = prefabs().spawn(prefab, placed, tile);

  if (!prop.isValid())
    return;

  prop.addComponent<TileSlot>(TileSlot{slot});

  if (slot >= MOST_SLOTS || !prop.hasComponent<Explosive>())
    return;

  explosives |= 1ull << slot;

  if (spent & (1ull << slot))
    send(SpentExplosiveRestoredEvent{prop});
}

} // namespace rotgut
