#pragma once

#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/particles/decal.h"
#include "engine/core/rendering/stains.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <cstdint>

namespace sfs
{

class DecalModule;
class Registry;

namespace facility
{

/**
 * The scene's marks on its surfaces (blood, scorches, paint), as game code
 * lays them (`decals()` on a System, Service, GameObject or Scene), as
 * Unity's decal projectors are spawned: a mark laid where something landed.
 * Particle effects that stain lay theirs themselves (a DecalSpec).
 *
 *   sfs::DecalSpawn mark;
 *   mark.worldPos = glm::vec2(hit.point);
 *   mark.size = {0.6f, 0.6f};
 *   mark.color = {0.3f, 0.0f, 0.0f, 0.9f};
 *   decals().add(mark);
 *
 * In a 3D scene a mark given a depth is projected onto whatever its box
 * covers (a wall, a car), and one given an entity to follow moves with it:
 *
 *   mark.worldPos = glm::vec2(hit.point);
 *   mark.elevation = hit.point.z;
 *   mark.facing = hit.normal;
 *   mark.depth = 0.3f;
 *   mark.follow = hitEntity;
 *   decals().add(mark);
 *
 * Marks are presentation: a scene that doesn't render keeps none, and adding
 * one does nothing there (it gives false), so gameplay never depends on one.
 *
 * A value handle, valid for the step that got it: get it where it's used and
 * keep it in no member.
 */
class Decals
{
public:
  /**
   * Lays a mark (DecalModule::addDecal()).
   * @param mark where it lies, how big, its look, and whether it merges into
   *        the stain layer
   * @return whether it was laid: false with no marks drawn
   */
  bool add(const DecalSpawn& mark) const;
  /** @return whether the scene draws marks */
  bool available() const;
  /**
   * The marks of a registry's scene, as the accessors give them.
   * @param registry the registry (null: none)
   * @return its facade; with no marks drawn, its calls do nothing
   */
  static Decals in(Registry* registry);
  /**
   * How big the decal atlas projected marks' images share is
   * (DecalModule::setAtlasSize()): 2048 texels square by default.
   * @param size its width and height, in texels (64 to 8192)
   */
  void setAtlasSize(uint32_t size) const;
  /**
   * How the stain layer that merging marks join looks
   * (DecalModule::setStainLayer()): set again with the same settings, it
   * changes nothing.
   * @param settings its look and most tiles
   */
  void setStainLayer(const StainLayerSettings& settings) const;

private:
  inline explicit Decals(DecalModule* module) : m_module(module) {}

  DecalModule* m_module = nullptr;
};

} // namespace facility

inline facility::Decals System::decals() const
{
  return facility::Decals::in(registry);
}

inline facility::Decals Service::decals() const
{
  return facility::Decals::in(m_registry);
}

inline facility::Decals GameObject::decals() const
{
  return m_scene ? m_scene->decals() : facility::Decals::in(nullptr);
}

inline facility::Decals Scene::decals()
{
  return facility::Decals::in(&m_registry);
}

} // namespace sfs
