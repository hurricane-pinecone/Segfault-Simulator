#include "engine/runtime/rendering/modules/grassModule.h"

#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/capsuleCollider3DComponent.h"
#include "engine/core/components/grassBenderComponent.h"
#include "engine/core/components/grassComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/facilities/jobs.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/ext/vector_int4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/vector_relational.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <typeinfo>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
// Growing tiles brought on to the clock a frame, a grass at most (each about
// a 16 x 16 texel upload).
constexpr int GROWING_TILES_A_FRAME = 48;

// How many frames SFS_GRASS_GROWTH's log covers.
constexpr int GROWTH_LOG_FRAMES = 240;
} // namespace

GrassModule::GrassModule(IRenderer& renderer) : m_renderer(renderer)
{
  // A plain grass green, for grass without a material of its own.
  MeshMaterial green;
  green.baseColor = {0.26f, 0.48f, 0.14f, 1.0f};
  green.roughness = 0.85f;
  m_defaultMaterial = m_renderer.createMaterial(green);
}

GrassModule::~GrassModule()
{
  for (auto& [key, patch] : m_patches)
    m_renderer.destroyGrass(patch.gpu);

  m_renderer.destroyMaterial(m_defaultMaterial);
}

void GrassModule::update(double deltaTime)
{
  const float seconds = static_cast<float>(deltaTime);

  if (!m_noTrample)
  {
    SFS_PROFILE_SCOPE("grass/benders");
    gatherBenders(seconds);
  }

  // Without trampling a patch's map is still sent once, flat.
  for (auto& [key, patch] : m_patches)
  {
    if (!patch.gpu.valid())
      continue;

    bool changed = false;

    if (!m_noTrample)
    {
      SFS_PROFILE_SCOPE("grass/trample");
      changed = patch.trample.update(seconds, m_benders, patch.recovery);
    }

    if (!changed && patch.trample.size() == patch.uploadedTrample)
      continue;

    SFS_PROFILE_SCOPE("grass/trample upload");
    uploadTrample(patch);
  }
}

void GrassModule::computeCommands(const RenderContext& /*context*/)
{
  flush();

  if (!m_registry || !m_meshes)
    return;

  for (auto [entity, meshRenderer, grass] :
       m_registry->query<With<TransformComponent>,
                         MeshRendererComponent,
                         GrassComponent>())
  {
    const Patch* patch = find(entity);

    if (!patch || !patch->gpu.valid())
      continue;

    MaterialHandle material = grass.material.empty()
                                  ? MaterialHandle{}
                                  : m_meshes->material(grass.material);

    if (!material.valid())
      material = m_defaultMaterial;

    m_commands.push_back(
        GrassDrawCommand{patch->gpu,
                         material,
                         MeshHandle{patch->mesh},
                         patch->model,
                         {.density = grass.density,
                          .height = grass.height,
                          .heightVariation = grass.heightVariation,
                          .heightPatches = grass.heightPatches,
                          .heightPatchSize = grass.heightPatchSize,
                          .heightShading = grass.heightShading,
                          .width = grass.width,
                          .bladesPerTuft = grass.bladesPerTuft},
                         grass.stiffness,
                         grass.drawDistance,
                         grass.castsShadows,
                         grass.selfShadow,
                         meshRenderer.materials.empty()
                             ? MaterialHandle{}
                             : m_meshes->material(meshRenderer.materials[0]),
                         patch->vigour});
  }
}

void GrassModule::init(const ModuleInit& m)
{
  m_registry = m.registry;
  m_noTrample = debugFeatures::flag("SFS_GRASS_NO_TRAMPLE");
  m_growthLog = debugFeatures::flag("SFS_GRASS_GROWTH");

  if (m_noTrample)
    LOG_INFO("Nothing tramples grass (SFS_GRASS_NO_TRAMPLE)");
}

void GrassModule::prepare(const RenderContext& context)
{
  if (!m_registry || !context.meshes)
    return;

  m_meshes = context.meshes;

  for (auto& [key, patch] : m_patches)
    patch.seen = false;

  if (context.camera)
    m_camera = context.camera->position();

  for (const Entity& entity : m_registry->query<With<TransformComponent>,
                                                With<MeshRendererComponent>,
                                                With<GrassComponent>>())
    refresh(entity);

  // Grass whose entity (or component) is gone.
  for (auto it = m_patches.begin(); it != m_patches.end();)
    if (!it->second.seen)
    {
      m_renderer.destroyGrass(it->second.gpu);
      it = m_patches.erase(it);
    }
    else
      ++it;
}

void GrassModule::cut(const Entity& entity, GrassCut cut)
{
  Patch* patch = paintable(entity);

  if (!patch)
    return;

  ownStrip(*patch, cut.a, cut.b, cut.width);
  patch->maps.cut(cut);
}

void GrassModule::fill(const Entity& entity,
                       GrassMaps::Channel channel,
                       float value)
{
  if (Patch* patch = paintable(entity))
    patch->maps.fill(channel, value);
}

void GrassModule::finishWindows()
{
  for (auto& [key, patch] : m_patches)
  {
    if (!patch.nextWindow.valid())
      continue;

    patch.nextWindow.wait();
    useWindow(patch, patch.nextWindow.take());
  }
}

void GrassModule::flatten(const Entity& entity,
                          glm::vec3 center,
                          float radius,
                          float to,
                          float softness)
{
  Patch* patch = paintable(entity);

  if (!patch)
    return;

  patch->maps.flatten(glm::vec2(ownPoint(*patch, center)),
                      radius / sidewaysScale(patch->model),
                      to,
                      softness);
}

float GrassModule::flattened(const Entity& entity, glm::vec2 point) const
{
  const Patch* patch = find(entity);
  return patch ? patch->trample.flattened(point) : 0.0f;
}

const GrassGround* GrassModule::ground(const Entity& entity) const
{
  const Patch* patch = find(entity);
  return patch ? &patch->ground : nullptr;
}

float GrassModule::lengthAt(const Entity& entity, glm::vec3 point) const
{
  const Patch* patch = find(entity);

  if (!patch)
    return 1.0f;

  const glm::vec2 own(ownPoint(*patch, point));
  const float vigour =
      grassVigour(patch->vigourField.get(), patch->vigour, glm::vec2(point));
  const float most = glm::mix(
      patch->vigour.on ? patch->vigour.lengthLeast : 1.0f, 1.0f, vigour);
  return std::min(patch->maps.sampleNow(GrassMaps::Length, own),
                  patch->maps.sample(GrassMaps::Length, own) * most);
}

GrassMaps* GrassModule::maps(const Entity& entity)
{
  Patch* patch = paintable(entity);
  return patch ? &patch->maps : nullptr;
}

void GrassModule::roll(const Entity& entity, GrassRoll roll)
{
  Patch* patch = paintable(entity);

  if (!patch)
    return;

  ownStrip(*patch, roll.a, roll.b, roll.width);
  patch->maps.roll(roll);
}

float GrassModule::sample(const Entity& entity,
                          GrassMaps::Channel channel,
                          glm::vec3 point) const
{
  const Patch* patch = find(entity);

  if (!patch)
    return GrassMaps::defaultValue(channel);

  return patch->maps.sample(channel, glm::vec2(ownPoint(*patch, point)));
}

void GrassModule::setClock(double growthDays)
{
  m_clock = growthDays;

  for (auto& [key, patch] : m_patches)
    patch.maps.setClock(growthDays);
}

void GrassModule::setPainter(const Entity& entity, GrassPainter painter)
{
  // (Kept for when it's grown, if it isn't yet: its first maps are painted.)
  Patch& patch = m_patches[entity.getKey()];

  if (patch.painter == painter)
    return;

  patch.painter = painter;
  patch.paintStale = true;
}

void GrassModule::setVigour(const Entity& entity,
                            std::shared_ptr<const GrassVigourField> field,
                            const GrassVigourSettings& settings)
{
  // (Kept for when it's grown, if it isn't yet.)
  Patch* patch = nullptr;

  if (const auto it = m_patches.find(entity.getKey()); it != m_patches.end())
    patch = &it->second;
  else if (!(patch = refresh(entity)))
    return;

  patch->vigourField = std::move(field);
  patch->vigour = settings;
}

void GrassModule::stamp(const Entity& entity,
                        GrassMaps::Channel channel,
                        glm::vec3 center,
                        float radius,
                        float value,
                        GrassMaps::Blend blend,
                        float strength,
                        float softness)
{
  Patch* patch = paintable(entity);

  if (!patch)
    return;

  patch->maps.stamp(channel,
                    glm::vec2(ownPoint(*patch, center)),
                    radius / sidewaysScale(patch->model),
                    value,
                    blend,
                    strength,
                    softness);
}

void GrassModule::terrainPainted(const Entity& entity)
{
  const auto it = m_patches.find(entity.getKey());

  if (it == m_patches.end() || !it->second.terrain)
    return;

  it->second.coverStale = true; // worked out again next frame
}

bool GrassModule::windowed(const Entity& entity) const
{
  const Patch* patch = find(entity);
  return patch && patch->windowed;
}

float GrassModule::windowReach(float drawDistance)
{
  return 1.2f * std::max(drawDistance, 1.0f) + windowSlack(drawDistance);
}

GrassModule::Window GrassModule::buildWindow(const Source& source,
                                             const glm::mat4& model,
                                             glm::vec2 center,
                                             float half,
                                             float trampleHeight,
                                             const GrassMaps* painted,
                                             GrassPainter painter,
                                             const TerrainMaterial* terrain,
                                             std::optional<double> clock)
{
  Window window;
  window.center = center;
  window.half = half;
  window.model = model;
  window.trampleHeight = trampleHeight;
  const GrassGrid grid = grassWindow(
      source.min, source.max, center, half, kGrassTexel / sidewaysScale(model));

  if (grid.empty())
    return window;

  window.ground = GrassGround::build(
      source.positions, source.indices, model, source.uvs, &grid);

  if (window.ground.empty())
    return window;

  window.trample = GrassTrample(window.ground, model, trampleHeight);
  window.maps = GrassMaps(grid);

  // Its paint, as it is over this part of the mesh.
  if (painted && !painted->empty())
    for (int c = 0; c < GrassMaps::kChannels; ++c)
    {
      const auto channel = static_cast<GrassMaps::Channel>(c);

      for (int y = 0; y < grid.size.y; ++y)
        for (int x = 0; x < grid.size.x; ++x)
          window.maps.set(
              channel, x, y, painted->sample(channel, grid.center(x, y)));
    }

  if (painter)
    painter(window.maps, model);

  if (terrain)
    window.cover = coverOf(window.ground, grid, *terrain);

  // All of its maps' images too (a 1024^2 grid's take tens of milliseconds:
  // not on the frame that puts it in place).
  if (clock)
    window.maps.setClock(*clock);

  window.images = imagesOf(window.maps, window.cover);
  return window;
}

uint8_t GrassModule::coveredBy(uint8_t coverage, uint8_t cover)
{
  return static_cast<uint8_t>((coverage * cover + 127) / 255);
}

const std::vector<uint8_t>& GrassModule::coverFor(const Patch& patch)
{
  static const std::vector<uint8_t> kNone;
  return patch.terrain && patch.coverGrid == patch.maps.grid() ? patch.cover
                                                               : kNone;
}

std::vector<uint8_t> GrassModule::coverOf(const GrassGround& ground,
                                          const GrassGrid& grid,
                                          const TerrainMaterial& terrain)
{
  // Each of the maps' texels at the ground's texel under it, by the
  // terrain's layers there.
  const GrassGrid& groundGrid = ground.grid();
  std::vector<uint8_t> cover(grid.count(), 255);

  if (!ground.hasUvs() || groundGrid.empty())
    return cover;

  for (int y = 0; y < grid.size.y; ++y)
    for (int x = 0; x < grid.size.x; ++x)
    {
      const glm::ivec2 at = glm::clamp(
          glm::ivec2(glm::floor(groundGrid.toTexels(grid.center(x, y)))),
          glm::ivec2(0),
          groundGrid.size - 1);

      // Where there's no ground (a hole in the mesh) nothing grows anyway:
      // left full, so the grass round a hole doesn't give out toward it as
      // at an edge (see grassShape() in meshGrassGrow.wgsl).
      if (!ground.has(at.x, at.y))
        continue;

      const float grows = terrainGrass(terrain, ground.uv(at.x, at.y));
      cover[std::size_t(y) * grid.size.x + x] = static_cast<uint8_t>(
          std::lround(std::clamp(grows, 0.0f, 1.0f) * 255.0f));
    }

  return cover;
}

void GrassModule::coverRepainted(Patch& patch)
{
  std::vector<uint8_t> cover =
      coverOf(patch.ground, patch.coverGrid, *patch.terrain);
  // The blocks of texels (as GrassMaps::takeGrownChanged()'s) where it
  // changed, run together along their rows, and all of them as one.
  constexpr int BLOCK = GrassMaps::kGrownBlock;
  const glm::ivec2 size = patch.coverGrid.size;
  const glm::ivec2 blocks = (size + BLOCK - 1) / BLOCK;

  for (int by = 0; by < blocks.y; ++by)
  {
    int run = -1; // the first block of a run of changed ones

    for (int bx = 0; bx <= blocks.x; ++bx)
    {
      bool changed = false;

      for (int y = by * BLOCK;
           bx < blocks.x && !changed && y < std::min((by + 1) * BLOCK, size.y);
           ++y)
        for (int x = bx * BLOCK; x < std::min((bx + 1) * BLOCK, size.x); ++x)
        {
          const std::size_t i = std::size_t(y) * size.x + x;

          if (i < patch.cover.size() && cover[i] != patch.cover[i])
          {
            changed = true;
            break;
          }
        }

      if (changed && run < 0)
        run = bx;

      if (changed || run < 0)
        continue;

      const glm::ivec4 rect(run * BLOCK,
                            by * BLOCK,
                            std::min(bx * BLOCK, size.x),
                            std::min((by + 1) * BLOCK, size.y));
      run = -1;
      unite(patch.coverFrom,
            patch.coverTo,
            glm::ivec2(rect.x, rect.y),
            glm::ivec2(rect.z, rect.w));
      patch.coverRegrow.push_back(rect);
    }
  }

  patch.cover = std::move(cover);
}

const GrassModule::Patch* GrassModule::find(const Entity& entity) const
{
  const auto it = m_patches.find(entity.getKey());
  return it != m_patches.end() && it->second.gpu.valid() ? &it->second
                                                         : nullptr;
}

void GrassModule::gatherBenders(float seconds)
{
  m_benders.clear();

  if (!m_registry)
    return;

  m_positions.clear();
  // `part`: which of an entity's shapes (it may have several), so each keeps
  // its own last position.
  const auto add =
      [&](const Entity& entity, int part, glm::vec3 center, float radius)
  {
    const uint64_t key = entity.getKey() ^ (uint64_t(part) << 56);
    glm::vec3 velocity(0.0f);

    if (const auto last = m_lastPositions.find(key);
        last != m_lastPositions.end() && seconds > 0.0f)
      velocity = (center - last->second) / seconds;

    m_positions[key] = center;
    m_benders.push_back({center, radius, velocity});
  };

  // A collider-fitted bender: a sphere for each of its solid colliders (a
  // sphere as itself; a box or capsule as a sphere as wide as its footprint,
  // its bottom where theirs is).
  const auto addColliders = [&](const Entity& entity, const glm::mat4& model)
  {
    const glm::vec3 scale(glm::length(glm::vec3(model[0])),
                          glm::length(glm::vec3(model[1])),
                          glm::length(glm::vec3(model[2])));

    if (const SphereCollider3DComponent* sphere =
            entity.getComponent<const SphereCollider3DComponent>())
    {
      if (!sphere->trigger)
        add(entity,
            0,
            glm::vec3(model * glm::vec4(sphere->offset, 1.0f)),
            sphere->radius * largestScale(model));
    }

    if (const BoxCollider3DComponent* box =
            entity.getComponent<const BoxCollider3DComponent>())
    {
      if (!box->trigger)
      {
        const glm::vec3 half = box->size * scale * 0.5f;
        const float radius = std::max(half.x, half.y);
        const glm::vec3 center(model * glm::vec4(box->offset, 1.0f));
        add(entity, 1, center - glm::vec3(0.0f, 0.0f, half.z - radius), radius);
      }
    }

    if (const CapsuleCollider3DComponent* capsule =
            entity.getComponent<const CapsuleCollider3DComponent>())
    {
      if (!capsule->trigger)
      {
        const float radius = capsule->radius * std::max(scale.x, scale.y);
        const float half = capsule->height * scale.z * 0.5f;
        const glm::vec3 center(model * glm::vec4(capsule->offset, 1.0f));
        add(entity,
            2,
            center - glm::vec3(0.0f, 0.0f, std::max(half - radius, 0.0f)),
            radius);
      }
    }
  };

  for (auto [entity, bender] :
       m_registry->query<With<TransformComponent>, GrassBenderComponent>())
  {
    const glm::mat4 model = hierarchy::worldMatrix(entity);

    if (bender.fitColliders)
    {
      addColliders(entity, model);
      continue;
    }

    // Around its mesh, as placed: its middle, and its largest half-extent.
    const auto* renderer = bender.fitMesh && m_meshes
                               ? entity.getComponent<MeshRendererComponent>()
                               : nullptr;
    const Aabb* bounds =
        renderer ? m_meshes->posedBounds(renderer->mesh, entity.getId())
                 : nullptr;

    if (bounds && !bounds->empty())
    {
      const glm::vec3 half = (bounds->max - bounds->min) * 0.5f *
                             glm::vec3(glm::length(glm::vec3(model[0])),
                                       glm::length(glm::vec3(model[1])),
                                       glm::length(glm::vec3(model[2])));
      const glm::vec3 middle = (bounds->min + bounds->max) * 0.5f;
      add(entity,
          3,
          glm::vec3(model * glm::vec4(middle + bender.offset, 1.0f)),
          std::max({half.x, half.y, half.z}));
    }
    else
      add(entity,
          3,
          glm::vec3(model * glm::vec4(bender.offset, 1.0f)),
          bender.radius * largestScale(model));
  }

  m_lastPositions.swap(m_positions);
}

GrassModule::MapImages GrassModule::imagesOf(GrassMaps& maps,
                                             const std::vector<uint8_t>& cover)
{
  // As uploadMaps() works out a changed rectangle, for all of them.
  MapImages images;
  images.grid = maps.grid();
  const glm::ivec2 size = images.grid.size;

  if (size.x <= 0 || size.y <= 0)
    return images;

  maps.pixels(glm::ivec2(0), size, images.shape, images.data);

  if (cover.size() == std::size_t(size.x) * size.y)
    for (std::size_t i = 0; i < cover.size(); ++i)
    {
      uint8_t& coverage = images.shape[i * 4];
      coverage = coveredBy(coverage, cover[i]);
    }

  grassEdgeBand(images.shape, size);
  maps.keepBand(glm::ivec2(0), size, images.shape);
  nowOf(maps, cover, glm::ivec2(0), size, images.now, images.cut);
  return images;
}

void GrassModule::nowOf(const GrassMaps& maps,
                        const std::vector<uint8_t>& cover,
                        glm::ivec2 from,
                        glm::ivec2 to,
                        std::vector<uint8_t>& now,
                        std::vector<uint8_t>& cut)
{
  maps.nowPixels(from, to, now);
  maps.cutPixels(from, to, cut);
  const GrassGrid& grid = maps.grid();

  if (cover.size() != std::size_t(grid.size.x) * grid.size.y)
    return;

  const int width = to.x - from.x;

  for (int y = from.y; y < to.y; ++y)
    for (int x = from.x; x < to.x; ++x)
    {
      uint8_t& coverage =
          now[(std::size_t(y - from.y) * width + (x - from.x)) * 4];
      coverage = coveredBy(coverage, cover[std::size_t(y) * grid.size.x + x]);
    }
}

glm::vec3 GrassModule::ownPoint(const Patch& patch, glm::vec3 point)
{
  return glm::vec3(patch.toOwn * glm::vec4(point, 1.0f));
}

void GrassModule::ownStrip(const Patch& patch,
                           glm::vec2& a,
                           glm::vec2& b,
                           float& width)
{
  // The strip lies at the mesh's own height.
  const float height = patch.model[3].z;
  a = glm::vec2(patch.toOwn * glm::vec4(a, height, 1.0f));
  b = glm::vec2(patch.toOwn * glm::vec4(b, height, 1.0f));
  width /= sidewaysScale(patch.model);
}

GrassModule::Patch* GrassModule::paintable(const Entity& entity)
{
  // As of the last frame, if it was drawn then (a game may stamp many times
  // a frame); else made now.
  const auto it = m_patches.find(entity.getKey());
  Patch* patch = it != m_patches.end() && it->second.gpu.valid() &&
                         entity.hasComponent<GrassComponent>()
                     ? &it->second
                     : refresh(entity);

  if (!patch)
    return nullptr;

  if (patch->maps.empty())
    patch->maps = GrassMaps(patch->ground.grid());

  return patch;
}

GrassModule::Patch* GrassModule::refresh(const Entity& entity)
{
  const auto* grass = entity.getComponent<const GrassComponent>();
  const auto* renderer = entity.getComponent<const MeshRendererComponent>();

  if (!m_meshes || !grass || !renderer ||
      !entity.hasComponent<TransformComponent>())
    return nullptr;

  const MeshHandle mesh = renderer->mesh;

  if (m_meshes->isMissing(mesh))
    return nullptr; // not loaded (yet): grass once it is

  Patch& patch = m_patches[entity.getKey()];
  patch.seen = true;
  patch.recovery = grass->recovery;
  const glm::mat4 model = hierarchy::worldMatrix(entity);

  // A mesh much wider than its grass reaches either side of the camera grows
  // it in a window around the camera.
  const Aabb* bounds = m_meshes->bounds(mesh);
  const float reach = windowReach(grass->drawDistance) / sidewaysScale(model);
  const bool windowed = bounds && !bounds->empty() &&
                        std::max(bounds->max.x - bounds->min.x,
                                 bounds->max.y - bounds->min.y) > 2.5f * reach;

  // The ground again only when the mesh, or how it's turned or scaled,
  // changes (moving it doesn't).
  const glm::mat3 turn(model);
  const bool rebuild =
      patch.mesh != mesh.id || patch.turn != turn || patch.windowed != windowed;

  if (rebuild)
  {
    m_renderer.destroyGrass(patch.gpu);
    patch.gpu = {};
    patch.windowed = windowed;
    patch.nextWindow = AsyncResult<Window>();
    patch.windowHalf = 0.0f;
    patch.source.reset();

    if (windowed)
    {
      // Its triangles kept, for its windows (the first is built below).
      auto source = std::make_shared<Source>();
      const auto positions = m_meshes->positions(mesh);
      const auto indices = m_meshes->indices(mesh);
      const auto uvs = m_meshes->uvs(mesh);
      source->positions.assign(positions.begin(), positions.end());
      source->indices.assign(indices.begin(), indices.end());
      source->uvs.assign(uvs.begin(), uvs.end());
      source->min = glm::vec2(bounds->min);
      source->max = glm::vec2(bounds->max);
      patch.source = std::move(source);
      patch.ground = GrassGround();
    }
    else
    {
      patch.ground = GrassGround::build(m_meshes->positions(mesh),
                                        m_meshes->indices(mesh),
                                        model,
                                        m_meshes->uvs(mesh));
      patch.gpu = m_renderer.createGrass(patch.ground);
      patch.uploadedTrample = glm::ivec2(0);
    }

    patch.coverGrid = {};
    patch.mesh = mesh.id;
    patch.turn = turn;
    patch.sendMaps = true;
  }

  if (patch.windowed)
  {
    // Its trample map comes with its window.
    if (patch.model != model || patch.trampleHeight != tallest(*grass))
      patch.windowStale = true;

    patch.model = model;
    patch.toOwn = glm::inverse(model);
  }
  else if (rebuild || patch.model != model ||
           patch.trampleHeight != tallest(*grass))
  {
    patch.model = model;
    patch.toOwn = glm::inverse(model);
    patch.trampleHeight = tallest(*grass);
    patch.trample = GrassTrample(patch.ground, model, patch.trampleHeight);
  }

  // Painted again (in the editor, or by setting `paint`): its maps start over
  // from it (a window's: from the next one).
  if (patch.paint != grass->paint || patch.paintStale ||
      (rebuild && patch.windowed))
  {
    patch.paint = grass->paint;
    patch.paintStale = false;

    if (patch.windowed)
    {
      GrassMaps painted = GrassMaps::fromJson(grass->paint);
      patch.painted =
          painted.empty()
              ? nullptr
              : std::make_shared<const GrassMaps>(std::move(painted));
      patch.windowStale = true;
    }
    else
    {
      patch.maps = GrassMaps::fromJson(grass->paint);

      if (patch.painter && !patch.ground.empty())
      {
        if (patch.maps.empty())
          patch.maps = GrassMaps(patch.ground.grid());

        patch.painter(patch.maps, model);
      }

      patch.sendMaps = true;
      patch.coverMadeMaps = false;
    }
  }

  // A terrain under it (or none any more): how much it lets grow, again.
  std::shared_ptr<const TerrainMaterial> terrain = terrainUnder(entity);
  // (By what decides the grass, not which object: a terrain standing in for
  // a game's painted material is made again whenever it's painted.)
  const bool sameCover =
      terrain == patch.terrain ||
      (terrain && patch.terrain && terrain->splat == patch.terrain->splat &&
       terrain->layers == patch.terrain->layers);

  if (sameCover)
    patch.terrain = std::move(terrain);
  else if (patch.windowed)
  {
    patch.terrain = std::move(terrain);
    patch.windowStale = true;
  }
  else if (terrain && patch.terrain)
  {
    // The same terrain painted again: what changed of it.
    patch.terrain = std::move(terrain);
    patch.coverStale = true;
  }
  else
  {
    patch.terrain = std::move(terrain);
    patch.coverGrid = {};
    patch.sendMaps = true;

    // Maps made only for the terrain's sake go again with it.
    if (!patch.terrain && patch.coverMadeMaps &&
        patch.maps == GrassMaps(patch.maps.grid()))
      patch.maps = GrassMaps();

    patch.coverMadeMaps = false;
  }

  if (patch.windowed)
  {
    SFS_PROFILE_SCOPE("grass/window");
    windowAround(patch, *grass);
  }
  else if (patch.terrain && patch.maps.empty() && !patch.ground.empty())
  {
    patch.maps = GrassMaps(patch.ground.grid());
    patch.coverMadeMaps = true;
  }

  if (patch.terrain && !patch.maps.empty() &&
      (patch.coverGrid != patch.maps.grid() || patch.coverStale))
  {
    SFS_PROFILE_SCOPE("grass/cover");

    if (patch.coverGrid == patch.maps.grid())
      coverRepainted(patch);
    else
    {
      workOutCover(patch);
      patch.sendMaps = true;
    }
  }

  patch.coverStale = false;
  {
    SFS_PROFILE_SCOPE("grass/maps upload");
    uploadMaps(patch);
  }
  return patch.gpu.valid() ? &patch : nullptr;
}

float GrassModule::sidewaysScale(const glm::mat4& model)
{
  return std::max(0.5f * (glm::length(glm::vec3(model[0])) +
                          glm::length(glm::vec3(model[1]))),
                  1e-6f);
}

float GrassModule::tallest(const GrassComponent& grass)
{
  return grass.height * (1.0f + grass.heightVariation * 0.5f);
}

std::shared_ptr<const TerrainMaterial>
GrassModule::terrainUnder(const Entity& entity)
{
  const auto* meshRenderer = entity.getComponent<const MeshRendererComponent>();

  if (!m_meshes || !meshRenderer)
    return nullptr;

  const std::optional<DrawnTerrain> drawn =
      drawnTerrain(*m_meshes, *meshRenderer);

  return drawn && terrainLimitsGrass(*drawn->look->terrain)
             ? drawn->look->terrain
             : nullptr;
}

void GrassModule::unite(glm::ivec2& from,
                        glm::ivec2& to,
                        glm::ivec2 addFrom,
                        glm::ivec2 addTo)
{
  if (to.x <= from.x || to.y <= from.y)
  {
    from = addFrom;
    to = addTo;
    return;
  }

  from = glm::min(from, addFrom);
  to = glm::max(to, addTo);
}

void GrassModule::uploadMaps(Patch& patch)
{
  if (!patch.gpu.valid())
    return;

  uploadVigour(patch);

  // Its growth on to the clock: the tiles that have changed by a step.
  if (m_clock)
    patch.maps.setClock(*m_clock);

  patch.maps.update(GROWING_TILES_A_FRAME);

  // All of them for a new grid (or new maps); else just what changed.
  if (patch.maps.grid() != patch.uploadedGrid)
    patch.sendMaps = true;

  if (patch.sendMaps)
    patch.maps.markAllChanged();

  auto [from, to] = patch.maps.takeChanged();
  bool shapeChanged = patch.maps.takeShapeChanged() || patch.sendMaps;
  std::vector<glm::ivec4> regrow = patch.maps.takeGrownChanged();
  // And where the terrain under it changed.
  const bool coverChanged = patch.coverTo.x > patch.coverFrom.x &&
                            patch.coverTo.y > patch.coverFrom.y;

  if (coverChanged)
  {
    unite(from, to, patch.coverFrom, patch.coverTo);
    regrow.insert(
        regrow.end(), patch.coverRegrow.begin(), patch.coverRegrow.end());
    shapeChanged = true;
  }

  patch.coverFrom = patch.coverTo = glm::ivec2(0);
  patch.coverRegrow.clear();
  const std::vector<int> tilesNow = patch.maps.takeTilesNow();
  const bool activeChanged = patch.maps.takeActiveChanged() || patch.sendMaps;
  const bool rect = to.x > from.x && to.y > from.y;

  // SFS_GRASS_GROWTH: how much of it's growing, what that sends up, and how
  // much memory its maps take, every GROWTH_LOG_FRAMES frames.
  if (m_growthLog)
  {
    patch.tilesSent += tilesNow.size();

    if (++patch.framesLogged >= GROWTH_LOG_FRAMES)
    {
      std::size_t active = 0;

      for (const uint8_t a : patch.maps.activeTiles())
        active += a;

      LOG_INFO("Grass growth (" + std::to_string(patch.maps.grid().size.x) +
               " x " + std::to_string(patch.maps.grid().size.y) + " texels): " +
               std::to_string(patch.maps.growingTiles()) + " tiles growing, " +
               std::to_string(active) + " grown as they are now, " +
               std::to_string(patch.tilesSent) + " sent in " +
               std::to_string(GROWTH_LOG_FRAMES) + " frames; its maps " +
               std::to_string(patch.maps.bytes() / 1024) + " KB");
      patch.framesLogged = 0;
      patch.tilesSent = 0;
    }
  }

  if (!patch.sendMaps && !rect && tilesNow.empty() && !activeChanged)
    return;

  const glm::ivec2 size = patch.maps.grid().size;
  std::vector<uint8_t>& shape = m_scratchShape;
  std::vector<uint8_t>& data = m_scratchData;
  std::vector<uint8_t>& now = m_scratchNow;
  std::vector<uint8_t>& cut = m_scratchCut;
  shape.clear();
  data.clear();
  now.clear();
  cut.clear();
  // A new window's: all of it, worked out with it in the background (unless
  // its cover's been painted since).
  const bool ready = patch.sendMaps && patch.ready.grid == patch.maps.grid() &&
                     !patch.ready.shape.empty() && rect && shapeChanged &&
                     !coverChanged;

  if (ready)
  {
    from = glm::ivec2(0);
    to = size;
    shape = std::move(patch.ready.shape);
    data = std::move(patch.ready.data);
    now = std::move(patch.ready.now);
    cut = std::move(patch.ready.cut);
  }
  else if (rect && shapeChanged)
  {
    // The band where grass gives out at a fall in coverage moves with it
    // (grassEdgeBand()): sent kGrassEdgeBand texels round what changed,
    // worked out from as far again past that.
    const glm::ivec2 band(kGrassEdgeBand);
    from = glm::max(from - band, glm::ivec2(0));
    to = glm::min(to + band, size);
    const glm::ivec2 readFrom = glm::max(from - band, glm::ivec2(0));
    const glm::ivec2 readTo = glm::min(to + band, size);
    patch.maps.pixels(readFrom, readTo, shape, data);
    // Less where the terrain under it keeps grass off.
    const int readWidth = readTo.x - readFrom.x;

    if (patch.terrain && patch.coverGrid == patch.maps.grid())
      for (int y = readFrom.y; y < readTo.y; ++y)
        for (int x = readFrom.x; x < readTo.x; ++x)
        {
          uint8_t& coverage = shape[(std::size_t(y - readFrom.y) * readWidth +
                                     (x - readFrom.x)) *
                                    4];
          coverage = coveredBy(
              coverage,
              patch.cover[std::size_t(y) * patch.coverGrid.size.x + x]);
        }

    grassEdgeBand(shape, readTo - readFrom);

    // Just the texels to send, if it read more round them.
    if (readFrom != from || readTo != to)
    {
      const int width = to.x - from.x;
      std::size_t at = 0;

      for (int y = from.y; y < to.y; ++y)
      {
        const std::size_t row =
            (std::size_t(y - readFrom.y) * readWidth + (from.x - readFrom.x)) *
            4;
        std::copy_n(shape.begin() + row, width * 4, shape.begin() + at);
        std::copy_n(data.begin() + row, width * 4, data.begin() + at);
        at += std::size_t(width) * 4;
      }

      shape.resize(at);
      data.resize(at);
    }

    patch.maps.keepBand(from, to, shape);
    nowOf(patch.maps, coverFor(patch), from, to, now, cut);
  }
  else if (rect)
  {
    // Only its data: that alone goes up, and no blades are grown again
    // (the shape read with it isn't sent).
    patch.maps.pixels(from, to, shape, data);
    shape.clear();
    regrow.clear();
  }

  // The tiles growing (or just changed) as they are now, but those just sent.
  std::vector<GrassMapsTileImage>& tiles = m_scratchTiles;
  const glm::ivec2 across = patch.maps.tiles();
  tiles.clear();

  for (const int tile : tilesNow)
  {
    const glm::ivec2 low =
        glm::ivec2(tile % across.x, tile / across.x) * kGrassMapTile;
    const glm::ivec2 high = glm::min(low + kGrassMapTile, size);

    if (!now.empty() && glm::all(glm::greaterThanEqual(low, from)) &&
        glm::all(glm::lessThanEqual(high, to)))
      continue;

    // Each tile's images in buffers kept from frame to frame.
    const std::size_t at = tiles.size();

    if (at == m_scratchTileNow.size())
    {
      m_scratchTileNow.emplace_back();
      m_scratchTileCut.emplace_back();
    }

    nowOf(patch.maps,
          coverFor(patch),
          low,
          high,
          m_scratchTileNow[at],
          m_scratchTileCut[at]);
    tiles.push_back({low, high, m_scratchTileNow[at], m_scratchTileCut[at]});
  }

  GrassMapsImage image{patch.maps.grid(),
                       rect ? from : glm::ivec2(0),
                       rect ? to : glm::ivec2(0),
                       shape,
                       data,
                       std::span<const glm::ivec4>(regrow)};
  image.now = now;
  image.cut = cut;
  image.tiles = tiles;
  image.activeChanged = activeChanged;
  image.activeTiles = across;
  image.active = patch.maps.activeTiles();
  {
    SFS_PROFILE_SCOPE("grass/maps send");
    m_renderer.updateGrassMaps(patch.gpu, image);
  }
  patch.uploadedGrid = patch.maps.grid();
  patch.sendMaps = false;
  patch.ready = {};
}

void GrassModule::uploadTrample(Patch& patch)
{
  if (!patch.gpu.valid())
    return;

  // All of it for a new map; else just what changed.
  if (patch.trample.size() != patch.uploadedTrample)
    patch.trample.markAllChanged();

  const auto [from, to] = patch.trample.takeChanged();

  if (to.x <= from.x || to.y <= from.y)
    return;

  patch.trample.pixels(from, to, m_scratchPixels);
  m_renderer.updateGrassTrample(patch.gpu,
                                GrassTrampleImage{patch.trample.min(),
                                                  patch.trample.max(),
                                                  patch.trample.size(),
                                                  m_scratchPixels,
                                                  from,
                                                  to});
  patch.uploadedTrample = patch.trample.size();
}

void GrassModule::uploadVigour(Patch& patch)
{
  if (!patch.gpu.valid() || (patch.vigourSent == patch.vigourField.get() &&
                             patch.vigourGpu == patch.gpu.id))
    return;

  GrassVigourImage image;

  if (patch.vigourField && !patch.vigourField->empty())
    image = {patch.vigourField->min,
             patch.vigourField->max,
             patch.vigourField->size,
             patch.vigourField->values};

  m_renderer.updateGrassVigour(patch.gpu, image);
  patch.vigourSent = patch.vigourField.get();
  patch.vigourGpu = patch.gpu.id;
}

void GrassModule::useWindow(Patch& patch, Window window)
{
  patch.windowCenter = window.center;
  patch.windowHalf = window.half;

  // Off the mesh altogether: no grass, till the camera's back over it.
  if (window.ground.empty())
  {
    m_renderer.destroyGrass(patch.gpu);
    patch.gpu = {};
    patch.ground = GrassGround();
    return;
  }

  if (patch.gpu.valid())
    m_renderer.updateGrassGround(patch.gpu, window.ground);
  else
    patch.gpu = m_renderer.createGrass(window.ground);

  patch.ground = std::move(window.ground);
  patch.trample = std::move(window.trample);
  patch.trampleHeight = window.trampleHeight;
  patch.maps = std::move(window.maps);
  patch.sendMaps = true;
  patch.cover = std::move(window.cover);
  patch.coverGrid = patch.cover.empty() ? GrassGrid() : patch.maps.grid();
  patch.ready = std::move(window.images);
  patch.coverMadeMaps = true;
  patch.trample.markAllChanged();
  uploadTrample(patch);
}

void GrassModule::windowAround(Patch& patch, const GrassComponent& grass)
{
  // One built in the background, ready: in place of the last. If its build
  // failed (logged), the last stays and it's built again below.
  if (patch.nextWindow.ready())
  {
    const bool failed = patch.nextWindow.failed();
    Window window = patch.nextWindow.take();

    if (!failed)
      useWindow(patch, std::move(window));
  }

  const float scale = sidewaysScale(patch.model);
  const float half = windowReach(grass.drawDistance) / scale;
  const float slack = windowSlack(grass.drawDistance) / scale;
  // Around the camera (the mesh's middle until there is one).
  const glm::vec2 camera = m_camera
                               ? glm::vec2(ownPoint(patch, *m_camera))
                               : (patch.source->min + patch.source->max) * 0.5f;
  const glm::vec2 off = glm::abs(camera - patch.windowCenter);
  const bool first = patch.windowHalf <= 0.0f;
  const bool moved = first || std::max(off.x, off.y) > slack ||
                     std::abs(half - patch.windowHalf) > 0.05f * half ||
                     patch.windowStale;

  if (!moved || patch.nextWindow.valid())
    return;

  patch.windowStale = false;
  const float trampleHeight = tallest(grass);

  // The first at once (there's nothing to show till then); after it, in the
  // background, the last one showing meanwhile.
  if (first)
  {
    useWindow(patch,
              buildWindow(*patch.source,
                          patch.model,
                          camera,
                          half,
                          trampleHeight,
                          patch.painted.get(),
                          patch.painter,
                          patch.terrain.get(),
                          m_clock));
    return;
  }

  const facility::Jobs jobs = facility::Jobs::in(m_registry, &typeid(*this));
  patch.nextWindow = jobs.submit(
      [source = patch.source,
       model = patch.model,
       camera,
       half,
       trampleHeight,
       painted = patch.painted,
       painter = patch.painter,
       terrain = patch.terrain,
       clock = m_clock]
      {
        return buildWindow(*source,
                           model,
                           camera,
                           half,
                           trampleHeight,
                           painted.get(),
                           painter,
                           terrain.get(),
                           clock);
      });
}

float GrassModule::windowSlack(float drawDistance)
{
  return std::max(0.15f * drawDistance, 8.0f);
}

void GrassModule::workOutCover(Patch& patch)
{
  patch.coverGrid = patch.maps.grid();
  patch.cover = coverOf(patch.ground, patch.coverGrid, *patch.terrain);
}

} // namespace sfs
