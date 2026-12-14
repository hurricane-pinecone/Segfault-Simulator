#include "engine/runtime/rendering/modules/decalModule.h"

#include "engine/core/components/decalProjectorComponent.h"
#include "engine/core/components/worldTransformComponent.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/logger/logger.h"
#include "engine/core/particles/decal.h"
#include "engine/core/rendering/decalAtlas.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/projectedDecal.h"
#include "engine/core/rendering/stains.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/modules/imageQuads.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"
#include "engine/runtime/rendering/space2D.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_uint2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
// The images marks use unless their spawn names one.
constexpr const char* SOFT_IMAGE = "white_dot";
constexpr const char* CRISP_IMAGE = "white_pixel";
// In 3D, how far above its surface a mark lies (so it doesn't flicker with it).
constexpr float LIFT = 0.01f;
// How big a spreading mark starts, against its full size.
constexpr float SPREAD_FROM = 0.2f;
// The most looks marks have: more fall back to the first.
constexpr std::size_t MOST_LOOKS = 0xffff;
// Seconds between a spreading mark's stamps into the stain layer.
constexpr float RESTAMP = 0.1f;
// Cells across a stain tile's inside: only those stained are drawn.
constexpr int STAIN_CELLS = 8;
// The most images the decal atlas is asked to hold.
constexpr std::size_t MOST_ATLAS_IMAGES = 4096;

// A projected mark's box, in the world: its middle where it landed, its +Z
// out of the surface, its image's +X level (along the ground's +X on a
// floor) turned by its rotation.
glm::mat4 boxOf(const DecalSpawn& spawn)
{
  const float facingLength = glm::length(spawn.facing);
  const glm::vec3 out = facingLength > 1e-6f ? spawn.facing / facingLength
                                             : glm::vec3(0.0f, 0.0f, 1.0f);
  glm::vec3 across = std::abs(out.z) < 0.9f
                         ? glm::cross(glm::vec3(0.0f, 0.0f, 1.0f), out)
                         : glm::cross(out, glm::vec3(0.0f, 1.0f, 0.0f));
  across = glm::normalize(across);
  const glm::vec3 up = glm::cross(out, across);
  const float c = std::cos(spawn.rotation);
  const float s = std::sin(spawn.rotation);
  const glm::vec3 x = across * c + up * s;
  const glm::vec3 y = up * c - across * s;
  return glm::mat4(glm::vec4(x * spawn.size.x, 0.0f),
                   glm::vec4(y * spawn.size.y, 0.0f),
                   glm::vec4(out * spawn.depth, 0.0f),
                   glm::vec4(spawn.worldPos, spawn.elevation, 1.0f));
}

// Where a point of the game's plane is drawn: on its Space2D, or in 3D on the
// ground (z up), a hair above it.
glm::vec3
onPlane(const Space2D* space2D, glm::vec2 position, float height, int layer)
{
  return space2D ? space2D->place(position, height, layer)
                 : glm::vec3(position, height + LIFT);
}

// Spreads a spot's key over the table.
uint64_t mix(uint64_t key)
{
  key ^= key >> 33;
  key *= 0xff51afd7ed558ccdULL;
  key ^= key >> 33;
  key *= 0xc4ceb9fe1a85ec53ULL;
  return key ^ (key >> 33);
}
} // namespace

DecalModule::DecalModule(AssetStore& assets, IRenderer* renderer)
    : m_assets(assets), m_renderer(renderer)
{
  if (!m_assets.getSurface(SOFT_IMAGE))
    m_assets.addRadialTexture(SOFT_IMAGE, 32);

  if (!m_assets.getSurface(CRISP_IMAGE))
    m_assets.addWhitePixelTexture(CRISP_IMAGE);
}

DecalModule::~DecalModule()
{
  if (m_renderer && m_stainLayer != 0)
    m_renderer->destroyStainLayer(m_stainLayer);
}

void DecalModule::update(double deltaTime)
{
  const auto dt = static_cast<float>(deltaTime);

  for (Projected& mark : m_projected)
  {
    if (!mark.live)
      continue;

    mark.age += dt;

    if (mark.lifetime >= 0.0f && mark.age >= mark.lifetime)
    {
      mark.live = false;
      --m_projectedLive;
    }
  }

  for (Merging& mark : m_merging)
  {
    mark.sinceStamped += dt;

    for (int axis = 0; axis < 2; ++axis)
      if (mark.growTo[axis] > 0.0f)
        mark.size[axis] =
            std::min(mark.growTo[axis], mark.size[axis] + mark.growRate * dt);
  }

  for (uint32_t slot = 0; slot < m_decals.size(); ++slot)
  {
    Decal& decal = m_decals[slot];

    if (!decal.live)
      continue;

    decal.age += dt;

    for (int axis = 0; axis < 2; ++axis)
      if (decal.growTo[axis] > 0.0f && decal.size[axis] < decal.growTo[axis])
        decal.size[axis] = std::min(
            decal.growTo[axis], decal.size[axis] + decal.growRate * dt);

    if (decal.lifetime >= 0.0f && decal.age >= decal.lifetime)
      kill(slot);
  }
}

void DecalModule::addDecal(const DecalSpawn& spawn)
{
  // Projected, where the renderer can; flat on the plane where it can't.
  if (spawn.depth > 0.0f && addProjected(spawn))
    return;

  if (m_max == 0)
    return;

  // To merge: waits to be stamped into the stain layer (nothing's seen
  // headless, so nothing's kept).
  if (spawn.merge && spawn.surface == DecalSurface::Ground &&
      spawn.dripSpeed <= 0.0f && m_renderer && !m_stainsUnsupported)
  {
    if (m_renderer->headless() || m_merging.size() >= m_max)
      return;

    Merging mark;
    mark.position = spawn.worldPos;
    mark.size = spawn.size;
    mark.rotation = spawn.rotation;
    mark.color = spawn.color;
    mark.look = lookOf(spawn);

    if (spawn.spreadTime > 0.0f)
    {
      mark.growTo = mark.size;
      mark.size *= SPREAD_FROM;
      mark.growRate = std::max(mark.growTo.x, mark.growTo.y) *
                      (1.0f - SPREAD_FROM) / spawn.spreadTime;
    }

    m_merging.push_back(mark);
    return;
  }

  Decal decal;
  decal.position = spawn.worldPos;
  decal.height = spawn.elevation;
  decal.size = spawn.size;
  decal.rotation = spawn.rotation;
  decal.color = spawn.color;
  decal.look = lookOf(spawn);
  // fadeRate (alpha a second) -> how long it lasts.
  decal.lifetime = spawn.fadeRate > 0.0f ? 1.0f / spawn.fadeRate : -1.0f;

  // A drip hangs from where it landed and runs down.
  if (spawn.dripSpeed > 0.0f)
  {
    decal.anchor = {0.5f, 0.0f};
    decal.growTo = {spawn.size.x, spawn.size.y * 5.0f};
    decal.growRate = spawn.dripSpeed;
  }

  decal.clipped = spawn.clipping == Clipping::Surface &&
                  spawn.clipMax.x > spawn.clipMin.x &&
                  spawn.clipMax.y > spawn.clipMin.y;
  decal.clipMin = spawn.clipMin;
  decal.clipMax = spawn.clipMax;

  // A spot full of lasting marks loses its oldest.
  if (decal.lifetime < 0.0f && m_perCell > 0)
  {
    decal.spot = spotOf(decal);

    if (m_spots.empty())
    {
      std::size_t length = 16;

      while (length < m_max * 2)
        length *= 2;

      m_spots.assign(length, Spot{});
    }

    const Spot& spot = m_spots[findSpot(decal.spot)];

    if (spot.key != 0 && spot.count >= static_cast<uint32_t>(m_perCell))
      kill(spot.oldest);
  }

  // Once the ring is full, the oldest mark makes way.
  uint32_t slot = 0;

  if (m_decals.size() < m_max)
  {
    slot = static_cast<uint32_t>(m_decals.size());
    m_decals.emplace_back();
  }
  else
  {
    slot = m_next;
    m_next = static_cast<uint32_t>((m_next + 1) % m_max);

    if (m_decals[slot].live)
      kill(slot);
  }

  // A pool wells up: from a fifth of its size, from its middle.
  if (spawn.spreadTime > 0.0f && spawn.dripSpeed <= 0.0f)
  {
    decal.growTo = decal.size;
    decal.size *= SPREAD_FROM;
    decal.growRate = std::max(decal.growTo.x, decal.growTo.y) *
                     (1.0f - SPREAD_FROM) / spawn.spreadTime;
  }

  decal.live = true;
  m_decals[slot] = decal;
  ++m_live;

  if (decal.spot == 0)
    return;

  const std::size_t at = findSpot(decal.spot);
  Spot& spot = m_spots[at];

  if (spot.key == 0)
  {
    spot = Spot{decal.spot, slot, slot, 1};
    ++m_spotsUsed;
    return;
  }

  m_decals[spot.newest].next = slot;
  spot.newest = slot;
  ++spot.count;
}

void DecalModule::computeCommands(const RenderContext& context)
{
  flush();
  project(context);

  if (!context.meshes)
    return;

  // Marks to merge with nothing to merge into are drawn one by one.
  if (!mergeStains(context))
  {
    for (const Merging& mark : m_merging)
      addUnmerged(mark);

    m_merging.clear();
  }

  if (m_live == 0)
    return;

  // In 3D the game's plane is the ground (z up), each mark a hair above what
  // it landed on.
  const Space2D* space2D = context.space2D;
  const Space2D space = space2D ? *space2D : Space2D{};
  const auto place = [&](glm::vec2 position, float height)
  { return onPlane(space2D, position, height, m_layer); };
  MeshLibrary& meshes = *context.meshes;

  if (!m_quad.valid())
    m_quad = imageQuad(meshes);

  m_commandOf.assign(m_looks.size(), NONE);

  for (const Decal& decal : m_decals)
  {
    if (!decal.live)
      continue;

    Look& look = m_looks[decal.look];

    if (!look.material.valid())
    {
      MeshMaterial material = imageMaterial(
          m_assets, look.image, look.normalImage, AlphaMode::Blend);
      material.roughness = look.roughness;
      look.material =
          meshes.setMaterial("decal:" + look.image + ":" + look.normalImage +
                                 ":" + std::to_string(look.roughness),
                             material);
    }

    if (m_commandOf[decal.look] == NONE)
    {
      m_commandOf[decal.look] = m_commands.size();
      MeshDrawCommand command;
      command.pass = RenderPass::Transparent;
      command.mesh = m_quad;
      command.materials = {look.material};
      m_commands.push_back(std::move(command));
    }

    MeshInstance instance;

    if (space2D && space.projection == Space2D::Projection::Flat)
    {
      // Upright on the screen, turned by its rotation (as the game's plane
      // turns), centred off its anchor (its image's y runs down the screen).
      const glm::vec2 size = decal.size;
      const float angle = decal.rotation * space.ySign();
      const glm::vec3 x(std::cos(angle), std::sin(angle), 0.0f);
      const glm::vec3 y(-x.y, x.x, 0.0f);
      glm::vec3 centre = space.place(decal.position, decal.height, m_layer) +
                         x * ((0.5f - decal.anchor.x) * size.x) -
                         y * ((0.5f - decal.anchor.y) * size.y);
      glm::vec2 shown = size;
      glm::vec4 uvRect(0.0f, 0.0f, 1.0f, 1.0f);

      // Unturned, it's cut to the surface it landed on, its image alike.
      if (decal.clipped && std::abs(angle) < 1.0e-3f)
      {
        const glm::vec3 a = space.place(decal.clipMin, decal.height);
        const glm::vec3 b = space.place(decal.clipMax, decal.height);
        const glm::vec2 from = glm::vec2(centre) - size * 0.5f;
        const glm::vec2 low =
            glm::max(from, glm::min(glm::vec2(a), glm::vec2(b)));
        const glm::vec2 high =
            glm::min(from + size, glm::max(glm::vec2(a), glm::vec2(b)));

        if (high.x <= low.x || high.y <= low.y)
          continue;

        // Image u runs along +X; v runs down it (-Y).
        uvRect = glm::vec4((low.x - from.x) / size.x,
                           1.0f - (high.y - from.y) / size.y,
                           (high.x - low.x) / size.x,
                           (high.y - low.y) / size.y);
        shown = high - low;
        centre = glm::vec3((low + high) * 0.5f, centre.z);
      }

      instance.model[0] = glm::vec4(x * shown.x, 0.0f);
      instance.model[1] = glm::vec4(y * shown.y, 0.0f);
      instance.model[3] = glm::vec4(centre, 1.0f);
      instance.uvRect = uvRect;
    }
    else
    {
      // Lying on the ground: a rectangle of the plane, drawn as the plane is
      // (isometric, or a 3D world's ground).
      const float c = std::cos(decal.rotation), s = std::sin(decal.rotation);
      const glm::vec2 x(c, s), y(-s, c);
      const glm::vec2 centre = decal.position +
                               x * ((0.5f - decal.anchor.x) * decal.size.x) +
                               y * ((decal.anchor.y - 0.5f) * decal.size.y);
      const glm::vec3 origin = place(centre, decal.height);
      const glm::vec3 along =
          place(centre + x * decal.size.x, decal.height) - origin;
      const glm::vec3 up =
          place(centre + y * decal.size.y, decal.height) - origin;
      instance.model[0] = glm::vec4(along, 0.0f);
      instance.model[1] = glm::vec4(up, 0.0f);
      instance.model[3] = glm::vec4(origin, 1.0f);
    }

    instance.model[2] = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
    instance.tint = decal.color;

    if (decal.lifetime > 0.0f)
      instance.tint.a *=
          glm::clamp(1.0f - decal.age / decal.lifetime, 0.0f, 1.0f);

    m_commands[m_commandOf[decal.look]].instances.push_back(instance);
  }
}

void DecalModule::init(const ModuleInit& init) { m_registry = init.registry; }

void DecalModule::setAtlasSize(uint32_t size)
{
  // A whole number of the atlas's cells across (DecalAtlasLayout::ALIGN).
  size = std::clamp(size, 64u, 8192u) / DecalAtlasLayout::ALIGN *
         DecalAtlasLayout::ALIGN;

  if (size == m_atlasSize)
    return;

  m_atlasSize = size;
  m_atlasMade = false; // made again as it's next used
}

void DecalModule::setCoverage(float cellSize, int perCell)
{
  m_cellSize = std::max(cellSize, 0.0f);
  m_perCell = std::max(perCell, 0);

  // The spots the marks lie on change with the cells: count them afresh.
  if (m_spots.empty())
    return;

  std::fill(m_spots.begin(), m_spots.end(), Spot{});
  m_spotsUsed = 0;

  for (Decal& decal : m_decals)
  {
    decal.spot = 0;
    decal.next = NONE;
  }
}

void DecalModule::setMaxDecals(std::size_t count)
{
  m_max = std::min<std::size_t>(count, NONE - 1);
  m_merging.clear();
  m_decals.clear();
  m_decals.shrink_to_fit();
  m_spots.clear();
  m_spotsUsed = 0;
  m_live = 0;
  m_next = 0;
}

void DecalModule::setMaxProjected(std::size_t count)
{
  m_maxProjected = std::min<std::size_t>(count, NONE - 1);
  m_projected.clear();
  m_projected.shrink_to_fit();
  m_projectedLive = 0;
  m_projectedNext = 0;
}

void DecalModule::setStainLayer(const StainLayerSettings& settings)
{
  if (settings == m_stainSettings)
    return;

  m_stainSettings = settings;

  // Made again, empty, when next stamped.
  if (m_renderer && m_stainLayer != 0)
    m_renderer->destroyStainLayer(m_stainLayer);

  m_stainLayer = 0;
  m_stainMaterial = {};
  m_stainTiles.clear();
}

std::size_t DecalModule::stainTiles() const
{
  return static_cast<std::size_t>(std::count_if(m_stainTiles.begin(),
                                                m_stainTiles.end(),
                                                [](const StainTile& tile)
                                                { return tile.live; }));
}

bool DecalModule::addProjected(const DecalSpawn& spawn)
{
  // Nothing's seen headless, so nothing's kept.
  if (!m_renderer || m_renderer->headless() || m_maxProjected == 0)
    return true;

  if (!ensureAtlas())
    return false;

  Projected mark;
  mark.box = boxOf(spawn);
  mark.color = spawn.color;
  mark.lifetime = spawn.fadeRate > 0.0f ? 1.0f / spawn.fadeRate : -1.0f;
  mark.look = lookOf(spawn);
  mark.live = true;

  // On an entity: kept in its space, so it moves and turns with it.
  if (spawn.follow)
    if (const auto* world =
            spawn.follow.getComponent<const WorldTransformComponent>())
    {
      mark.box = glm::inverse(world->matrix()) * mark.box;
      mark.follow = spawn.follow;
      mark.following = true;
    }

  if (m_projected.size() < m_maxProjected)
  {
    m_projected.push_back(mark);
    ++m_projectedLive;
    return true;
  }

  Projected& oldest = m_projected[m_projectedNext];
  m_projectedLive += oldest.live ? 0 : 1;
  oldest = mark;
  m_projectedNext =
      (m_projectedNext + 1) % static_cast<uint32_t>(m_projected.size());
  return true;
}

void DecalModule::addUnmerged(const Merging& mark)
{
  const Look& look = m_looks[mark.look];
  DecalSpawn spawn;
  spawn.worldPos = mark.position;
  spawn.size = mark.growTo.x > 0.0f ? mark.growTo : mark.size;
  spawn.rotation = mark.rotation;
  spawn.color = mark.color;
  spawn.textureId = &look.image;
  spawn.normalTextureId = &look.normalImage;
  spawn.roughness = look.roughness;

  if (mark.growRate > 0.0f)
    spawn.spreadTime = std::max(spawn.size.x, spawn.size.y) *
                       (1.0f - SPREAD_FROM) / mark.growRate;

  addDecal(spawn);
}

int32_t DecalModule::atlasImage(const std::string& image,
                                const std::string& normal)
{
  for (std::size_t i = 0; i < m_atlasImages.size(); ++i)
    if (m_atlasImages[i].image == image &&
        m_atlasImages[i].normalImage == normal)
      return static_cast<int32_t>(i);

  if (m_atlasImages.size() >= MOST_ATLAS_IMAGES)
    return -1;

  AtlasImage added;
  added.image = image;
  added.normalImage = normal;
  m_atlasImages.push_back(std::move(added));
  return static_cast<int32_t>(m_atlasImages.size() - 1);
}

bool DecalModule::ensureAtlas()
{
  if (m_atlasMade)
    return true;

  if (!m_renderer || m_atlasUnsupported)
    return false;

  if (!m_renderer->createDecalAtlas(m_atlasSize))
  {
    m_atlasUnsupported = true;
    return false;
  }

  m_atlas.reset(m_atlasSize);

  for (AtlasImage& image : m_atlasImages)
  {
    image.placed = false;
    image.unplaced = false;
  }

  m_atlasMade = true;
  return true;
}

std::size_t DecalModule::findSpot(uint64_t key) const
{
  const std::size_t mask = m_spots.size() - 1;
  std::size_t slot = mix(key) & mask;

  while (m_spots[slot].key != 0 && m_spots[slot].key != key)
    slot = (slot + 1) & mask;

  return slot;
}

void DecalModule::kill(uint32_t slot)
{
  Decal& decal = m_decals[slot];

  if (!decal.live)
    return;

  decal.live = false;
  --m_live;

  if (decal.spot == 0 || m_spots.empty())
    return;

  const std::size_t at = findSpot(decal.spot);
  Spot& spot = m_spots[at];
  decal.spot = 0;

  if (spot.key == 0)
    return;

  // Usually its spot's oldest; else found along its few marks.
  if (spot.oldest == slot)
    spot.oldest = decal.next;
  else
    for (uint32_t i = spot.oldest; i != NONE; i = m_decals[i].next)
      if (m_decals[i].next == slot)
      {
        m_decals[i].next = decal.next;

        if (spot.newest == slot)
          spot.newest = i;

        break;
      }

  decal.next = NONE;

  if (--spot.count == 0)
    removeSpot(at);
}

uint16_t DecalModule::lookOf(const DecalSpawn& spawn)
{
  const std::string& image = spawn.textureId && !spawn.textureId->empty()
                                 ? *spawn.textureId
                             : spawn.crisp ? CRISP_IMAGE
                                           : SOFT_IMAGE;
  static const std::string flat;
  const std::string& normal =
      spawn.normalTextureId ? *spawn.normalTextureId : flat;
  const float roughness = std::clamp(spawn.roughness, 0.0f, 1.0f);

  for (std::size_t i = 0; i < m_looks.size(); ++i)
    if (m_looks[i].roughness == roughness && m_looks[i].image == image &&
        m_looks[i].normalImage == normal)
      return static_cast<uint16_t>(i);

  if (m_looks.size() >= MOST_LOOKS)
    return 0;

  m_looks.push_back(Look{image, normal, roughness, {}});
  return static_cast<uint16_t>(m_looks.size() - 1);
}

bool DecalModule::mergeStains(const RenderContext& context)
{
  const Space2D* space2D = context.space2D;

  if (!m_renderer || m_stainsUnsupported ||
      (space2D && space2D->projection == Space2D::Projection::Flat))
    return false;

  if (m_stainLayer == 0)
  {
    if (m_merging.empty())
      return true;

    m_stainLayer = m_renderer->createStainLayer(m_stainSettings);

    if (m_stainLayer == 0)
    {
      m_stainsUnsupported = true;
      return false;
    }

    m_stainTiles.assign(static_cast<std::size_t>(std::clamp(
                            m_stainSettings.maxTiles, 1, STAIN_MOST_TILES)),
                        StainTile{});
  }

  // What's due: new marks, and spreading ones a few times a second until
  // they've grown (then let go).
  ++m_stainFrame;
  m_stamps.clear();
  m_cleared.clear();

  for (std::size_t i = 0; i < m_merging.size();)
  {
    Merging& mark = m_merging[i];
    const bool grown = mark.growTo.x <= 0.0f || (mark.size.x >= mark.growTo.x &&
                                                 mark.size.y >= mark.growTo.y);

    if (!mark.stamped || grown || mark.sinceStamped >= RESTAMP)
    {
      stamp(mark);
      mark.stamped = true;
      mark.sinceStamped = 0.0f;
    }

    if (!grown)
    {
      ++i;
      continue;
    }

    m_merging[i] = m_merging.back();
    m_merging.pop_back();
  }

  if (!m_stamps.empty() || !m_cleared.empty())
  {
    m_shapes.resize(m_looks.size());

    for (std::size_t i = 0; i < m_looks.size(); ++i)
    {
      if (!m_looks[i].shape)
        m_looks[i].shape = m_assets.imageTexture(m_looks[i].image);

      m_shapes[i] = m_looks[i].shape;
    }

    m_renderer->stampStains(
        m_stainLayer, StainUpdate{m_cleared, m_shapes, m_stamps});
  }

  // Its tiles' stained cells: a see-through quad for each run of them along
  // a row, its uvRect's x the tile's index plus where in it the quad starts
  // (inside the gutter).
  MeshLibrary& meshes = *context.meshes;

  if (!m_quad.valid())
    m_quad = imageQuad(meshes);

  if (!m_stainMaterial.valid())
  {
    MeshMaterial material;
    material.stainLayer = m_stainLayer;
    material.alphaMode = AlphaMode::Blend;
    material.roughness = m_stainSettings.roughness;
    m_stainMaterial =
        meshes.setMaterial("stains:" + std::to_string(m_stainLayer), material);
  }

  const float pitch =
      static_cast<float>(STAIN_TILE_TEXELS - 2 * STAIN_TILE_GUTTER) *
      std::max(m_stainSettings.texel, 1.0e-6f);
  const float inset = static_cast<float>(STAIN_TILE_GUTTER) /
                      static_cast<float>(STAIN_TILE_TEXELS);
  const float cell = pitch / STAIN_CELLS;
  const float cellUv = (1.0f - 2.0f * inset) / STAIN_CELLS;
  MeshDrawCommand command;
  command.pass = RenderPass::Transparent;
  command.mesh = m_quad;
  command.materials = {m_stainMaterial};

  for (uint32_t slot = 0; slot < m_stainTiles.size(); ++slot)
  {
    const StainTile& tile = m_stainTiles[slot];

    if (!tile.live)
      continue;

    const glm::vec2 corner(static_cast<float>(tile.x) * pitch,
                           static_cast<float>(tile.y + 1) * pitch);

    for (int row = 0; row < STAIN_CELLS; ++row)
      for (int column = 0; column < STAIN_CELLS;)
      {
        const auto stained = [&](int at)
        { return ((tile.cells >> (row * STAIN_CELLS + at)) & 1u) != 0; };

        if (!stained(column))
        {
          ++column;
          continue;
        }

        int end = column + 1;

        while (end < STAIN_CELLS && stained(end))
          ++end;

        const float across = static_cast<float>(end - column) * cell;
        const glm::vec2 centre(
            corner.x + static_cast<float>(column) * cell + across * 0.5f,
            corner.y - (static_cast<float>(row) + 0.5f) * cell);
        const glm::vec3 origin = onPlane(space2D, centre, 0.0f, m_layer);
        MeshInstance instance;
        instance.model[0] = glm::vec4(
            onPlane(space2D, centre + glm::vec2(across, 0.0f), 0.0f, m_layer) -
                origin,
            0.0f);
        instance.model[1] = glm::vec4(
            onPlane(space2D, centre + glm::vec2(0.0f, cell), 0.0f, m_layer) -
                origin,
            0.0f);
        instance.model[2] = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
        instance.model[3] = glm::vec4(origin, 1.0f);
        instance.uvRect = glm::vec4(static_cast<float>(slot) + inset +
                                        static_cast<float>(column) * cellUv,
                                    inset + static_cast<float>(row) * cellUv,
                                    static_cast<float>(end - column) * cellUv,
                                    cellUv);
        command.instances.push_back(instance);
        column = end;
      }
  }

  if (!command.instances.empty())
    m_commands.push_back(std::move(command));

  return true;
}

bool DecalModule::placeImage(AtlasImage& image)
{
  if (image.placed)
    return true;

  if (image.unplaced)
    return false;

  image.unplaced = true; // unless it's placed below
  const std::shared_ptr<const TextureData> source =
      m_assets.imageTexture(image.image);

  if (!source || source->width == 0 || source->height == 0 ||
      source->rgba.size() <
          static_cast<std::size_t>(source->width) * source->height * 4)
  {
    LOG_WARN("A projected decal's image '" + image.image +
             "' couldn't be read: its marks aren't drawn");
    return false;
  }

  const TextureData fitted =
      fitDecalImage(*source, std::max(m_atlasSize / 4, 1u), true);
  const std::optional<glm::uvec4> at =
      m_atlas.place(glm::uvec2(fitted.width, fitted.height));

  if (!at)
  {
    LOG_WARN("The decal atlas is full: image '" + image.image +
             "' isn't drawn (a bigger atlas: setAtlasSize())");
    return false;
  }

  // Each page's image at each of the atlas's sizes.
  const auto write = [&](uint32_t page, const TextureData& full, bool colour)
  {
    m_renderer->writeDecalAtlas(page, 0, *at, full);
    const std::vector<TextureData> mips =
        decalImageMips(full, DECAL_ATLAS_LEVELS, colour);

    for (uint32_t level = 1; level <= mips.size(); ++level)
    {
      const TextureData& mip = mips[level - 1];
      m_renderer->writeDecalAtlas(
          page,
          level,
          glm::uvec4(at->x >> level, at->y >> level, mip.width, mip.height),
          mip);
    }
  };
  write(0, fitted, true);
  image.normalMap = false;

  if (!image.normalImage.empty())
  {
    const std::shared_ptr<const TextureData> normal =
        m_assets.imageTexture(image.normalImage);
    const TextureData fittedNormal =
        normal && !normal->rgba.empty()
            ? fitDecalImage(
                  *normal, std::max(fitted.width, fitted.height), false)
            : TextureData{};

    if (fittedNormal.width == fitted.width &&
        fittedNormal.height == fitted.height)
    {
      write(1, fittedNormal, false);
      image.normalMap = true;
    }
    else
      LOG_WARN("A projected decal's normal map '" + image.normalImage +
               "' isn't its image's shape: it's drawn flat");
  }

  image.rect = glm::vec4(*at) / static_cast<float>(m_atlasSize);
  image.placed = true;
  image.unplaced = false;
  return true;
}

void DecalModule::project(const RenderContext& context)
{
  if (!context.decals || context.space2D)
    return;

  if (m_projectedLive > 0 && ensureAtlas())
    for (Projected& mark : m_projected)
    {
      if (!mark.live)
        continue;

      glm::mat4 box = mark.box;

      // It goes with the entity it's on.
      if (mark.following)
      {
        const auto* world =
            mark.follow
                ? mark.follow.getComponent<const WorldTransformComponent>()
                : nullptr;

        if (!world)
        {
          mark.live = false;
          --m_projectedLive;
          continue;
        }

        box = world->matrix() * box;
      }

      Look& look = m_looks[mark.look];

      if (look.atlasImage < 0)
        look.atlasImage = atlasImage(look.image, look.normalImage);

      if (look.atlasImage < 0 || !placeImage(m_atlasImages[look.atlasImage]))
        continue;

      const AtlasImage& image = m_atlasImages[look.atlasImage];
      ProjectedDecal decal;
      decal.boxToWorld = box;
      decal.rect = image.rect;
      decal.color = mark.color;

      if (mark.lifetime > 0.0f)
        decal.color.a *=
            glm::clamp(1.0f - mark.age / mark.lifetime, 0.0f, 1.0f);

      decal.roughness = look.roughness;
      decal.normalMap = image.normalMap;
      context.decals->push_back(decal);
    }

  if (!m_registry)
    return;

  for (auto [entity, world, projector] :
       m_registry->query<WorldTransformComponent, DecalProjectorComponent>())
  {
    if (!projector.enabled || projector.texture.empty())
      continue;

    if (!ensureAtlas())
      return;

    // Its image's place in the atlas, kept on it until its images change.
    const int32_t kept = projector.atlasImage;

    if (kept < 0 || static_cast<std::size_t>(kept) >= m_atlasImages.size() ||
        m_atlasImages[kept].image != projector.texture ||
        m_atlasImages[kept].normalImage != projector.normalTexture)
      projector.atlasImage =
          atlasImage(projector.texture, projector.normalTexture);

    if (projector.atlasImage < 0 ||
        !placeImage(m_atlasImages[projector.atlasImage]))
      continue;

    const AtlasImage& image = m_atlasImages[projector.atlasImage];
    ProjectedDecal decal;
    decal.boxToWorld = glm::scale(world.matrix(), projector.size);
    decal.rect = image.rect;
    decal.color = projector.color;
    decal.roughness = std::clamp(projector.roughness, 0.0f, 1.0f);
    decal.angleFade = std::clamp(projector.angleFade, 0.0f, 1.0f);
    decal.normalMap = image.normalMap;
    context.decals->push_back(decal);
  }
}

void DecalModule::removeSpot(std::size_t slot)
{
  // Backward-shift deletion: pulls each later entry of the run into the gap
  // if its home is at or before it, so lookups never stop short.
  const std::size_t mask = m_spots.size() - 1;
  std::size_t gap = slot;
  std::size_t next = (gap + 1) & mask;

  while (m_spots[next].key != 0)
  {
    const std::size_t home = mix(m_spots[next].key) & mask;

    if (((next - home) & mask) >= ((next - gap) & mask))
    {
      m_spots[gap] = m_spots[next];
      gap = next;
    }

    next = (next + 1) & mask;
  }

  m_spots[gap] = Spot{};
  --m_spotsUsed;
}

uint64_t DecalModule::spotOf(const Decal& decal) const
{
  // A cell twice the mark's size, in powers of two, unless one's set.
  int level = 0;
  float cell = m_cellSize;

  if (cell <= 0.0f)
  {
    const float size = std::max({decal.size.x, decal.size.y, 1.0e-6f});
    level =
        std::clamp(static_cast<int>(std::floor(std::log2(size))) + 1, -30, 30);
    cell = std::ldexp(1.0f, level);
  }

  constexpr uint64_t AXIS = (1ULL << 29) - 1;
  const auto x =
      static_cast<int64_t>(std::floor(decal.position.x / cell)) & AXIS;
  const auto y =
      static_cast<int64_t>(std::floor(decal.position.y / cell)) & AXIS;
  return (static_cast<uint64_t>(level + 32) << 58) |
         (static_cast<uint64_t>(x) << 29) | static_cast<uint64_t>(y);
}

uint32_t DecalModule::stainTile(int32_t x, int32_t y)
{
  // Kept already; else a free slot; else the tile stained longest ago (not
  // one stamped this frame, whose stamps would be lost).
  uint32_t free = NONE;
  uint32_t stalest = NONE;

  for (uint32_t i = 0; i < m_stainTiles.size(); ++i)
  {
    StainTile& tile = m_stainTiles[i];

    if (!tile.live)
    {
      if (free == NONE)
        free = i;

      continue;
    }

    if (tile.x == x && tile.y == y)
    {
      tile.stamped = m_stainFrame;
      return i;
    }

    if (tile.stamped < m_stainFrame &&
        (stalest == NONE || tile.stamped < m_stainTiles[stalest].stamped))
      stalest = i;
  }

  const uint32_t slot = free != NONE ? free : stalest;

  if (slot == NONE)
    return NONE;

  m_stainTiles[slot] = StainTile{x, y, m_stainFrame, 0, true};
  m_cleared.push_back(slot);
  return slot;
}

void DecalModule::stamp(const Merging& mark)
{
  // Into each tile it reaches, its gutter included, in that tile's texture
  // space: u along the plane's +x, v down its +y.
  const float texel = std::max(m_stainSettings.texel, 1.0e-6f);
  const float span = static_cast<float>(STAIN_TILE_TEXELS) * texel;
  const float pitch =
      static_cast<float>(STAIN_TILE_TEXELS - 2 * STAIN_TILE_GUTTER) * texel;
  const float gutter = static_cast<float>(STAIN_TILE_GUTTER) * texel;
  const float c = std::cos(mark.rotation), s = std::sin(mark.rotation);
  const glm::vec2 half = mark.size * 0.5f;
  const glm::vec2 reach(std::abs(c) * half.x + std::abs(s) * half.y,
                        std::abs(s) * half.x + std::abs(c) * half.y);
  const glm::vec2 low = (mark.position - reach - gutter) / pitch;
  const glm::vec2 high = (mark.position + reach + gutter) / pitch;
  // What it stains, its rim round it, in cells of a tile.
  const float cell = pitch / STAIN_CELLS;
  const glm::vec2 seenLow = mark.position - reach - m_stainSettings.rimWidth;
  const glm::vec2 seenHigh = mark.position + reach + m_stainSettings.rimWidth;
  const auto x0 = static_cast<int32_t>(std::floor(low.x));
  const auto y0 = static_cast<int32_t>(std::floor(low.y));
  const auto x1 = static_cast<int32_t>(std::floor(high.x));
  const auto y1 = static_cast<int32_t>(std::floor(high.y));

  // Bigger than the layer holds: nothing.
  if (static_cast<int64_t>(x1 - x0 + 1) * (y1 - y0 + 1) >
      static_cast<int64_t>(m_stainTiles.size()))
    return;

  for (int32_t y = y0; y <= y1; ++y)
    for (int32_t x = x0; x <= x1; ++x)
    {
      const uint32_t slot = stainTile(x, y);

      if (slot == NONE)
        continue;

      // Its cells, row 0 the tile's top.
      const glm::vec2 inside(
          static_cast<float>(x) * pitch, static_cast<float>(y + 1) * pitch);
      const auto cellOf = [](float at) {
        return std::clamp(static_cast<int>(std::floor(at)), 0, STAIN_CELLS - 1);
      };
      const int left = cellOf((seenLow.x - inside.x) / cell);
      const int right = cellOf((seenHigh.x - inside.x) / cell);
      const int top = cellOf((inside.y - seenHigh.y) / cell);
      const int bottom = cellOf((inside.y - seenLow.y) / cell);

      for (int row = top; row <= bottom; ++row)
        for (int column = left; column <= right; ++column)
          m_stainTiles[slot].cells |= uint64_t{1}
                                      << (row * STAIN_CELLS + column);

      const glm::vec2 corner(static_cast<float>(x) * pitch - gutter,
                             static_cast<float>(y + 1) * pitch + gutter);
      StainStamp stamp;
      stamp.centre =
          glm::vec2(mark.position.x - corner.x, corner.y - mark.position.y) /
          span;
      stamp.halfU = glm::vec2(c, -s) * (half.x / span);
      stamp.halfV = glm::vec2(s, c) * (half.y / span);
      stamp.color = mark.color;
      stamp.tile = slot;
      stamp.shape = mark.look;
      m_stamps.push_back(stamp);
    }
}

} // namespace sfs
