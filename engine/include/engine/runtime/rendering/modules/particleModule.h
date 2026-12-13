#pragma once

#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/particles/particleEngine.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"

#include <memory>
#include <string>
#include <vector>

namespace sfs
{

class AssetStore;
class IDecalSink;
class IParticleCollisionSource;
class ITerrainSurfaceSource;

/**
 * Particle effects (see ParticleEngine): simulated in the game's own space
 * (a position on its plane and a height), drawn as quads facing the camera,
 * their texture times their colour, unlit, see-through or glowing as each
 * effect blends. A 2D game's are placed by its Space2D (see RenderSystem::
 * setSpace2D), as its sprites; in a 3D world a particle's plane is the ground
 * (XY) and its height is up (Z).
 */
class ParticleModule : public CommandModule<RenderContext, MeshDrawCommand>,
                       public ParticleEngine
{
public:
  explicit ParticleModule(AssetStore& assets);
  ~ParticleModule() override;
  void computeCommands(const RenderContext& context) override;
  /**
   * Let particles land and stain: they hit the scene's colliders (or, given
   * one, the terrain's surface) and stamp marks through `decals` (e.g. a
   * DecalModule).
   */
  void enableStains(IDecalSink& decals,
                    const ITerrainSurfaceSource* terrain = nullptr);

  void init(const ModuleInit& init) override;
  std::vector<ModuleSetting> settings(const RenderContext&) override;
  /**
   * Simulate `deltaTime` real seconds at the registry's time scale, or not at
   * all while it is paused (time().paused()).
   */
  void update(double deltaTime) override;

protected:
  bool rebuildsEveryFrame() const override { return true; }

private:
  // A look's material: its texture, drawn glowing (additive) or blended, lit
  // or not. Few: found by a look along them, nothing built to look one up.
  struct Look
  {
    std::string texture;
    bool glow = false;
    bool lit = false;
    MaterialHandle material;
  };

  AssetStore& m_assets;
  Registry* m_registry = nullptr;
  std::unique_ptr<IParticleCollisionSource> m_collision;
  MeshHandle m_quad;
  // This frame's batches, their room kept from frame to frame.
  std::vector<ParticleSpriteBatch> m_batches;
  MeshHandle m_litQuad; // a lit effect's (ParticleEffectDesc::lit)
  std::vector<Look> m_looks;
};

} // namespace sfs
