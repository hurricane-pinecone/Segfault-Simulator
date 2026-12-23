#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMark.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <optional>
#include <span>

namespace sfs
{

class GroundSystem;
class Registry;

namespace facility
{

/**
 * The ground that gives, as game code uses it (`ground()` on a System,
 * Service, GameObject or Scene): how wet, dense and rutted it is, what
 * something resting on it finds, and pressing it. A value handle over the
 * scene's GroundSystem, valid for the step that got it. In a scene without
 * one its commands do nothing and its queries give empty answers, with one
 * warning a run.
 */
class Ground
{
public:
  /**
   * The ground's state at a point.
   * @param point the point (world XY)
   * @return it; nothing where there's no ground
   */
  std::optional<GroundState> at(glm::vec2 point) const;

  /** @return whether the scene has a GroundSystem behind this facade */
  bool available() const { return m_ground != nullptr; }

  /**
   * A ground's cells, to read or write in bulk: weather's wetness, say.
   * @param ground the ground's entity
   * @return its cells; null when it isn't ground
   */
  GroundGrid* grid(const Entity& ground) const;

  /**
   * Leaves a shape pressed in the ground, a footprint say, to go with a
   * press(). Only seen; past GroundComponent::mostImprints the oldest are
   * smoothed back out.
   * @param ground the ground's entity
   * @param imprint the shape and where
   */
  void imprint(const Entity& ground, GroundImprint imprint) const;

  /**
   * The ground of a registry's scene, as the accessors give it.
   * @param registry the registry (null: none)
   * @return its facade, absent when it has no GroundSystem
   */
  static Ground in(Registry* registry);

  /**
   * Levels the marks in an area (tracks, furrows, footprints), as working the
   * ground does: loosen() is the same for its state. Only seen.
   * @param ground the ground's entity
   * @param levelling where, and how deep it's worked
   */
  void level(const Entity& ground, GroundLevelling levelling) const;

  /**
   * Works some cells: they're level again, and this dense.
   * @param ground the ground's entity
   * @param cells the cells, by their place in its grid
   * @param density how dense they're left, 0 loose to 1 packed
   */
  void loosen(const Entity& ground,
              std::span<const std::size_t> cells,
              float density) const;

  /**
   * Presses the ground under a patch once: a footstep, a dropped crate. It's
   * news to whoever listens (GroundPressedEvent).
   * @param patch the patch
   * @param pressure its pressure on the ground (kPa)
   * @param by what presses it, for the news (may be none)
   */
  void press(const GroundPatch& patch,
             float pressure,
             const Entity& by = Entity()) const;

  /**
   * What a patch would find under it, before it presses anything.
   * @param patch the patch
   * @param pressure its pressure on the ground (kPa)
   * @return what's there; nothing pressed or soft where there's no ground
   */
  GroundContact under(const GroundPatch& patch, float pressure) const;

  /**
   * Weathers the marks: their ridges slump and their edges round off. Only
   * seen, and spread over the next moments, a part of the ground at a time.
   * @param ground the ground's entity
   * @param weathering how much, and where
   */
  void weather(const Entity& ground, GroundWeathering weathering) const;

private:
  Ground(GroundSystem* ground, bool shown) : m_ground(ground), m_shown(shown) {}

  // The system; null, and warned about once, when the scene has none.
  GroundSystem* backend() const;

  // Leaves a mark to be drawn, where anything's shown.
  void mark(const Entity& ground, GroundMark mark) const;

  GroundSystem* m_ground = nullptr;
  // Whether what the scene draws is seen: marks are only kept where it is.
  bool m_shown = false;
};

} // namespace facility

inline facility::Ground System::ground() const
{
  return facility::Ground::in(registry);
}

inline facility::Ground Service::ground() const
{
  return facility::Ground::in(m_registry);
}

inline facility::Ground GameObject::ground() const
{
  return m_scene ? m_scene->ground() : facility::Ground::in(nullptr);
}

inline facility::Ground Scene::ground()
{
  return facility::Ground::in(&m_registry);
}

} // namespace sfs
