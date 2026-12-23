#pragma once

#include "engine/core/ecs/component.h"
#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/ecs/query.h"
#include "engine/core/events/eventVerbs.h"

#include <cstddef>
#include <functional>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

namespace detail
{

/**
 * TSystem's lookup id from systemTypeId(). Two system types must not share a
 * qualified name, as two component types must not: the id comes from the
 * name, so they would share one. Local classes of the same name in one
 * function, or anonymous-namespace classes in different files, would.
 * @return its id
 */
template <typename TSystem>
int systemLookupId()
{
  return moduleTypeId<TSystem, &systemTypeId>();
}

} // namespace detail

/**
 * A system: the logic that updates entities from their components. It works
 * on the entities its registered terms list (getEntities()), reacts as other
 * kinds join and leave (observe()), and talks to other systems through
 * events with what it inherits from EventVerbs: send() and send(key, event),
 * the handlers it registers in create() (events().on<E>()), which run
 * before its update(), and the consumers and requesters it makes there
 * (consumer<E>(), requester<R>()). It reaches the
 * engine's features through its facilities (physics(), navigation(), ...:
 * docs/runtime/facilities), never by looking another system up.
 */
class System : public EventVerbs
{
public:
  /**
   * How the scene's game time (time().timeScale()) reaches update().
   * Stepped, the default: game time, in steps no longer than the registry's
   * longest step (several a frame when the game runs fast), so what steers,
   * follows a path or meets other moving things does the same at any speed.
   * Frame: a frame's game time in one step (what only adds time up, or costs
   * too much to run more than once a frame). Real: real time, whatever the
   * time scale (rendering, cameras).
   */
  enum class TimeStep
  {
    Stepped,
    Frame,
    Real
  };

  /** A system with no terms, its time step Stepped; create() sets it up. */
  System() = default;
  /** Its own state goes; the registry has stopped following it. */
  virtual ~System() = default;

  /** @return what an entity must match to be one of getEntities() */
  const QuerySignature& getComponentSignature() const;

  /**
   * The entities this system works on: the living, flushed entities that
   * match the terms it registered (registerComponent()), in id order, as a
   * view of the registry's shared list for that signature
   * (Registry::query()), so the system keeps no copy. With terms, its rows
   * unpack them: getEntities<Entities>() for the system's own
   * `using Entities = sfs::Query<...>`, getEntities<Health, Motion>() for
   * fewer. The terms must be implied by what the system registered (every
   * entity it lists matches them); otherwise it logs an error once and gives
   * an empty view. Empty until the system is added to a registry. The list
   * changes as entities join and leave: to add or remove these component
   * types while going through it, go through a copy.
   * @return a view of the list, read-only
   */
  template <typename... TTerms>
  QueryView<TTerms...> getEntities() const;

  /**
   * Whether it only presents: what it does is only seen or heard (drawing,
   * effects, sound, posing meshes for the eye), and nothing else reads what it
   * writes. A registry that presents nothing (a headless run,
   * Registry::setPresenting()) leaves presentation systems out: they're made
   * but never created, attached or run, as Unity's server worlds leave out
   * the presentation group and a dedicated server never ticks what only
   * draws. Gameplay, the log and the state trace must never depend on one.
   * @return true for a presentation system (false by default)
   */
  inline virtual bool presentation() const { return false; }

  /**
   * Sets how the scene's time reaches update(), in create().
   * @param step the time step (see TimeStep)
   */
  inline void setTimeStep(TimeStep step) { m_timeStep = step; }

  /**
   * UI-agnostic descriptors for a system's debug settings, surfaced by the
   * debug panel the same way render modules expose theirs.
   * @return its settings (none, by default)
   */
  virtual std::vector<ModuleSetting> settings() { return {}; }

  /** @return how the scene's time reaches update() */
  inline TimeStep timeStep() const { return m_timeStep; }

protected:
  /** A callback observe() calls with the entity joining or leaving. */
  using EntityCallback = std::function<void(const Entity&)>;

  /** The engine's animation clips (facility::Animation). */
  inline facility::Animation animation() const;
  /** The scene's asset loading (facility::Assets). */
  inline facility::Assets assets() const;
  /** The game's sound: one-off sounds, music, volumes (facility::Audio). */
  inline facility::Audio audio() const;
  /** The scene's cameras (facility::Cameras). */
  inline facility::Cameras cameras() const;
  /**
   * Sets the system up, once, when it's added to a registry, with its
   * registry set: registers components and observers, sets its time step,
   * builds what it builds once. The constructor only initialises members.
   */
  virtual void create() {}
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
  /**
   * Runs once a frame after every game object's onUpdate() (Unity's
   * LateUpdate): for what must follow what the objects did, such as a camera
   * kept clear of walls after a script has moved it. A Scene calls it on its
   * enabled systems in the order they were added, after the scene's own
   * onUpdate(). A Real system gets the frame's real time; Stepped and Frame
   * ones the frame's game time, in one step.
   * @param deltaTime the frame's time, as above
   */
  virtual void lateUpdate(double deltaTime) {}
  /** The scene's meshes (facility::Meshes). */
  inline facility::Meshes meshes() const;
  /** The scene's navigation (facility::Navigation). */
  inline facility::Navigation navigation() const;
  /**
   * Reacts as another kind of entity, those matching TTerms (components and
   * filter groups, as Registry::query() takes them), joins or leaves (set
   * something up for a new wheel, release it as it goes), with the same
   * timing as onEntityAdded() and onEntityRemoved(). Read the list itself
   * with registry->query<TTerms...>(). Call it where the components are
   * registered, in create(). Only use it where a reaction is needed; to just
   * read a list, query it.
   * @param added called as one joins, e.g.
   *   `[this](const sfs::Entity& wheel) { setUpWheel(wheel); }`
   * @param removed called as one leaves (none: nothing to release)
   */
  template <typename... TTerms>
  void observe(EntityCallback added, EntityCallback removed = {});
  /**
   * One of this system's entities (getEntities()) joined (onEntityAdded) or
   * left (onEntityRemoved). It joins when it is flushed (a new entity), gains
   * a component, or is already there when the system is added; it leaves when
   * it loses a component or is destroyed (at the flush). Joining, it has all
   * the registered components. Leaving, it is still alive with its other
   * components (a destroyed one still has them all; one that lost a component
   * no longer has that one). For one change, every list is updated first,
   * then the systems are told in registration order and, within a system,
   * these hooks first, then its observe() callbacks in the order they were
   * declared. With an Excluding<...> term, gaining an excluded component
   * makes it leave (it already has that one) and losing it makes it join.
   * Keep them to the system's own state and that entity: a hook may add a
   * component to the entity joining, or remove one from an entity leaving
   * because it lost a component (not from one being destroyed: it still has
   * them all, and the flush removes them). Such a change updates the lists
   * naming that component then and there. Don't add or remove other
   * entities' components, entities or systems from here.
   * @param entity the entity joining or leaving
   */
  virtual void onEntityAdded(const Entity& entity) {}
  /** See onEntityAdded(). */
  virtual void onEntityRemoved(const Entity& entity) {}
  /** The scene's particle effects: one-off bursts (facility::Particles). */
  inline facility::Particles particles() const;
  /** The scene's 3D physics (facility::Physics3D). */
  inline facility::Physics3D physics() const;
  /** Prefab copies made as the game runs (facility::Prefabs). */
  inline facility::Prefabs prefabs() const;
  /**
   * Adds a term to what an entity needs to be one of this system's entities
   * (getEntities(), onEntityAdded()), as Registry::query() takes them: a
   * component it must have, an Any<...> group it must have one of (one group
   * per system: a second is logged and ignored), a With<...> group it must
   * have all of, an Excluding<...> group it must have none of, or a
   * Query<...> list of these, added one by one. Registering binds nothing, so
   * a With group written here is its components registered plainly; it
   * belongs in a Query list that getEntities<...>() also goes through.
   * Call it in create(). A system with more than a couple of terms names
   * them once, `using Entities = sfs::Query<...>;`, registers
   * registerComponent<Entities>() and goes through getEntities<Entities>().
   */
  template <typename TTerm>
  void registerComponent();
  /**
   * Draws, once a frame in the scene's render phase, in the order the systems
   * were added (the transform pass first). Nothing it does should write a
   * TransformComponent.
   */
  virtual void render() {}
  /** The game's saves: reflected structs kept between runs (facility::Saves).
   */
  inline facility::Saves saves() const;
  /** The scene's clocks: game and real time, frames, pace (facility::Time). */
  inline facility::Time time() const;
  /**
   * Updates its entities, once a step (Stepped) or a frame (Frame, Real),
   * after its event handlers have run.
   * @param deltaTime the step's or the frame's time (see TimeStep)
   */
  virtual void update(double deltaTime) {}

  /** The registry it's in, set as it's added (before create()). */
  Registry* registry = nullptr;

private:
  struct Observer
  {
    QuerySignature signature;
    EntityCallback added;
    EntityCallback removed;
  };
  friend class Registry;
  friend class Scene;

  // Adds an observer; if the system is already in a registry, it follows it
  // from now on (told of the entities already there).
  void addObserver(const QuerySignature& signature,
                   EntityCallback added,
                   EntityCallback removed);
  // How many lists it follows (its entities, then each observer's) and the
  // signature of list `index` (0: the registered entities, k: observer k-1).
  std::size_t listCount() const { return 1 + m_observers.size(); }
  // registerComponent() of each of a Query list's terms (the pointer only
  // carries the type).
  template <typename... TTerms>
  void registerEach(const Query<TTerms...>*)
  {
    (registerComponent<TTerms>(), ...);
  }
  void setRegistry(Registry* registry) { this->registry = registry; }
  const QuerySignature& signatureOf(std::size_t index) const;
  // List `index` gained or lost an entity: the hook or callback for it.
  void tellJoined(std::size_t index, const Entity& entity);
  void tellLeft(std::size_t index, const Entity& entity);
  // A registerComponent() after the system was added to a registry: logged,
  // as it can't change the list it already follows.
  void warnLateRegister() const;
  // getEntities<...>() asked for terms the registered ones don't imply (the
  // type key of the first it can't vouch for): logged.
  void warnNotImplied(std::string_view termKey) const;
  // A registerComponent() of a second Any<...> group (its type key, from
  // detail::componentTypeKey()): logged and ignored.
  void warnSecondAny(std::string_view groupKey) const;

  // The registry's query list for m_signature, then for each observer, set
  // when the system is added to a registry.
  std::vector<const detail::QueryList*> m_lists;
  // In declaration order.
  std::vector<Observer> m_observers;
  // What registerComponent() registered.
  QuerySignature m_signature;
  TimeStep m_timeStep = TimeStep::Stepped;
};

template <typename TTerm>
void System::registerComponent()
{
  if (!m_lists.empty())
  {
    warnLateRegister();
    return;
  }

  if constexpr (detail::isQueryList<TTerm>)
  {
    static_assert(detail::QueryTerm<TTerm>::anyGroups <= 1,
                  "an sfs::Query list takes at most one sfs::Any<...> group");
    registerEach(static_cast<const TTerm*>(nullptr));
  }
  else if (detail::QueryTerm<TTerm>::anyGroups > 0 && m_signature.any.any())
    warnSecondAny(detail::componentTypeKey<TTerm>());
  else
    detail::QueryTerm<TTerm>::addTo(m_signature);
}

template <typename... TTerms>
void System::observe(EntityCallback added, EntityCallback removed)
{
  addObserver(detail::makeQuerySignature<TTerms...>(),
              std::move(added),
              std::move(removed));
}

} // namespace sfs
