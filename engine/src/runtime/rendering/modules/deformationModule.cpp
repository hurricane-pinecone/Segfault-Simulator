#include "engine/runtime/rendering/modules/deformationModule.h"

#include "engine/core/components/groundComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ground/groundMark.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/groundSurface.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/rendering/terrainDeformation.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/facilities/jobs.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/markGatherer.h"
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

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

namespace sfs
{

namespace
{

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
  findSurfaces();
  gather();
  PuddleModule* puddles = m_host ? m_host->module<PuddleModule>() : nullptr;

  for (auto& [key, drawn] : m_drawn)
  {
    if (!drawn.seen)
      continue;

    SFS_PROFILE_SCOPE("deformation/draw");
    finish(drawn);
    submit(context, drawn);
    draw(context, *m_looks[key], drawn);

    if (drawn.reshaped && puddles && drawn.sincePuddles >= PUDDLE_INTERVAL)
    {
      puddles->reshaped(drawn.entity);
      drawn.reshaped = false;
      drawn.sincePuddles = 0.0;
    }
  }

  // Not drawn deformable now: plain again, its marks kept as long as it is.
  for (auto it = m_drawn.begin(); it != m_drawn.end();)
  {
    Drawn& drawn = it->second;

    if (!drawn.seen)
      handOver({}, drawn);

    it = drawn.seen || drawn.entity.isValid() ? std::next(it)
                                              : m_drawn.erase(it);
  }
}

void DeformationModule::init(const ModuleInit& m)
{
  m_assets = m.assetStore;
  m_registry = m.registry;
  m_noPress = debugFeatures::flag("SFS_DEFORMATION_NO_PRESS");
  m_noPatch = debugFeatures::flag("SFS_DEFORMATION_NO_PATCH");

  if (m_noPress)
    LOG_INFO("Deformers press nothing (SFS_DEFORMATION_NO_PRESS)");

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
                             const MeshMaterial& look,
                             Drawn& drawn)
{
  // Nothing marked in reach: the ground's drawn as it is (and costs nothing
  // more).
  if (drawn.fresh || !drawn.shown.marked || !context.camera ||
      !readyPatchMaterial(look, drawn))
    return;

  // Its patch only where there are marks near enough to need it, and the
  // camera's near enough to see its shape; without it nothing's cut out of the
  // ground: parallax shows them all over.
  const glm::vec2 patchCenter = patchCenterFor(*context.camera, *drawn.surface);
  const float patchShown =
      drawn.shown.near && !m_noPatch
          ? patchShownFrom(context, *drawn.surface, patchCenter)
          : 0.0f;
  const bool patched = patchShown > 0.0f;

  if (patched)
    layGroundUnder(*drawn.surface, patchCenter, drawn);

  TerrainDeformation deformation;
  deformation.patch = drawn.patch;
  deformation.texel = GroundMarks::texelOf(0);
  deformation.size = GroundMarks::WINDOW;
  deformation.windows = drawn.shown.windows;
  deformation.ground = drawn.ground;
  deformation.groundOrigin = drawn.groundOrigin;
  deformation.groundTexel = GROUND_TEXEL;
  deformation.groundSize =
      drawn.ground ? glm::ivec2(GROUND_TEXELS) : glm::ivec2(1);
  deformation.patchCenter = patched ? patchCenter : glm::vec2(0.0f);
  deformation.patchHalf = patched ? PATCH_HALF : 0.0f;
  deformation.patchBand = PATCH_BAND;
  deformation.patchShown = patchShown;
  deformation.deepest = drawn.shown.deepest;

  if (deformation != drawn.sent)
    m_renderer.setTerrainDeformation(drawn.material, deformation);

  drawn.sent = std::move(deformation);

  if (patched)
    drawPatch(context, patchCenter, drawn);
}

void DeformationModule::drawPatch(const RenderContext& context,
                                  glm::vec2 patchCenter,
                                  const Drawn& drawn)
{
  // Displaced on the GPU (its z here only for culling).
  if (!m_patchMesh.valid())
    buildPatchMesh();

  if (!m_patchMesh.valid())
    return;

  const std::optional<GroundSurface::Point> middle =
      drawn.surface->at(patchCenter);
  MeshInstance instance;
  instance.model = glm::translate(
      glm::mat4(1.0f),
      glm::vec3(patchCenter, middle ? middle->height : drawn.model[3].z));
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

void DeformationModule::findSurfaces()
{
  m_looks.clear();

  for (auto& [key, drawn] : m_drawn)
    drawn.seen = false;

  for (auto [entity, renderer] :
       m_registry->query<With<TransformComponent>, MeshRendererComponent>())
  {
    // Its material as drawn now (a style's variant, say).
    const std::optional<DrawnTerrain> terrain =
        drawnTerrain(*m_meshes, renderer);

    if (!terrain || !terrain->look->terrain->deformable)
      continue;

    const Aabb* bounds = m_meshes->bounds(renderer.mesh);

    if (m_meshes->isMissing(renderer.mesh) || !bounds || bounds->empty())
      continue;

    const uint64_t key = entity.getKey();
    Drawn& drawn = m_drawn[key];
    drawn.entity = entity;
    drawn.seen = true;
    m_looks[key] = terrain->look;
    handOver(terrain->material, drawn);
    const glm::mat4 model = hierarchy::worldMatrix(entity);

    if (drawn.surface && drawn.mesh == renderer.mesh.id && drawn.model == model)
      continue;

    drawn.surface = std::make_shared<const GroundSurface>(
        m_meshes->positions(renderer.mesh),
        m_meshes->indices(renderer.mesh),
        m_meshes->uvs(renderer.mesh),
        model);
    drawn.mesh = renderer.mesh.id;
    drawn.model = model;
    drawn.ground.reset();
  }
}

void DeformationModule::finish(Drawn& drawn)
{
  if (!drawn.job.ready())
    return;

  GroundMarks::Shown shown = drawn.job.take();
  drawn.reshaped = drawn.reshaped || shown.changed;
  drawn.any = true;

  // Given to another material since it was asked for: what it sends isn't all
  // the new windows are missing.
  const bool stale = drawn.fresh;
  drawn.shown = std::move(shown);

  if (stale)
    return;

  if (!drawn.shown.marked)
  {
    // None in reach: the windows go, and start again flat.
    if (!drawn.sent.empty())
      m_renderer.setTerrainDeformation(drawn.material, {});

    drawn.sent = {};
    drawn.fresh = true;
    return;
  }

  // The windows made, for their blocks.
  if (drawn.sent.empty())
  {
    drawn.sent.size = GroundMarks::WINDOW;
    drawn.sent.windows = drawn.shown.windows;
    m_renderer.setTerrainDeformation(drawn.material, drawn.sent);
  }

  constexpr std::size_t TEXELS =
      std::size_t(GroundMarks::BLOCK) * GroundMarks::BLOCK;
  const std::span<const uint16_t> halves(drawn.shown.halves);

  for (std::size_t i = 0; i < drawn.shown.blocks.size(); ++i)
    m_renderer.writeTerrainDeformation(drawn.material,
                                       drawn.shown.blocks[i].level,
                                       drawn.shown.blocks[i].from,
                                       halves.subspan(i * TEXELS, TEXELS));

  drawn.shown.blocks = {};
  drawn.shown.halves = {};
}

void DeformationModule::gather()
{
  // What's been asked of the marks, before what's pressed in after it.
  for (auto [entity, ground] : m_registry->query<GroundComponent>())
  {
    if (ground.marks.empty())
      continue;

    if (const auto it = m_drawn.find(entity.getKey()); it != m_drawn.end())
      for (GroundMark& mark : ground.marks)
        std::visit([&](auto& asked)
                   { it->second.steps.emplace_back(std::move(asked)); },
                   mark);

    ground.marks.clear();
  }

  if (m_noPress)
    return;

  m_grounds.clear();

  for (auto& [key, drawn] : m_drawn)
    if (drawn.seen && !drawn.surface->empty())
      m_grounds.push_back(
          {.cells = drawn.entity.getComponent<const GroundComponent>(),
           .entity = drawn.entity,
           .steps = &drawn.steps,
           .surface = drawn.surface.get(),
           .taken = drawn.taken});

  m_gatherer.gather(*m_registry,
                    *m_meshes,
                    m_assets,
                    m_grounds,
                    facility::Time::in(m_registry).gameTime());
}

void DeformationModule::handOver(MaterialHandle material, Drawn& drawn)
{
  if (drawn.material == material)
    return;

  // Drawn with another material now (a style's variant): its deformation
  // goes over to it.
  if (drawn.material.valid() && !drawn.sent.empty())
    m_renderer.setTerrainDeformation(drawn.material, {});

  drawn.material = material;
  drawn.sent = {};
  drawn.fresh = true;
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

float DeformationModule::patchShownFrom(const RenderContext& context,
                                        const GroundSurface& ground,
                                        glm::vec2 patchCenter)
{
  // How many pixels across its finest triangles are, where it's centred.
  const Camera& camera = *context.camera;
  const glm::vec2 viewport(glm::max(context.viewportSize, glm::ivec2(1)));
  const std::optional<GroundSurface::Point> under = ground.at(patchCenter);
  const float away = glm::distance(
      camera.position(), glm::vec3(patchCenter, under ? under->height : 0.0f));
  const float scale =
      std::abs(camera.projectionMatrix(viewport.x / viewport.y)[1][1]);
  const float depth = camera.projection == Camera::Projection::Perspective
                          ? glm::max(away, 1e-3f)
                          : 1.0f;
  const float pixels = PATCH_SPACING * scale * 0.5f * viewport.y / depth;
  return glm::smoothstep(PATCH_LEAST_PIXELS, PATCH_FULL_PIXELS, pixels);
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

void DeformationModule::submit(const RenderContext& context, Drawn& drawn)
{
  if (drawn.job.valid() || !context.camera || drawn.surface->empty())
    return;

  const GroundMarks::Windows windows = GroundMarks::windowsRound(
      patchCenterFor(*context.camera, *drawn.surface));

  // Marks to make or weather, or some to show where the view's gone to.
  const bool showing =
      drawn.any && drawn.marks && !drawn.shown.bare &&
      (windows != drawn.shown.windows || (drawn.fresh && drawn.shown.marked));

  if (drawn.steps.empty() && !drawn.shown.more && !showing)
    return;

  if (!drawn.marks)
    drawn.marks = std::make_shared<GroundMarks>();

  const GroundComponent* ground =
      drawn.entity.getComponent<const GroundComponent>();
  GroundMarks::Work work{.fresh = drawn.fresh,
                         .mostImprints = ground ? ground->mostImprints : 0,
                         .steps = std::move(drawn.steps),
                         .surface = drawn.surface,
                         .windows = windows};
  drawn.steps = {};
  drawn.fresh = false;
  ++drawn.taken;
  drawn.job = facility::Jobs::in(m_registry, &typeid(*this))
                  .submit([marks = drawn.marks, work = std::move(work)]
                          { return marks->work(work); });
}

glm::vec2 DeformationModule::viewOnGround(const Camera& camera, float ground)
{
  // Where the view meets the ground, at most REACH and the camera's height
  // out: what's looked at, in detail, and the ground between it and the
  // camera.
  const glm::vec3 eye = camera.position();
  const glm::vec3 view = camera.viewDirection();
  const glm::vec2 flat(view);
  const float across = glm::length(flat);

  if (across < 1e-4f)
    return glm::vec2(eye);

  const float height = glm::max(eye.z - ground, 0.0f);
  float out = REACH + height;

  if (view.z < -1e-4f)
    out = glm::min(out, height / -view.z * across);

  return glm::vec2(eye) + flat / across * out;
}

} // namespace sfs
