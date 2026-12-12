#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/puddles.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace sfs
{

class GroundSurface;
class IRenderer;
class MeshLibrary;
class Registry;
class WorkerPool;
struct TerrainMaterial;
struct TextureData;

/**
 * Render module that has the renderer find where rain water collects on
 * terrains (a MeshRendererComponent whose first material, as drawn, is a
 * terrain with TerrainMaterial::puddles), for the terrain shader to fill as
 * the `puddles` global shader parameter rises (ShaderGlobals). It draws
 * nothing itself, and the water is only drawn: nothing on the CPU knows where
 * it stands.
 *
 * Each such entity's puddles are worked out on the GPU (see puddles.h) in a
 * window kPuddleWindow across, ahead of the camera, from the mesh's surface
 * under it, the terrain's micro relief and how far the ground's pressed in
 * (DeformationModule). This module places the window, lays the mesh's
 * surface under it in the background each time it moves (the puddles show a
 * moment after the scene loads), and has them found again when the ground's
 * pressed in (reshaped()) or the terrain's puddle settings change.
 */
class PuddleModule : public IRenderModule<RenderContext>
{
public:
  explicit PuddleModule(IRenderer& renderer);
  PuddleModule(const PuddleModule&) = delete;
  ~PuddleModule() override;
  PuddleModule& operator=(const PuddleModule&) = delete;

  /**
   * Places the windows and hands the renderer their puddles; emits no
   * commands.
   */
  void emit(const RenderContext& context,
            std::vector<AnyRenderCommand>& out) override;
  /** Waits for any ground being laid in the background, and uses it (for
   * tests and tools). */
  void finishBakes();
  void init(const ModuleInit& m) override;
  /**
   * `ground`'s puddles as last handed to the renderer (for tests and tools).
   * @param ground the terrain's entity
   * @return them; null if none yet
   */
  const TerrainPuddles* puddles(const Entity& ground) const;
  /** `ground` was pressed in (DeformationModule): find its puddles again. */
  void reshaped(const Entity& ground);
  /**
   * How fast water rises in `ground`'s puddles, over its mesh's UVs (see
   * TerrainPuddles::fillRate: red 0 none stands .. 1 as fast as the
   * `puddles` parameter), e.g. a game's ground: loose sand soaks rain up,
   * packed tracks pond at once. Null: 1 everywhere (as it starts). Its puddles
   * are found again with it, so set it when it's changed, not every frame.
   */
  void setFillRate(const Entity& ground,
                   std::shared_ptr<const TextureData> fillRate);

private:
  // setFillRate()'s, by entity (kept for terrains not drawn yet; dropped
  // once the entity's gone).
  struct FillRate
  {
    Entity ground;
    std::shared_ptr<const TextureData> rate;
  };

  // A puddled terrain's state: what its ground was laid from, and what the
  // renderer has of its puddles.
  struct Puddled
  {
    uint32_t mesh = 0;
    glm::mat4 model{1.0f};
    std::shared_ptr<const GroundSurface> surface;
    std::shared_ptr<const TerrainMaterial> terrain; // what it was laid for
    MaterialHandle material;                        // drawn with
    TerrainPuddles sent;
    glm::vec2 origin{0.0f}; // the window being laid (or last laid)
    std::future<std::shared_ptr<const std::vector<glm::vec4>>> next;
    bool stale = true; // its ground wants laying again
    bool seen = false; // this frame
  };

  // A puddled terrain this frame (`mesh` its renderer's): its ground laid,
  // its puddles found.
  void refresh(const Entity& entity, MeshHandle mesh, Puddled& puddled);
  // A terrain's puddle settings, and what its layers' are drawn from.
  static bool samePuddles(const TerrainMaterial& a, const TerrainMaterial& b);
  void send(Puddled& puddled);
  void use(Puddled& puddled,
           std::shared_ptr<const std::vector<glm::vec4>> ground);

  std::optional<glm::vec3> m_eye; // the last frame's camera
  std::unordered_map<uint64_t, FillRate> m_fillRates;
  MeshLibrary* m_meshes = nullptr; // the last frame's
  // Each puddled terrain's, by its entity's key (Entity::getKey()).
  std::unordered_map<uint64_t, Puddled> m_puddled;
  Registry* m_registry = nullptr;
  IRenderer& m_renderer;
  glm::vec3 m_view{1.0f, 0.0f, 0.0f};
  std::unique_ptr<WorkerPool> m_worker;
};

} // namespace sfs
