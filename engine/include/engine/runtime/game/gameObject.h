#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/events/eventOwner.h"
#include "engine/runtime/game/collision.h"
#include "engine/runtime/input/input.h"

namespace sfs
{

class Scene;

/**
 * A game object: a script bound to an entity (or to none), the player's side
 * of a scene, as Unity's MonoBehaviour. It hears the frame's input, updates
 * in real time after the systems, is told of its entity's collisions, and
 * reaches the engine through its facilities (physics(), time(), ...:
 * docs/runtime/facilities).
 */
class GameObject : public detail::EventUser
{
public:
  ~GameObject() override = default;

  /**
   * Whether it's been destroyed (Scene::destroyObject, or its entity was):
   * it gets no more calls, and is deleted once the frame's updates are done.
   * @return whether it's destroyed
   */
  inline bool destroyed() const { return m_destroyed; }

  /** @return the entity it's bound to (invalid when it has none) */
  inline const sfs::Entity& entity() const { return m_entity; }

  /** @return the scene this object lives in (set before its onCreate runs) */
  inline Scene& scene() const { return *m_scene; }

protected:
  /** The engine's animation clips (facility::Animation). */
  inline facility::Animation animation() const;
  /** The scene's asset loading (facility::Assets). */
  inline facility::Assets assets() const;
  /** The game's sound: one-off sounds, music, volumes (facility::Audio). */
  inline facility::Audio audio() const;
  /** The scene's cameras (facility::Cameras). */
  inline facility::Cameras cameras() const;
  /** Debug drawing, in development builds only (facility::DebugDraw). */
  inline facility::DebugDraw debugDraw() const;
  /** The scene's marks on its surfaces (facility::Decals). */
  inline facility::Decals decals() const;
  /** The scene's rendering (facility::Graphics). */
  inline facility::Graphics graphics() const;
  /** Ground that gives: its state, and pressing it (facility::Ground). */
  inline facility::Ground ground() const;
  /** The scene's background jobs (facility::Jobs). */
  inline facility::Jobs jobs() const;
  /** The scene's meshes (facility::Meshes). */
  inline facility::Meshes meshes() const;
  /** The scene's navigation (facility::Navigation). */
  inline facility::Navigation navigation() const;

  /**
   * Its entity began touching another body (3D scenes, PhysicsSystem3D).
   * Called as the physics updates, before the objects do.
   * @param collision the other entity
   */
  virtual void onCollisionEnter(const Collision3D& collision) {}

  /**
   * Its entity began touching another body in a 2D game (PhysicsSystem2D),
   * on the game's plane.
   * @param collision the other entity, and which way it pushed
   */
  virtual void onCollisionEnter2D(const Collision2D& collision) {}

  /**
   * Its entity stopped touching another body (see onCollisionEnter()).
   * @param collision the other entity
   */
  virtual void onCollisionExit(const Collision3D& collision) {}

  /**
   * Its entity stopped touching another body in a 2D game.
   * @param collision the other entity
   */
  virtual void onCollisionExit2D(const Collision2D& collision) {}

  /**
   * Its first call, as it's made or attached, with its entity and scene set:
   * where it makes its event handles and registers its handlers.
   * @param scene its scene
   */
  virtual void onCreate(Scene& scene) {}

  /**
   * Its last call, as it's destroyed: by Scene::destroyObject, when its
   * entity is destroyed, or when its scene ends. Its entity may be gone.
   */
  virtual void onDestroy() {}

  /**
   * The frame's input, without the keys claimed by input contexts that
   * outrank its own (see InputContextComponent).
   * @param input the input
   */
  virtual void onProcessInput(const sfs::Input& input) {}

  /**
   * Its entity began passing through a trigger, or, being a trigger, began
   * overlapping another body (3D).
   * @param collision the other entity
   */
  virtual void onTriggerEnter(const Collision3D& collision) {}

  /**
   * As onTriggerEnter(), in a 2D game.
   * @param collision the other entity (its normal is zero)
   */
  virtual void onTriggerEnter2D(const Collision2D& collision) {}

  /**
   * The overlap onTriggerEnter() told of ended.
   * @param collision the other entity
   */
  virtual void onTriggerExit(const Collision3D& collision) {}

  /**
   * As onTriggerExit(), in a 2D game.
   * @param collision the other entity
   */
  virtual void onTriggerExit2D(const Collision2D& collision) {}

  /**
   * Once a frame, after the systems, its event handlers having run first.
   * @param deltaTime the frame's real time, in seconds
   */
  virtual void onUpdate(double deltaTime) {}

  /** The scene's particle effects: one-off bursts (facility::Particles). */
  inline facility::Particles particles() const;

  /** The scene's 3D physics (facility::Physics3D). */
  inline facility::Physics3D physics() const;
  /** Prefab copies made as the game runs (facility::Prefabs). */
  inline facility::Prefabs prefabs() const;
  /** The game's saves: reflected structs kept between runs (facility::Saves).
   */
  inline facility::Saves saves() const;
  /** The scene's clocks: game and real time, frames, pace (facility::Time). */
  inline facility::Time time() const;

private:
  friend class Scene;

  // Destroys its entity (at the next flush) and lets go of it, as
  // Scene::destroyObject() ends it.
  void destroy(Scene& scene);

  bool m_destroyed = false;
  sfs::Entity m_entity;
  Scene* m_scene = nullptr;
};

} // namespace sfs
