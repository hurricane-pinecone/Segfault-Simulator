#include "engine/runtime/rendering/modules/deformationModule.h"

#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/modules/puddleModule.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/modules/renderModuleHost.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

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

constexpr int TILE = DeformationMap::TILE;
// The patch moves in steps of its coarsest ring's spacing, so every ring's
// vertices stay on their own grid over the world (nothing swims).
constexpr float PATCH_STEP = DeformationModule::PATCH_SPACING *
                             (1 << (DeformationModule::PATCH_RINGS - 1));

} // namespace

DeformationModule::DeformationModule(IRenderer& renderer) : m_renderer(renderer)
{
}

DeformationModule::~DeformationModule() = default;

void DeformationModule::update(double deltaTime)
{
  for (auto& [key, drawn] : m_drawn)
    drawn.sincePuddles += deltaTime;
}

void DeformationModule::computeCommands(const RenderContext& context)
{
  flush();

  if (!m_registry || !context.meshes)
    return;

  m_meshes = context.meshes;

  for (auto& [key, drawn] : m_drawn)
    drawn.seen = false;

  PuddleModule* puddles = m_host ? m_host->module<PuddleModule>() : nullptr;

  for (auto [entity, surface, renderer] :
       m_registry->query<DeformableSurfaceComponent, MeshRendererComponent>())
  {
    if (!surface.deformable)
      continue;

    // Its material as drawn now (a style's variant, say).
    const std::optional<DrawnTerrain> terrain =
        drawnTerrain(*m_meshes, renderer);

    if (!terrain || !terrain->look->terrain->deformable)
      continue;

    Drawn& drawn = m_drawn[entity.getKey()];
    drawn.entity = entity;
    drawn.seen = true;
    {
      SFS_PROFILE_SCOPE("deformation/draw");
      draw(context, terrain->material, *terrain->look, surface, drawn);
    }

    if (drawn.reshaped && puddles && drawn.sincePuddles >= PUDDLE_INTERVAL)
    {
      puddles->reshaped(drawn.entity);
      drawn.reshaped = false;
      drawn.sincePuddles = 0.0;
    }
  }

  // Not deformable now (or gone): drawn plain again.
  for (auto it = m_drawn.begin(); it != m_drawn.end();)
  {
    Drawn& drawn = it->second;

    if (drawn.seen)
    {
      ++it;
      continue;
    }

    if (drawn.material.valid())
      m_renderer.setTerrainDeformation(drawn.material, {});

    it = m_drawn.erase(it);
  }
}

void DeformationModule::init(const ModuleInit& m)
{
  m_registry = m.registry;
  m_noPatch = debugFeatures::flag("SFS_DEFORMATION_NO_PATCH");

  if (m_noPatch)
    LOG_INFO("Drawing deformed ground without its patch, by parallax only "
             "(SFS_DEFORMATION_NO_PATCH)");
}

void DeformationModule::setHost(RenderModuleHost<RenderContext>& host)
{
  m_host = &host;
}

uint32_t DeformationModule::addPatchRing(MeshData& mesh, int ring)
{
  // Each twice the last's spacing and size; the first a full square. A vertex
  // on a ring's outer edge between two of the next ring's is put halfway
  // between them (its uv says which way), so they meet without cracks. The
  // normal's length is the spacing the map is smoothed over for the vertex
  // (its ring's, or on its outer edge the next's, as that ring's vertices
  // there are), so finer detail than its triangles doesn't alias into
  // spikes.
  constexpr int N = PATCH_CELLS;
  const float spacing = PATCH_SPACING * static_cast<float>(1 << ring);
  const bool last = ring == PATCH_RINGS - 1;
  const uint32_t first = static_cast<uint32_t>(mesh.vertices.size());

  for (int j = -N; j <= N; ++j)
    for (int i = -N; i <= N; ++i)
    {
      glm::vec2 stitch(0.0f);

      if (!last && (std::abs(j) == N) && (i & 1))
        stitch = {spacing, 0.0f};
      else if (!last && (std::abs(i) == N) && (j & 1))
        stitch = {0.0f, spacing};

      const bool edge = std::abs(i) == N || std::abs(j) == N;
      patchVertex(mesh,
                  glm::vec2(i, j) * spacing,
                  stitch,
                  false,
                  edge && !last ? 2.0f * spacing : spacing);
    }

  for (int j = -N; j < N; ++j)
    for (int i = -N; i < N; ++i)
    {
      // Inside the ring before it: that one's.
      if (ring > 0 && i >= -N / 2 && i < N / 2 && j >= -N / 2 && j < N / 2)
        continue;

      mesh.indices.insert(mesh.indices.end(),
                          {ringVertex(first, i, j),
                           ringVertex(first, i + 1, j),
                           ringVertex(first, i + 1, j + 1),
                           ringVertex(first, i, j),
                           ringVertex(first, i + 1, j + 1),
                           ringVertex(first, i, j + 1)});
    }

  return first;
}

void DeformationModule::addPatchSkirt(MeshData& mesh,
                                      uint32_t first,
                                      float spacing)
{
  // Hung under the last ring's edge (a downward normal) against any gap to
  // the ground's own mesh, both ways round (seen from either side).
  constexpr int N = PATCH_CELLS;
  std::vector<glm::ivec2> edge;

  for (int i = -N; i < N; ++i)
    edge.push_back({i, -N});

  for (int j = -N; j < N; ++j)
    edge.push_back({N, j});

  for (int i = N; i > -N; --i)
    edge.push_back({i, N});

  for (int j = N; j > -N; --j)
    edge.push_back({-N, j});

  std::vector<uint32_t> hung;

  for (const glm::ivec2 e : edge)
    hung.push_back(patchVertex(
        mesh, glm::vec2(e) * spacing, glm::vec2(0.0f), true, spacing));

  for (std::size_t k = 0; k < edge.size(); ++k)
  {
    const std::size_t next = (k + 1) % edge.size();
    const uint32_t a = ringVertex(first, edge[k].x, edge[k].y);
    const uint32_t b = ringVertex(first, edge[next].x, edge[next].y);
    const uint32_t c = hung[next];
    const uint32_t d = hung[k];
    mesh.indices.insert(
        mesh.indices.end(), {a, d, c, a, c, b, a, b, c, a, c, d});
  }
}

void DeformationModule::buildPatchMesh()
{
  // Rings around its middle, the last with a skirt.
  MeshData mesh;

  for (int ring = 0; ring < PATCH_RINGS; ++ring)
  {
    const uint32_t first = addPatchRing(mesh, ring);

    if (ring == PATCH_RINGS - 1)
      addPatchSkirt(mesh, first, PATCH_SPACING * static_cast<float>(1 << ring));
  }

  m_patchMesh = m_meshes->add(mesh);
}

void DeformationModule::draw(const RenderContext& context,
                             MaterialHandle material,
                             const MeshMaterial& look,
                             DeformableSurfaceComponent& surface,
                             Drawn& drawn)
{
  handOver(material, drawn);

  // What's changed since last frame (to upload, and for the puddles). Not
  // drawn, the window's sent afresh once it is.
  surface.map.takeChanged(m_changed);

  if (!m_changed.empty())
    drawn.reshaped = true;

  // Its surface laid again (its mesh changed or moved): so is the ground
  // under the patch.
  if (drawn.laidFrom != surface.surface)
  {
    drawn.laidFrom = surface.surface;
    drawn.ground.reset();
  }

  if (!surface.surface || surface.surface->empty() || !context.camera)
  {
    drawn.windowed = false;
    return;
  }

  // Where the patch goes, and the window around it.
  const glm::vec2 patchCenter =
      patchCenterFor(*context.camera, *surface.surface);
  const glm::ivec2 from = windowFrom(surface.map, patchCenter);

  // Nothing pressed in near it: the ground's drawn as it is (and costs
  // nothing more).
  if (!surface.map.anyTileIn(from / TILE, glm::ivec2(WINDOW_TEXELS / TILE)))
  {
    if (!drawn.sent.empty())
      m_renderer.setTerrainDeformation(material, {});

    drawn.sent = {};
    drawn.windowed = false;
    return;
  }

  if (!readyPatchMaterial(look, drawn))
  {
    drawn.windowed = false;
    return;
  }

  layGroundUnder(*surface.surface, patchCenter, drawn);
  drawn.patchCenter = patchCenter;
  sendDeformation(material, surface.map, from, patchCenter, drawn);
  uploadWindow(surface.map, from, drawn);
  drawn.windowed = true;
  drawn.windowFrom = from;

  if (!m_noPatch)
    drawPatch(context, surface, patchCenter, drawn);
}

void DeformationModule::drawPatch(const RenderContext& context,
                                  const DeformableSurfaceComponent& surface,
                                  glm::vec2 patchCenter,
                                  const Drawn& drawn)
{
  // Displaced on the GPU (its z here only for culling).
  if (!m_patchMesh.valid())
    buildPatchMesh();

  if (!m_patchMesh.valid())
    return;

  const std::optional<GroundSurface::Point> middle =
      surface.surface->at(patchCenter);
  MeshInstance instance;
  instance.model = glm::translate(
      glm::mat4(1.0f),
      glm::vec3(patchCenter, middle ? middle->height : surface.model[3].z));
  MeshDrawCommand command;
  command.mesh = m_patchMesh;
  command.materials = {drawn.patch};
  command.instances = {instance};

  if (context.shadowsEnabled)
    command.shadowInstances = {instance};

  if (context.feedOn)
    command.feedInstances = {instance};

  m_commands.push_back(std::move(command));
}

void DeformationModule::handOver(MaterialHandle material, Drawn& drawn)
{
  if (drawn.material == material)
    return;

  // Drawn with another material now (a style's variant): its deformation
  // goes over to it.
  if (drawn.material.valid())
    m_renderer.setTerrainDeformation(drawn.material, {});

  drawn.material = material;
  drawn.windowed = false;
  drawn.sent = {};
}

void DeformationModule::layGroundUnder(const GroundSurface& ground,
                                       glm::vec2 patchCenter,
                                       Drawn& drawn)
{
  // Laid again once the patch has moved a good way.
  const float groundHalf = 0.5f * GROUND_TEXELS * GROUND_TEXEL;

  const bool movedAway =
      !drawn.ground ||
      glm::length(patchCenter - (drawn.groundOrigin + groundHalf)) >
          0.25f * groundHalf;

  if (!movedAway)
    return;

  drawn.groundOrigin =
      glm::floor((patchCenter - groundHalf) / GROUND_TEXEL) * GROUND_TEXEL;
  drawn.ground = std::make_shared<const std::vector<glm::vec4>>(ground.raster(
      drawn.groundOrigin, GROUND_TEXEL, glm::ivec2(GROUND_TEXELS)));
}

glm::vec2 DeformationModule::patchCenterFor(const Camera& camera,
                                            const GroundSurface& ground)
{
  // Where the view meets the ground under the camera, in steps of PATCH_STEP.
  const std::optional<GroundSurface::Point> under =
      ground.at(glm::vec2(camera.position()));
  const glm::vec2 center = viewOnGround(camera, under ? under->height : 0.0f);
  return glm::round(center / PATCH_STEP) * PATCH_STEP;
}

uint32_t DeformationModule::patchVertex(MeshData& mesh,
                                        glm::vec2 at,
                                        glm::vec2 stitch,
                                        bool skirt,
                                        float smoothing)
{
  MeshVertex v;
  v.position = glm::vec3(at, 0.0f);
  v.normal = glm::vec3(0.0f, 0.0f, skirt ? -smoothing : smoothing);
  v.uv = stitch;
  mesh.vertices.push_back(v);
  return static_cast<uint32_t>(mesh.vertices.size() - 1);
}

bool DeformationModule::readyPatchMaterial(const MeshMaterial& look,
                                           Drawn& drawn)
{
  // A copy of the terrain's, as drawn.
  if (!drawn.patchMadeFrom || !(*drawn.patchMadeFrom == look))
  {
    MeshMaterial copy = look;
    copy.variants.clear();
    drawn.patch = m_meshes->setMaterial(
        "deformation:patch:" + std::to_string(drawn.entity.getKey()), copy);
    drawn.patchMadeFrom = std::make_shared<const MeshMaterial>(look);
  }

  return drawn.patch.valid();
}

uint32_t DeformationModule::ringVertex(uint32_t first, int i, int j)
{
  constexpr int N = PATCH_CELLS;
  return first + uint32_t((j + N) * (2 * N + 1) + (i + N));
}

void DeformationModule::sendDeformation(MaterialHandle material,
                                        const DeformationMap& map,
                                        glm::ivec2 from,
                                        glm::vec2 patchCenter,
                                        Drawn& drawn)
{
  TerrainDeformation deformation;
  deformation.patch = drawn.patch;
  deformation.texel = map.texel();
  deformation.size = WINDOW_TEXELS;
  deformation.from = from;
  deformation.ground = drawn.ground;
  deformation.groundOrigin = drawn.groundOrigin;
  deformation.groundTexel = GROUND_TEXEL;
  deformation.groundSize = glm::ivec2(GROUND_TEXELS);
  deformation.patchCenter = patchCenter;
  // Without the patch nothing's cut out of the ground for it: parallax
  // shows the window all over.
  deformation.patchHalf = m_noPatch ? 0.0f : PATCH_HALF;
  deformation.patchBand = PATCH_BAND;
  deformation.deepest = map.deepest();

  if (deformation != drawn.sent)
    m_renderer.setTerrainDeformation(material, deformation);

  drawn.sent = deformation;
}

void DeformationModule::upload(const DeformationMap& map,
                               const Drawn& drawn,
                               glm::ivec2 tile)
{
  m_halves.resize(std::size_t(TILE) * TILE);
  map.halves(tile, m_halves);
  m_renderer.writeTerrainDeformation(drawn.material, tile * TILE, m_halves);
}

void DeformationModule::uploadWindow(const DeformationMap& map,
                                     glm::ivec2 from,
                                     const Drawn& drawn)
{
  // The tiles come into the window (all of them, the first time), and those
  // changed in it (m_changed).
  const int windowTiles = WINDOW_TEXELS / TILE;
  const glm::ivec2 firstTile = from / TILE;
  const glm::ivec2 oldFirst = drawn.windowFrom / TILE;
  const auto inWindow = [&](glm::ivec2 tile)
  {
    const glm::ivec2 at = tile - firstTile;
    return at.x >= 0 && at.y >= 0 && at.x < windowTiles && at.y < windowTiles;
  };
  const auto wasIn = [&](glm::ivec2 tile)
  {
    const glm::ivec2 at = tile - oldFirst;
    return drawn.windowed && at.x >= 0 && at.y >= 0 && at.x < windowTiles &&
           at.y < windowTiles;
  };

  if (!drawn.windowed || from != drawn.windowFrom)
    for (int y = 0; y < windowTiles; ++y)
      for (int x = 0; x < windowTiles; ++x)
        if (!wasIn(firstTile + glm::ivec2(x, y)))
          upload(map, drawn, firstTile + glm::ivec2(x, y));

  for (const glm::ivec2 tile : m_changed)
    if (inWindow(tile) && wasIn(tile))
      upload(map, drawn, tile);
}

glm::vec2 DeformationModule::viewOnGround(const Camera& camera, float ground)
{
  // Where the view meets the ground, at most REACH out: what's looked at,
  // in detail, and the ground between it and the camera.
  const glm::vec3 eye = camera.position();
  const glm::vec3 view = camera.viewDirection();
  const glm::vec2 flat(view);
  const float across = glm::length(flat);

  if (across < 1e-4f)
    return glm::vec2(eye);

  float out = REACH;

  if (view.z < -1e-4f)
    out = std::min(out, std::max(eye.z - ground, 0.0f) / -view.z * across);

  return glm::vec2(eye) + flat / across * out;
}

glm::ivec2 DeformationModule::windowFrom(const DeformationMap& map,
                                         glm::vec2 patchCenter)
{
  // WINDOW_TEXELS square, whole tiles, round the patch.
  const int windowTiles = WINDOW_TEXELS / TILE;
  return (DeformationMap::tileOf(map.texelOf(patchCenter)) - windowTiles / 2) *
         TILE;
}

} // namespace sfs
