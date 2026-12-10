#include "engine/runtime/rendering/modules/particleModule.h"

#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/particles/decal.h"
#include "engine/core/particles/particleEngine.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/core/types/blendMode.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/particles/colliderParticleCollision.h"
#include "engine/runtime/particles/terrainParticleCollision.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/modules/imageQuads.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"
#include "engine/runtime/rendering/space2D.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/geometric.hpp>

#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
constexpr const char* LIT_QUAD_NAME = "builtin:particleQuadLit";

// A lit particle's quad: its normals lean from facing the camera halfway up
// it, so it's shaded as matter in the air is, lit from above, whichever way
// it's seen from (with its instance's third axis as long as its others).
MeshHandle litQuad(MeshLibrary& meshes)
{
  if (const MeshHandle quad = meshes.resolve(LIT_QUAD_NAME); quad.valid())
    return quad;

  MeshData quad = meshes::plane(glm::vec2(1.0f));

  for (MeshVertex& vertex : quad.vertices)
    vertex.normal = glm::normalize(glm::vec3(0.0f, 1.0f, 1.0f));

  return meshes.add(quad, LIT_QUAD_NAME);
}
} // namespace

ParticleModule::ParticleModule(AssetStore& assets) : m_assets(assets) {}

ParticleModule::~ParticleModule() = default;

void ParticleModule::update(double deltaTime)
{
  if (!m_registry)
  {
    simulate(deltaTime);
    return;
  }

  const facility::Time time = facility::Time::in(m_registry);
  simulate(time.paused() ? 0.0 : deltaTime * time.timeScale());
}

void ParticleModule::computeCommands(const RenderContext& context)
{
  flush();

  if (!context.meshes || !context.camera)
    return;

  MeshLibrary& meshes = *context.meshes;

  if (!m_quad.valid())
    m_quad = imageQuad(meshes);

  const Space2D* space = context.space2D;
  // Quads face the camera: across the view, and up it.
  const glm::vec3 view = context.camera->viewDirection();
  const glm::vec3 across = context.camera->groundRight();
  const glm::vec3 up = glm::cross(across, view);

  std::vector<ParticleSpriteBatch> batches;
  sprites(batches);

  for (const ParticleSpriteBatch& batch : batches)
  {
    if (!batch.textureId)
      continue;

    const bool glow = batch.blend == BlendMode::Additive;
    const std::string name = "particles:" + *batch.textureId +
                             (glow ? ":add" : ":blend") +
                             (batch.lit ? ":lit" : "");
    auto [at, added] = m_materials.emplace(name, MaterialHandle{});

    if (added)
      at->second = meshes.setMaterial(
          name,
          imageMaterial(m_assets,
                        *batch.textureId,
                        {},
                        glow ? AlphaMode::Additive : AlphaMode::Blend,
                        !batch.lit));

    if (batch.lit && !m_litQuad.valid())
      m_litQuad = litQuad(meshes);

    MeshDrawCommand command;
    command.pass = RenderPass::Transparent;
    command.mesh = batch.lit ? m_litQuad : m_quad;
    command.materials = {at->second};
    command.instances.reserve(batch.sprites.size());
    const float scale = space ? space->scale() : 1.0f;

    for (const ParticleSprite& sprite : batch.sprites)
    {
      const glm::vec3 centre =
          space ? space->place(sprite.position, sprite.height)
                : glm::vec3(sprite.position, sprite.height);
      const float size = sprite.size * scale;
      const float c = std::cos(sprite.rotation), s = std::sin(sprite.rotation);
      // In a 2D game the camera looks straight at the plane: the quad lies in
      // it, turned by the particle's rotation.
      const glm::vec3 x = space ? glm::vec3(c, s, 0.0f) : c * across + s * up;
      const glm::vec3 y = space ? glm::vec3(-s, c, 0.0f) : -s * across + c * up;
      MeshInstance instance;
      // In an isometric game, standing up from the plane as sprites do.
      const float lean = space ? space->standingLean() : 0.0f;
      instance.model[0] =
          glm::vec4(x * size + glm::vec3(0, 0, x.y * size * lean), 0.0f);
      instance.model[1] =
          glm::vec4(y * size + glm::vec3(0, 0, y.y * size * lean), 0.0f);
      // (As long as the others: a lit quad's normals lean along it.)
      instance.model[2] = glm::vec4(glm::cross(x, y) * size, 0.0f);
      instance.model[3] = glm::vec4(centre, 1.0f);
      instance.tint = sprite.color;
      instance.uvRect = sprite.uvRect;
      command.instances.push_back(instance);
    }

    m_commands.push_back(std::move(command));
  }
}

void ParticleModule::init(const ModuleInit& init)
{
  m_registry = init.registry;
  setRegistry(init.registry);
}

std::vector<ModuleSetting> ParticleModule::settings(const RenderContext&)
{
  return {settings::text("Live particles",
                         [this]
                         { return std::to_string(liveParticleCount()); })};
}

void ParticleModule::enableStains(IDecalSink& decals,
                                  const ITerrainSurfaceSource* terrain)
{
  setDecalSink(&decals);

  if (terrain)
    m_collision = std::make_unique<TerrainParticleCollision>(terrain);
  else
    m_collision = std::make_unique<ColliderParticleCollision>(m_registry);

  setCollisionSource(m_collision.get());
}

} // namespace sfs
