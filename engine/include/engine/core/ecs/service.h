#pragma once

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/events/eventVerbs.h"

#include <vector>

// The bodies of the templates that need the complete Registry are in
// service.inl, which registry.h includes at its end.
namespace sfs
{

class Registry;

/**
 * A service (docs/core/services): logic that runs only when its events bring
 * it something. It has no update and never looks through the registry: it
 * sends events, and reacts in its handlers to the events and responses it
 * receives, reading and changing the components of the entities
 * those events hand it and the scene's data (it may be a field's one
 * writer, its own scene data included), and it may create and destroy
 * entities. Its handlers may use the engine's facilities (physics(),
 * navigation(), prefabs(), ...: docs/runtime/facilities): a raycast, a path
 * order, a spawn. What it reaches it reads, and it changes only the entities
 * its events hand it and those it makes: a relationship's other side and a
 * facility's answers about entities (a raycast's hit) are EntityViews, which
 * can't be written through. It registers its handlers in create()
 * (`events().on<E>(this, &Owner::onE)`) and makes its requesters there, kept
 * as members; a consumer (consumer<E>()) it keeps only to read in a handler
 * or to answer a request by entity. Its host runs it at the start of each
 * step, before the systems, when one of its handlers or handles has
 * something new.
 */
class Service : public EventVerbs
{
public:
  /** A service with no handlers yet; create() sets it up. */
  Service() = default;
  /** Destroys it, while the registry it was in still has its entities. */
  ~Service() override = default;

  /** @return its debug settings, as System::settings() (none, by default) */
  virtual std::vector<ModuleSetting> settings() { return {}; }

protected:
  /**
   * Gives the scene its one T, a type marked [[sfs::scene_data]]
   * (Registry::addSceneData()): a service may make its own state so. When the
   * scene has one already, it logs an error and keeps that one.
   * @return the scene's T; null if the service isn't in a registry
   */
  template <typename T, typename... TArgs>
  T* addSceneData(TArgs&&... args);

  /** The engine's animation clips (facility::Animation). */
  inline facility::Animation animation() const;
  /** The scene's asset loading (facility::Assets). */
  inline facility::Assets assets() const;
  /** The game's sound: one-off sounds, music, volumes (facility::Audio). */
  inline facility::Audio audio() const;
  /** The scene's cameras (facility::Cameras). */
  inline facility::Cameras cameras() const;

  /**
   * Sets the service up, once, as it's added, with its events set: registers
   * its handlers (events().on<E>()), makes its requesters, kept as members,
   * and builds what it builds once (a scheduler it owns). A service
   * registers no handlers and makes no handles anywhere else.
   */
  virtual void create() = 0;

  /**
   * Creates an entity (Registry::createEntity()): it can be given components
   * at once, and joins the lists at the registry's next flush, as one a
   * system creates.
   * @return the new entity; invalid if the service isn't in a registry
   */
  Entity createEntity();

  /**
   * Debug drawing, in development builds only (facility::DebugDraw). A
   * service has no update, so a line it draws shows for one frame.
   */
  inline facility::DebugDraw debugDraw() const;

  /** The scene's marks on its surfaces (facility::Decals). */
  inline facility::Decals decals() const;

  /** Deformable ground (facility::Deformation). */
  inline facility::Deformation deformation() const;

  /**
   * Destroys an entity at the registry's next flush
   * (Registry::destroyEntity()); a handle that isn't valid is ignored.
   * @param entity the entity
   */
  void destroyEntity(const Entity& entity);

  /** The scene's rendering (facility::Graphics). */
  inline facility::Graphics graphics() const;
  /** The scene's background jobs (facility::Jobs). */
  inline facility::Jobs jobs() const;
  /** The scene's meshes (facility::Meshes). */
  inline facility::Meshes meshes() const;
  /** The scene's navigation (facility::Navigation). */
  inline facility::Navigation navigation() const;
  /** The scene's particle effects: one-off bursts (facility::Particles). */
  inline facility::Particles particles() const;
  /** The scene's 3D physics (facility::Physics3D). */
  inline facility::Physics3D physics() const;
  /** Prefab copies made as the game runs (facility::Prefabs). */
  inline facility::Prefabs prefabs() const;

  /**
   * Destroys the scene's T, a type marked [[sfs::scene_data]]
   * (Registry::removeSceneData()); nothing if it has none.
   */
  template <typename T>
  void removeSceneData();

  /** The game's saves: reflected structs kept between runs (facility::Saves).
   */
  inline facility::Saves saves() const;

  /**
   * The scene's one T, a type marked [[sfs::scene_data]] (a clock, the weather,
   * the service's own state): Registry::sceneData().
   * @return it, or null when the scene has none
   */
  template <typename T>
  T* sceneData();

  /** The scene's clocks: game and real time, frames, pace (facility::Time). */
  inline facility::Time time() const;

private:
  friend class Registry;

  // Its registry, for the scene data, the facilities, createEntity() and
  // destroyEntity() alone: private, so a service's own code never reaches it.
  // Set as it's added.
  Registry* m_registry = nullptr;
};

} // namespace sfs
