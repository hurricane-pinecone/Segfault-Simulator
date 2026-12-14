#pragma once

#include "engine/core/assets/scriptableObject.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/particles/particleEffectAsset.h"
#include "engine/core/particles/particleEngine.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <string>

namespace sfs
{

class ParticleModule;
class Registry;

namespace facility
{

/**
 * The scene's particle effects, as game code plays them (`particles()` on a
 * System, Service, GameObject or Scene), as Unity's `ParticleSystem.Play` on
 * a spawned prefab: one-off bursts at a point. An effect that follows an
 * entity (a torch's flame, a wound's drip) is its ParticleEmitterComponent.
 *
 *   particles().burst(effects.sparks, hit.point);
 *   particles().burst(effects.spray, hit.point, {.velocity = way * 4.0f});
 *
 * An effect is a ParticleEffectAsset, or one registered by name in code
 * (ParticleEngine::registerEffect). Particles are presentation: a scene that
 * doesn't render shows none, and a burst does nothing there (it gives false),
 * so gameplay never depends on one.
 *
 * A value handle, valid for the step that got it: get it where it's used and
 * keep it in no member.
 */
class Particles
{
public:
  /** @return whether the scene draws particles */
  bool available() const;
  /**
   * Bursts an effect asset once at a point: its particles start there and
   * fall to the ground at `ground` height.
   * @param effect the effect asset
   * @param at where it bursts, in the world (its z: how high)
   * @param spawn the momentum it's given, and which way it fans
   * @param ground the height of the ground its particles land on
   * @return whether it burst: false with no asset, or no particles drawn
   */
  bool burst(const AssetRef<ParticleEffectAsset>& effect,
             const glm::vec3& at,
             const ParticleSpawnParams& spawn = {},
             float ground = 0.0f) const;
  /**
   * Bursts an effect once at a point, by its registered name or an effect
   * asset's reference ("asset:<id>"), as burst() of an asset.
   * @param effect the effect's name or reference
   * @param at where it bursts, in the world (its z: how high)
   * @param spawn the momentum it's given, and which way it fans
   * @param ground the height of the ground its particles land on
   * @return whether it burst: false with no such effect, or no particles
   *         drawn
   */
  bool burst(const std::string& effect,
             const glm::vec3& at,
             const ParticleSpawnParams& spawn = {},
             float ground = 0.0f) const;
  /**
   * The particles of a registry's scene, as the accessors give them.
   * @param registry the registry (null: none)
   * @return its facade; with no particles drawn, bursts do nothing
   */
  static Particles in(Registry* registry);

private:
  inline explicit Particles(ParticleModule* module) : m_module(module) {}

  ParticleModule* m_module = nullptr;
};

} // namespace facility

inline facility::Particles System::particles() const
{
  return facility::Particles::in(registry);
}

inline facility::Particles Service::particles() const
{
  return facility::Particles::in(m_registry);
}

inline facility::Particles GameObject::particles() const
{
  return m_scene ? m_scene->particles() : facility::Particles::in(nullptr);
}

inline facility::Particles Scene::particles()
{
  return facility::Particles::in(&m_registry);
}

} // namespace sfs
