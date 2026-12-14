#pragma once

#include "engine/core/components/contactReportComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/hierarchyLinks.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/events/events.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/input/input.h"
#include "engine/runtime/input/keyboardInput.h"
#include "engine/runtime/systems/collision2D.h"
#include "engine/runtime/systems/transformSystem.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

using SceneId = uint32_t;

class Game;
class IRenderer;
class WorkerPool;
namespace reflect
{
struct TypeInfo;
}

/**
 * What a scene draws, loads assets and runs background jobs through: the
 * active render backend's renderer and asset store, its host's worker pool,
 * and how its jobs are delivered. Bundled into one value so they can be
 * constructor-injected as a unit. The SceneManager is given this before
 * constructing any scene, and everything in it outlives every scene.
 */
struct SceneBackends
{
  /** The asset store; there always is one. */
  AssetStore& assetStore;
  /**
   * Runs the scene's jobs in lockstep, timed so (a deterministic run,
   * JobSystem::setLockstep()): a job's result, and what it sent and logged,
   * reach the game at the next frame's start, exactly. Then workers'
   * responses are taken in only at a frame's start, not between its steps,
   * and the planning scheduler plays its work over virtual time at each
   * frame's start (nav::PlanScheduler), its virtual workers and latency as
   * the timing says. The host's setting; game code never reads it. None: a
   * normal run.
   */
  std::optional<JobSystem::LockstepTiming> lockstep;
  /** The renderer; null without one (a tool or test with no GPU). */
  IRenderer* renderer = nullptr;
  /**
   * The pool every scene's jobs run on (a Game's); null: each scene makes
   * its own with its first job (a tool or test driving a scene directly).
   */
  WorkerPool* workers = nullptr;
};

/**
 * A scene: its registry (entities, components, systems, services and scene
 * data), its game objects, and the frame that runs them (update(), render(),
 * processInput()). Every scene has a TransformSystem, added first, so the
 * render phase opens with the transform pass (see TransformSystem).
 */
class Scene
{
public:
  /**
   * A scene named "scene_<id>".
   * @param id its id among the SceneManager's scenes
   * @param backends what it draws and loads assets through
   */
  Scene(SceneId id, const SceneBackends& backends);

  /**
   * @param id its id among the SceneManager's scenes
   * @param backends what it draws and loads assets through
   * @param name its name
   */
  Scene(SceneId id, const SceneBackends& backends, const std::string& name);

  /**
   * Its game objects go first (without their onDestroy: SceneManager runs
   * destroyObjects() before), while the registry their event handles belong
   * to is still there; then the registry, services first, then systems.
   */
  virtual ~Scene();

  /**
   * Gives the scene its one T, a type marked [[sfs::scene_data]], made from
   * `args`: Registry::addSceneData(). When it has one already, it logs an error
   * and keeps that one.
   * @return the scene's T
   */
  template <typename T, typename... TArgs>
  T& addSceneData(TArgs&&... args)
  {
    return m_registry.addSceneData<T>(std::forward<TArgs>(args)...);
  }

  /**
   * Gives the scene default-made data of a reflected scene data type:
   * addSceneData<T>() for a type known only at run time. One it has is kept,
   * with an error logged.
   * @param type the reflected type
   * @return the scene's one; null when the type isn't scene data
   */
  void* addSceneData(const reflect::TypeInfo& type);

  /**
   * Adds a service (docs/core/services), as Registry::addService() does: it
   * runs at the start of each step, before the systems, whenever its event
   * handles have something new.
   * @param args what its constructor takes
   * @return the service
   */
  template <typename TService, typename... TArgs>
  TService& addService(TArgs&&... args)
  {
    return m_registry.addService<TService>(std::forward<TArgs>(args)...);
  }

  /**
   * Adds a system, as Registry::addSystem() does.
   * @param args what its constructor takes
   * @return the system
   */
  template <typename TSystem, typename... TArgs>
  TSystem& addSystem(TArgs&&... args);

  /**
   * attachObject() for an object made elsewhere (e.g. by a script factory,
   * with its fields already set): binds it to `entity`, then runs its
   * onCreate.
   * @param object the object
   * @param entity its entity
   * @return the object, now the scene's
   */
  GameObject& adoptObject(std::unique_ptr<GameObject> object,
                          const Entity& entity);

  /** The engine's animation clips (facility::Animation). */
  inline facility::Animation animation();

  /** The scene's asset loading (facility::Assets). */
  inline facility::Assets assets();

  /** @return the asset store the scene loads through */
  inline AssetStore& assetStore() const { return m_assetStore; }

  /**
   * Creates a game object bound to an existing entity (e.g. one placed in the
   * editor): the object's entity() is already set when its onCreate runs.
   * @param entity its entity
   * @return the object
   */
  template <typename TObject>
  TObject& attachObject(const Entity& entity);

  /** The game's sound: one-off sounds, music, volumes (facility::Audio). */
  inline facility::Audio audio();

  /** The scene's cameras (facility::Cameras). */
  inline facility::Cameras cameras();

  /** Destroys all the scene's scene data, at once. */
  inline void clearSceneData() { m_registry.clearSceneData(); }

  /** @return a new entity (Registry::createEntity()) */
  Entity createEntity();

  /**
   * Creates a game object bound to no entity, then runs its onCreate.
   * @param args what its constructor takes
   * @return the object
   */
  template <typename TObject, typename... TArgs>
  TObject& createObject(TArgs&&... args);

  /** Debug drawing, in development builds only (facility::DebugDraw). */
  inline facility::DebugDraw debugDraw();

  /**
   * Runs inside the debug ImGui frame (debug builds only), so a scene can add
   * game-specific debug controls (onDebugUI()).
   */
  inline void debugUI() { onDebugUI(); }

  /** The scene's marks on its surfaces (facility::Decals). */
  inline facility::Decals decals();

  /** Deformable ground (facility::Deformation). */
  inline facility::Deformation deformation();

  /**
   * What destroying `entities` would destroy besides them: the sources of
   * `delete`-policy relationships pointing at them, transitively
   * (Registry::deletedWith()). For a tool's confirmation before a delete.
   * @param entities what is to be destroyed
   * @param out what goes with them (cleared first)
   */
  void deletedWith(const std::vector<Entity>& entities,
                   std::vector<Entity>& out);

  /**
   * Destroys an entity and everything below it (at the next flush).
   * @param entity the entity
   */
  void destroyBranch(const Entity& entity);

  /**
   * Destroys an entity (at the next flush). Its children become roots; use
   * destroyBranch() to take them with it.
   * @param entity the entity
   */
  void destroyEntity(const Entity& entity);

  /**
   * Destroy a game object and its entity (if it has one). It gets no more
   * calls; once the frame's updates, input or contacts are done (at once,
   * outside them) its onDestroy runs and it's deleted. Null, or an object
   * already destroyed, is ignored.
   */
  void destroyObject(GameObject* object);

  /**
   * Destroy every game object (their onDestroy runs), e.g. as the scene
   * ends; SceneManager does this before deleting a scene.
   */
  void destroyObjects();

  /** @return every living entity, in id order */
  inline std::vector<Entity> entities() { return m_registry.entities(); }

  /**
   * The scene's event queues (Registry::events()): send what one system tells
   * others with events().send(E{...}); read it through a reader made once
   * (an object's onCreate) and kept. Each frame's events start after the
   * flush, before the systems update.
   * @return the events
   */
  inline Events& events() { return m_registry.events(); }

  /**
   * @param name a name (NameComponent)
   * @return every entity with this name, parents before children
   */
  std::vector<Entity> findEntities(std::string_view name);

  /**
   * The first entity with this name (NameComponent), parents before children.
   * A path such as "Town/House/Door" starts from a root entity's name and
   * follows children's names down.
   * @param nameOrPath a name or a path
   * @return the entity; invalid if there's none
   */
  Entity findEntity(std::string_view nameOrPath);

  /**
   * Every object of a type (or derived from it), in the order made. Objects
   * destroyed this frame aren't found.
   * @return the objects
   */
  template <typename TObject>
  std::vector<TObject*> findObjects() const;

  /**
   * Applies pending entity creation and destruction now instead of at the
   * start of the next update (e.g. after an editor replaces the scene's
   * contents). Game objects on entities it destroys are destroyed too.
   */
  void flushEntities();

  /**
   * Calls fn(Service&) for each service, in the order they were added (debug
   * tooling: enable/disable, inspect).
   * @param fn what to call
   */
  template <typename Fn>
  void forEachService(Fn&& fn)
  {
    m_registry.forEachService(std::forward<Fn>(fn));
  }

  /**
   * Calls fn(System&) for each system, in the order they were added (debug
   * tooling: enable/disable, inspect).
   * @param fn what to call
   */
  template <typename Fn>
  void forEachSystem(Fn&& fn)
  {
    m_registry.forEachSystem(std::forward<Fn>(fn));
  }

  /**
   * @param id an entity's id
   * @return the living entity with this id, or an invalid one
   */
  Entity getEntity(Entity::EntityId id);

  /**
   * The handle of the entity a view refers to, for code that means to change
   * an entity it reached (a relationship's other side, a raycast's hit):
   * Registry::getEntity(const EntityView&).
   * @param view the view
   * @return its handle, or an invalid one when the view isn't valid here
   */
  Entity getEntity(const EntityView& view);

  /**
   * The system that is a TSystem, for hosts and tools: one missing is a fatal
   * error (Registry::getSystem()). Game code uses the facilities.
   * @return the system
   */
  template <typename TSystem>
  TSystem& getSystem() const;

  /** The scene's rendering (facility::Graphics). */
  inline facility::Graphics graphics();

  /** @return whether a system that is a TSystem is in the scene */
  template <typename TSystem>
  bool hasSystem() const;

  /**
   * The flushed, living entities with a reflected component type, in id
   * order: query<T>() for a type known only at run time (tools that work
   * from reflection, as Unity's FindObjectsOfType(Type)).
   * @param type the component's reflected type
   * @return its query list, read-only; empty for a type that isn't a
   *         component
   */
  const std::vector<Entity>& holdersOf(const reflect::TypeInfo& type);

  /** @return its id among the SceneManager's scenes */
  SceneId id() const;

  /** The scene's background jobs (facility::Jobs). */
  inline facility::Jobs jobs();

  /** The scene's meshes (facility::Meshes). */
  inline facility::Meshes meshes();

  /** @return its name */
  const std::string& name() const;

  /** The scene's navigation (facility::Navigation). */
  inline facility::Navigation navigation();

  /**
   * Tells the game objects on both entities that a physics contact began or
   * ended (their onCollision/onTrigger Enter/Exit). Called by the scene's
   * physics, not by game code.
   * @param contact the contact
   * @param begun whether it began (else it ended)
   */
  void notifyContact(const Contact3D& contact, bool begun);

  /**
   * notifyContact() of a 2D game's contact (onCollision/onTrigger
   * Enter2D/Exit2D).
   * @param contact the contact
   * @param begun whether it began (else it ended)
   */
  void notifyContact(const Contact2D& contact, bool begun);

  /** The scene's particle effects: one-off bursts (facility::Particles). */
  inline facility::Particles particles();

  /** The scene's 3D physics (facility::Physics3D). */
  inline facility::Physics3D physics();

  /** Prefab copies made as the game runs (facility::Prefabs). */
  inline facility::Prefabs prefabs();

  /**
   * Every living entity, parents before children, roots and siblings in id
   * order (the order scenes save in), each with its parent's place in the
   * list: hierarchy::preorder() of the scene's registry. Rebuilt only after
   * the hierarchy or the set of entities changed, in place by the first call
   * after, so while iterating it, call nothing that may call preorder() (a
   * save, findEntity). Main thread only.
   * @return the index
   */
  inline const std::vector<HierarchyLinks::Placed>& preorder()
  {
    return m_registry.preorder();
  }

  /**
   * The frame's input: filterInput(), then each game object (without the
   * keys claimed by input contexts that outrank its own: see
   * InputContextComponent), then onProcessInput().
   * @param input the frame's input
   */
  void processInput(const sfs::Input& input);

  /**
   * The flushed, living entities that match these terms (components, one
   * Any<...> group, With<...> and Excluding<...> groups), in id order: a
   * view of the registry's shared list, kept up to date, whose rows unpack
   * the terms' components (Registry::query()). To add or remove these component
   * types while going through it, go through a copy.
   * @return a view of the shared list, read-only
   */
  template <typename... TTerms>
  QueryView<TTerms...> query()
  {
    return m_registry.query<TTerms...>();
  }

  /** Destroys the scene's T, a type marked [[sfs::scene_data]], at once. */
  template <typename T>
  void removeSceneData()
  {
    m_registry.removeSceneData<T>();
  }

  /**
   * Destroys the scene's data of a reflected scene data type; nothing when
   * it has none or the type isn't scene data.
   * @param type the reflected type
   */
  void removeSceneData(const reflect::TypeInfo& type);

  /** Removes and destroys every system that is a TSystem. */
  template <typename TSystem>
  void removeSystem();

  /**
   * The render phase: each enabled system's render(), in the order they were
   * added (the transform pass first), then onRender(). Nothing in it should
   * write a TransformComponent: what's drawn reads the world matrices the
   * pass cached.
   */
  void render();

  /**
   * The root entities (those with no parent), in id order: hierarchy::roots()
   * of the scene's registry.
   * @return a range of Entity, read from the registry as it goes
   */
  inline hierarchy::RootRange roots() { return hierarchy::roots(m_registry); }

  /** The game's saves: reflected structs kept between runs (facility::Saves).
   */
  inline facility::Saves saves();

  /**
   * The scene's one T, a type marked [[sfs::scene_data]] (a match's scoreboard,
   * the weather), in constant time: Registry::sceneData().
   * @return it, or null when the scene has none
   */
  template <typename T>
  T* sceneData()
  {
    return m_registry.sceneData<T>();
  }

  /**
   * The scene's data of a reflected scene data type: sceneData<T>() for a type
   * known only at run time (the editor, the scene file).
   * @param type the reflected type
   * @return it, or null when the scene has none or the type isn't scene
   *         data
   */
  void* sceneDataOf(const reflect::TypeInfo& type);

  /** The scene's clocks: game and real time, frames, pace (facility::Time). */
  inline facility::Time time() const;

  /**
   * @return the first object of a type (or derived from it) not destroyed,
   *         in the order made; null if there's none
   */
  template <typename TObject>
  TObject* tryFindObject() const;

  /**
   * The game this scene runs in, to quit, switch scenes or change the
   * window. A game or the editor always runs its scenes in one; a tool or
   * test may not.
   * @return the game; null in tools and tests
   */
  inline Game* tryGame() const { return m_game; }

  /**
   * The system that is a TSystem, or null when there's none (for getSystem
   * that's a fatal error). Lookups are for hosts and tools: game code uses
   * the facilities (physics(), navigation(), ...), never a lookup.
   * @return the system, or null
   */
  template <typename TSystem>
  TSystem* tryGetSystem() const;

  /**
   * The backend's renderer, which render systems and modules draw through.
   * @return it; null without one (a tool or test with no GPU)
   */
  inline IRenderer* tryRenderer() const { return m_renderer; }

  /**
   * A frame: the flush, the jobs' frame boundary (JobSystem::deliver(): in
   * a lockstep run, the last frame's jobs delivered), the events' frame
   * boundary (Events::update()), the
   * clock's frame (StepClock::beginFrame(): fixed when the game's frame time
   * is), the systems (in game time: see Registry::setTimeScale() and
   * System::TimeStep), then the game objects and onUpdate() (real time:
   * they're the player's, input and cameras), then the systems' lateUpdate().
   * @param deltaTime the frame's real time, in seconds
   */
  void update(double deltaTime);

protected:
  friend class SceneManager;

  /**
   * First, before any object sees the frame's input: a chance to take some
   * of it (a scene's UI, clicks on it).
   * @param input the frame's input, to take from
   */
  inline virtual void filterInput(Input& input) {}
  /** A scene's own debug controls, in the debug ImGui frame (debugUI()). */
  inline virtual void onDebugUI() {}
  /** The SceneManager made it the current scene. */
  inline virtual void onEnter() {}
  /** The SceneManager made another scene the current one. */
  inline virtual void onExit() {}
  /** Once, as the SceneManager makes it. */
  inline virtual void onInit() {}
  /**
   * The frame's input, after the game objects have had it.
   * @param input the frame's input (what filterInput() left)
   */
  inline virtual void onProcessInput(const Input& input) {}
  /** After the systems' render(), in the render phase. */
  inline virtual void onRender() {}
  /**
   * After the game objects' onUpdate(), before the systems' lateUpdate().
   * @param deltaTime the frame's real time
   */
  inline virtual void onUpdate(double deltaTime) {}

private:
  // An active input context's keys, as read before input is handed out.
  struct KeyClaim
  {
    std::vector<Key> keys;
    Entity owner;
    int priority = 0;
  };

  // While game objects are being called (an update, input, contacts):
  // objects destroyed meanwhile are only marked, and deleted after.
  struct ObjectCalls
  {
    inline explicit ObjectCalls(Scene& scene) : scene(scene)
    {
      ++scene.m_objectCalls;
    }
    inline ~ObjectCalls() { --scene.m_objectCalls; }

    Scene& scene;
  };

  // The active input contexts' claims, into m_keyClaims (its first
  // m_keyClaimCount), logging an unknown key name once a context.
  void claimKeys();
  // Runs a new object's onCreate, as a call to it (so it isn't deleted under
  // itself), owning the event handles it makes there.
  void create(GameObject& object);
  // Run the destroyed objects' onDestroy and delete them, if no object calls
  // are under way.
  void deleteDestroyedObjects();
  // Mark the objects whose entities have been destroyed (and flushed).
  void destroyObjectsOfDeadEntities();
  // Whether an entity's name (NameComponent) is this.
  static bool named(const Entity& entity, std::string_view name);
  // update()'s systems, objects and onUpdate.
  void updateObjects(double deltaTime);

  // Constructor-injected by SceneManager.
  AssetStore& m_assetStore;
  // Set by SceneManager.
  Game* m_game = nullptr;
  std::vector<std::unique_ptr<GameObject>> m_gameObjects;
  SceneId m_id = 0;
  // Its background jobs; stopped before the registry goes (~Scene()).
  JobSystem m_jobs;
  // How many of m_keyClaims this frame's input has.
  std::size_t m_keyClaimCount = 0;
  // processInput()'s claims, kept (their key lists too) from frame to frame.
  std::vector<KeyClaim> m_keyClaims;
  std::string m_name;
  int m_objectCalls = 0;
  // Some in m_gameObjects are destroyed.
  bool m_objectsDestroyed = false;
  Registry m_registry;
  // Constructor-injected by SceneManager; null where there's no renderer.
  IRenderer* m_renderer = nullptr;
};

template <typename TObject, typename... TArgs>
TObject& Scene::createObject(TArgs&&... args)
{
  auto object = std::make_unique<TObject>(std::forward<TArgs>(args)...);
  TObject& ref = *object;

  static_cast<GameObject&>(ref).m_scene = this;
  m_gameObjects.push_back(std::move(object));
  create(ref);
  return ref;
}

template <typename TObject>
TObject& Scene::attachObject(const Entity& entity)
{
  return static_cast<TObject&>(
      adoptObject(std::make_unique<TObject>(), entity));
}

template <typename TObject>
std::vector<TObject*> Scene::findObjects() const
{
  std::vector<TObject*> found;

  for (auto& object : m_gameObjects)
    if (auto casted = dynamic_cast<TObject*>(object.get());
        casted && !object->destroyed())
      found.push_back(casted);

  return found;
}

template <typename TObject>
TObject* Scene::tryFindObject() const
{
  for (auto& object : m_gameObjects)
  {
    if (auto casted = dynamic_cast<TObject*>(object.get());
        casted && !object->destroyed())
      return casted;
  }

  return nullptr;
}

template <typename TSystem, typename... TArgs>
TSystem& Scene::addSystem(TArgs&&... args)
{
  return m_registry.addSystem<TSystem>(std::forward<TArgs>(args)...);
}

template <typename TSystem>
void Scene::removeSystem()
{
  m_registry.removeSystem<TSystem>();
}

template <typename TSystem>
TSystem* Scene::tryGetSystem() const
{
  return m_registry.tryGetSystem<TSystem>();
}

template <typename TSystem>
bool Scene::hasSystem() const
{
  return m_registry.hasSystem<TSystem>();
}

template <typename TSystem>
TSystem& Scene::getSystem() const
{
  return m_registry.getSystem<TSystem>();
}

} // namespace sfs
