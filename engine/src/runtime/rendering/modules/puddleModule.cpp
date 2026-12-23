#include "engine/runtime/rendering/modules/puddleModule.h"

#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/groundComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMaterial.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/puddles.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace sfs
{

PuddleModule::PuddleModule(IRenderer& renderer) : m_renderer(renderer) {}

PuddleModule::~PuddleModule()
{
  // Let any ground being laid finish before its terrains' state goes (the pool
  // waits for it).
  m_worker.reset();
}

void PuddleModule::update(double deltaTime)
{
  for (auto& [key, puddled] : m_puddled)
    puddled.sinceFill += deltaTime;
}

void PuddleModule::emit(const RenderContext& context,
                        std::vector<AnyRenderCommand>& /*out*/)
{
  if (!m_registry || !context.meshes)
    return;

  m_meshes = context.meshes;

  if (context.camera)
  {
    m_eye = context.camera->position();
    m_view = context.camera->viewDirection();
  }

  for (auto& [key, puddled] : m_puddled)
    puddled.seen = false;

  for (auto [entity, renderer] :
       m_registry->query<With<TransformComponent>, MeshRendererComponent>())
  {
    const std::optional<DrawnTerrain> drawn = drawnTerrain(*m_meshes, renderer);

    if (!drawn || !drawn->look->terrain->puddles)
      continue;

    const MaterialHandle material = drawn->material;

    const uint64_t key = entity.getKey();
    Puddled& puddled = m_puddled[key];
    puddled.seen = true;

    // Drawn with another material now (a style's variant): its puddles go
    // over to it.
    if (puddled.material != material)
    {
      if (puddled.material.valid())
        m_renderer.setTerrainPuddles(puddled.material, {});

      puddled.material = material;

      if (!puddled.sent.empty())
        m_renderer.setTerrainPuddles(material, puddled.sent);
    }

    if (!puddled.terrain ||
        !samePuddles(*puddled.terrain, *drawn->look->terrain))
      puddled.stale = true;

    puddled.terrain = drawn->look->terrain;
    refresh(entity, renderer.mesh, puddled);
    readFill(entity, puddled);
  }

  // Terrains gone, or without puddles now.
  for (auto it = m_puddled.begin(); it != m_puddled.end();)
    if (!it->second.seen)
    {
      if (it->second.material.valid())
        m_renderer.setTerrainPuddles(it->second.material, {});

      if (it->second.next.valid())
        it->second.next.wait();

      it = m_puddled.erase(it);
    }
    else
      ++it;
}

void PuddleModule::init(const ModuleInit& m) { m_registry = m.registry; }

void PuddleModule::finishBakes()
{
  for (auto& [key, puddled] : m_puddled)
    if (puddled.next.valid())
      use(puddled, puddled.next.get());
}

const TerrainPuddles* PuddleModule::puddles(const Entity& ground) const
{
  const auto it = m_puddled.find(ground.getKey());
  return it != m_puddled.end() && !it->second.sent.empty() ? &it->second.sent
                                                           : nullptr;
}

void PuddleModule::reshaped(const Entity& ground)
{
  if (const auto it = m_puddled.find(ground.getKey());
      it != m_puddled.end() && !it->second.sent.empty())
    send(it->second);
}

void PuddleModule::readFill(const Entity& entity, Puddled& puddled)
{
  const GroundComponent* component =
      entity.getComponent<const GroundComponent>();

  if (puddled.sent.empty() || puddled.sinceFill < FILL_INTERVAL || !component ||
      component->grid.empty())
    return;

  SFS_PROFILE_SCOPE("puddles/fill");
  puddled.sinceFill = 0.0;
  const GroundGrid& grid = component->grid;
  const glm::ivec2 size = grid.size();
  const glm::ivec2 tiles = grid.tiles();
  const bool anew =
      !puddled.fill ||
      glm::ivec2(puddled.fill->width, puddled.fill->height) != size ||
      puddled.sent.fillFrom != grid.origin();

  if (anew)
  {
    puddled.fill = std::make_shared<TextureData>();
    puddled.fill->width = static_cast<uint32_t>(size.x);
    puddled.fill->height = static_cast<uint32_t>(size.y);
    puddled.fill->linear = true;
    puddled.fill->rgba.assign(std::size_t(size.x) * size.y * 4, 255);
    puddled.fillRead.assign(std::size_t(tiles.x) * tiles.y, 0);
  }

  const GroundMaterial plain;
  std::vector<const GroundMaterial*> materials;
  materials.reserve(component->materials.size());

  for (std::size_t i = 0; i < component->materials.size(); ++i)
    materials.push_back(component->materials.get(i));

  bool changed = anew;

  for (int ty = 0; ty < tiles.y; ++ty)
    for (int tx = 0; tx < tiles.x; ++tx)
    {
      uint32_t& read = puddled.fillRead[std::size_t(ty) * tiles.x + tx];
      const uint32_t revision = grid.revision({tx, ty});

      if (!anew && read == revision)
        continue;

      read = revision;
      const glm::ivec2 from = glm::ivec2(tx, ty) * GroundGrid::TILE;
      const glm::ivec2 to = glm::min(from + GroundGrid::TILE, size);
      bool differs = false;

      for (int y = from.y; y < to.y; ++y)
        for (int x = from.x; x < to.x; ++x)
        {
          const std::size_t i = grid.indexOf({x, y});
          const std::size_t named = grid.materialAt(i);
          const GroundMaterial* material =
              named < materials.size() ? materials[named] : nullptr;
          const float rate =
              ground::ponding(material ? *material : plain, grid.stateAt(i));
          const auto red = static_cast<uint8_t>(std::lround(rate * 255.0f));
          differs = differs || puddled.fill->rgba[i * 4] != red;
          puddled.fill->rgba[i * 4] = red;
        }

      if (differs && !anew)
        m_renderer.updateTexture(puddled.fill, from, to);

      changed = changed || differs;
    }

  if (!changed)
    return;

  puddled.sent.fillRate = puddled.fill;
  puddled.sent.fillFrom = grid.origin();
  puddled.sent.fillSize = glm::vec2(size) * grid.cellSize();
  send(puddled);
}

void PuddleModule::refresh(const Entity& entity,
                           MeshHandle mesh,
                           Puddled& puddled)
{
  // Its ground laid in the background, ready: its puddles found with it.
  if (puddled.next.valid() && puddled.next.wait_for(std::chrono::seconds(0)) ==
                                  std::future_status::ready)
    use(puddled, puddled.next.get());

  const Aabb* bounds = m_meshes->bounds(mesh);

  if (m_meshes->isMissing(mesh) || !bounds || bounds->empty())
    return; // not loaded (yet)

  const glm::mat4 model = hierarchy::cachedWorldMatrix(entity);

  if (puddled.mesh != mesh.id || puddled.model != model || !puddled.surface)
  {
    puddled.surface =
        std::make_shared<const GroundSurface>(m_meshes->positions(mesh),
                                              m_meshes->indices(mesh),
                                              m_meshes->uvs(mesh),
                                              model);
    puddled.mesh = mesh.id;
    puddled.model = model;
    puddled.stale = true;
  }

  if (puddled.surface->empty() || puddled.next.valid())
    return;

  // Its window: ahead of the camera, moved once the camera's gone a good way.
  const glm::vec3 eye = m_eye ? *m_eye : glm::vec3(model[3]);
  const std::optional<GroundSurface::Point> under =
      puddled.surface->at(glm::vec2(eye));
  const glm::vec2 center =
      puddleWindowCenter(eye, m_view, under ? under->height : model[3].z);

  if (!puddled.stale && !puddled.sent.empty() &&
      !puddleWindowMoves(puddled.origin, center))
    return;

  puddled.stale = false;
  puddled.origin = puddleWindowOrigin(center);

  // Its terrain as it is now, the splat map copied (the editor paints it in
  // place as it's read).
  auto terrain = std::make_shared<TerrainMaterial>(*puddled.terrain);
  terrain->tint.reset();
  terrain->paint.reset(); // (changed in place by the game as it's read)

  if (terrain->splat)
    terrain->splat = std::make_shared<const TextureData>(*terrain->splat);

  if (!m_worker)
    m_worker = std::make_unique<WorkerPool>(1);

  using Ground = std::shared_ptr<const std::vector<glm::vec4>>;
  auto job = std::make_shared<std::packaged_task<Ground()>>(
      [surface = puddled.surface,
       terrain = std::shared_ptr<const TerrainMaterial>(std::move(terrain)),
       origin = puddled.origin]
      {
        return std::make_shared<const std::vector<glm::vec4>>(
            puddleGround(*surface, *terrain, origin));
      });
  puddled.next = job->get_future();
  m_worker->submit([job] { (*job)(); });
}

bool PuddleModule::samePuddles(const TerrainMaterial& a,
                               const TerrainMaterial& b)
{
  if (a.puddles != b.puddles || a.puddleDepth != b.puddleDepth ||
      a.microRelief != b.microRelief ||
      a.microReliefSize != b.microReliefSize || a.splat != b.splat ||
      a.layers.size() != b.layers.size())
    return false;

  for (std::size_t i = 0; i < a.layers.size(); ++i)
    if (a.layers[i].puddles != b.layers[i].puddles)
      return false;

  return true;
}

void PuddleModule::send(Puddled& puddled)
{
  ++puddled.sent.version;

  if (puddled.material.valid())
    m_renderer.setTerrainPuddles(puddled.material, puddled.sent);
}

void PuddleModule::use(Puddled& puddled,
                       std::shared_ptr<const std::vector<glm::vec4>> ground)
{
  const TerrainMaterial& terrain = *puddled.terrain;
  puddled.sent.origin = puddled.origin;
  puddled.sent.texel = kPuddleTexel;
  puddled.sent.size = kPuddleTexels;
  puddled.sent.ground = std::move(ground);
  puddled.sent.groundTexel = kPuddleGroundTexel;
  puddled.sent.groundSize = kPuddleGroundTexels;
  puddled.sent.depth = std::clamp(terrain.puddleDepth, 0.0f, kPuddleDepthRange);
  puddled.sent.microRelief = std::max(terrain.microRelief, 0.0f);
  // Dips no smaller than a few texels, so they're more than one.
  puddled.sent.microReliefSize =
      std::max(terrain.microReliefSize, 4.0f * kPuddleTexel);
  puddled.sent.radius = kPuddleRadius;
  send(puddled);
}

} // namespace sfs
