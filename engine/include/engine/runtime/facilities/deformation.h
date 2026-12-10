#pragma once

#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/rendering/deformation.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sfs
{

class DeformationSystem;

namespace facility
{

/**
 * Deformable ground, as game code uses it (`deformation()` on a System,
 * Service, GameObject or Scene): each surface's DeformationMap (tracks, ruts,
 * furrows), its height pressed in as it is, stamps and weathering, how soft it
 * is where deformers press, and the contacts they make. A value handle over
 * the scene's DeformationSystem, valid for the step that got it: get it where
 * it's used and keep it in no member. In a scene without one its commands do
 * nothing and its queries give empty answers, with one warning a run
 * (available() tells).
 */
class Deformation
{
public:
  /** @return whether the scene has deformation behind this facade */
  inline bool available() const { return m_deformation != nullptr; }

  /**
   * Flattens a surface inside a world XY polygon.
   * @param ground the surface's entity
   * @param polygon the polygon
   */
  void clearRegion(const Entity& ground,
                   std::span<const glm::vec2> polygon) const;

  /**
   * Flattens a surface inside a world XY rectangle.
   * @param ground the surface's entity
   * @param low the rectangle's low corner
   * @param high its high corner
   */
  void clearRegion(const Entity& ground, glm::vec2 low, glm::vec2 high) const;

  /**
   * The height of a surface at a world XY point, pressed in as it is (to
   * settle a vehicle into its ruts, say).
   * @param ground the surface's entity
   * @param point the point
   * @return its height; nothing off it, or before its mesh has loaded
   */
  std::optional<float> heightAt(const Entity& ground, glm::vec2 point) const;

  /**
   * The deformation of a registry's scene, as the accessors give it.
   * @param registry the registry (null: none)
   * @return its facade, absent when it has no DeformationSystem
   */
  static Deformation in(Registry* registry);

  /**
   * Gives a surface a map saved with save().
   * @param ground the surface's entity
   * @param bytes the saved map
   * @return whether it was a map
   */
  bool load(const Entity& ground, std::span<const uint8_t> bytes) const;

  /**
   * A surface's map, to read or change directly (changes are drawn from the
   * next frame); made for any valid entity the first time it's asked for, so
   * a game can load one before the surface is drawn.
   * @param ground the surface's entity
   * @return its map; null for an entity that isn't valid
   */
  DeformationMap* map(const Entity& ground) const;

  /**
   * How far a surface is pressed in (negative) or pushed up at a world XY
   * point.
   * @param ground the surface's entity
   * @param point the point
   * @return metres; 0 where it has no map
   */
  float offsetAt(const Entity& ground, glm::vec2 point) const;

  /**
   * Weathers a surface's tracks (DeformationMap::relax()).
   * @param ground the surface's entity
   * @param smooth how much they're smoothed
   * @param fade how much they fade back to flat
   */
  void relax(const Entity& ground, float smooth, float fade = 0.0f) const;

  /**
   * Weathers some of a surface's tiles (DeformationMap::relax()).
   * @param ground the surface's entity
   * @param tiles the tiles
   * @param corners each tile's corners' weathering
   */
  void relax(const Entity& ground,
             std::span<const glm::ivec2> tiles,
             std::span<const glm::vec4> corners) const;

  /**
   * A surface's map packed small, to save (it isn't saved with the scene).
   * @param ground the surface's entity
   * @return the packed map (an empty map's where it has none)
   */
  std::vector<uint8_t> save(const Entity& ground) const;

  /**
   * Has a surface tell of each deformer's contact with it as it's pressed, in
   * the DeformationSystem's update at the start of a step: for a game's own
   * rules (compacting soil, wearing paths). It mustn't call this facility:
   * note what it needs.
   * @param ground the surface's entity
   * @param contacts what's told (empty: nothing, as it starts)
   */
  void setContacts(const Entity& ground, DeformerContacts contacts) const;

  /**
   * How soft a surface is everywhere, 0 (hard: deformers barely mark it) to
   * 1 (the softest: they sink their full depth); 1 until set.
   * @param ground the surface's entity
   * @param softness its softness
   */
  void setSoftness(const Entity& ground, float softness) const;

  /**
   * How soft a surface is at each point (a game's soil moisture, say: wet mud
   * soft, dry ground hard), asked where a deformer presses: at the corners of
   * blocks of 4 x 4 texels, and between them blended.
   * @param ground the surface's entity
   * @param softness the softness at a world XY point, 0 to 1
   */
  void setSoftness(const Entity& ground, SurfaceSoftness softness) const;

  /**
   * Presses a shape into a surface (DeformationMap::stamp()): a footprint, a
   * hoof, a dropped crate's corner.
   * @param ground the surface's entity
   * @param center where (world XY)
   * @param heading its heading (radians from the world's +x)
   * @param size its size along its heading and across it
   * @param depth how deep
   * @param shape an image asset whose red is the imprint (1 deepest); empty:
   *        a rounded oval
   */
  void stamp(const Entity& ground,
             glm::vec2 center,
             float heading,
             glm::vec2 size,
             float depth,
             const std::string& shape = {}) const;

private:
  inline explicit Deformation(DeformationSystem* deformation)
      : m_deformation(deformation)
  {
  }

  // The deformation; null (and warned about once) when the scene has none.
  DeformationSystem* backend() const;

  DeformationSystem* m_deformation = nullptr;
};

} // namespace facility

inline facility::Deformation System::deformation() const
{
  return facility::Deformation::in(registry);
}

inline facility::Deformation Service::deformation() const
{
  return facility::Deformation::in(m_registry);
}

inline facility::Deformation GameObject::deformation() const
{
  return m_scene ? m_scene->deformation() : facility::Deformation::in(nullptr);
}

inline facility::Deformation Scene::deformation()
{
  return facility::Deformation::in(&m_registry);
}

} // namespace sfs
