#include "engine/runtime/rendering/modules/puddleModule.h"

#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/puddles.h"
#include "engine/core/rendering/terrain.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <algorithm>
#include <chrono>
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

    // A fill rate set before its puddles were first found goes with them.
    if (const auto rate = m_fillRates.find(key);
        rate != m_fillRates.end() && puddled.sent.empty())
      puddled.sent.fillRate = rate->second.rate;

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
  }

  std::erase_if(m_fillRates,
                [&](const auto& entry)
                { return !m_registry->isValid(entry.second.ground); });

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

void PuddleModule::setFillRate(const Entity& ground,
                               std::shared_ptr<const TextureData> fillRate)
{
  const uint64_t key = ground.getKey();
  m_fillRates[key] = {ground, fillRate};

  if (const auto it = m_puddled.find(key); it != m_puddled.end() &&
                                           !it->second.sent.empty() &&
                                           it->second.sent.fillRate != fillRate)
  {
    it->second.sent.fillRate = std::move(fillRate);
    send(it->second);
  }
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
