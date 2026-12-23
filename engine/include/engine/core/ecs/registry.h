#pragma once

// Registry owns all ECS state: entity ids/generations, component pools, and the
// systems. It is directly constructable, so engine-core can drive the ECS
// headless (tools, tests, or a host that brings its own rendering) with no
// dependency on the runtime.
//
// In a Scene-based game, code does not handle the Registry directly: entities
// are spawned and queried through Scene (createEntity, addSystem, getSystem,
// ...) and components are mutated through Entity (addComponent, ...); a System
// subclass reaches it through the protected `registry` pointer it inherits.
// Scene owns a Registry by value and keeps it private, so that routing holds
// even though this header is visible to client translation units: Entity/Scene
// expose template methods (addComponent<T>, addSystem<T>) that clients
// instantiate over their own types, so the definition must be visible wherever
// those instantiations happen.

#include "engine/core/ecs/component.h"
#include "engine/core/ecs/componentFamily.h"
#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/hierarchyLinks.h"
#include "engine/core/ecs/links.h"
#include "engine/core/ecs/pool.h"
#include "engine/core/ecs/query.h"
#include "engine/core/ecs/relationTraits.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/stepClock.h"
#include "engine/core/ecs/system.h"
#include "engine/core/events/events.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <set>
#include <source_location>
#include <string>
#include <string_view>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <vector>

namespace sfs
{

namespace hierarchy
{
bool setParent(Entity child, const Entity& parent);
}

namespace detail
{
struct SceneDataAccess;
}

class Registry
{
public:
  /**
   * An empty registry (no entities, systems or services) holding one of
   * every scene data type registered (reflect::types(): each type marked
   * [[sfs::scene_data]] that sfs-codegen registered), at its defaults.
   */
  Registry();
  /**
   * Destroys the services first, in the order they were added, then the
   * systems, while every entity, component, query and the events still
   * exist, so a destructor can read the world it leaves (as Unity's
   * OnDestroy and Unreal's EndPlay do) and a service's workers are joined
   * before anything they answer through goes. The rest goes after.
   */
  ~Registry();

  /**
   * Makes an entity, with no components. It joins the lists (queries, the
   * systems' entities) at the next flush (flushEntities()).
   * @return its handle
   */
  Entity createEntity();

  /**
   * A handle to the living entity with this id.
   * @return it, or an invalid entity if no living entity has the id
   */
  Entity getEntity(Entity::EntityId id)
  {
    if (id >= m_generations.size() || !alive(id))
      return {};

    Entity entity{id, m_generations[id], m_entityDebugIds[id]};
    entity.setRegistry(this);
    return entity;
  }

  /**
   * The handle of the entity a view refers to, for code holding the registry
   * (a System) that means to change an entity it reached: a relationship's
   * other side, a raycast's hit. Checked as the view is.
   * @param view the view
   * @return its handle, or an invalid one when the view isn't valid in this
   *         registry
   */
  Entity getEntity(const EntityView& view);

  /**
   * Destroys an entity at the next flush (flushEntities()); its children
   * become roots. A handle that isn't valid is ignored.
   * @param entity the entity
   */
  void destroyEntity(const Entity& entity);

  /**
   * Whether the handle is to a living entity of this registry: its id is in
   * use (not destroyed and flushed) by the same generation. One load and one
   * compare: a free id's generation carries DEAD, which no handle has.
   * @param entity the handle, of this registry
   * @return whether it refers to a living entity
   */
  bool isValid(const Entity& entity) const
  {
    const Entity::EntityId id = entity.getId();
    return id < m_generations.size() &&
           m_generations[id] == entity.getGeneration();
  }

  /**
   * The TComponent of a living entity, by id, in one lookup and with no
   * liveness check: for engine walks over ids that are known to be alive
   * (the links, the preorder index, a query list). Where that isn't known,
   * use the checked getComponent() and hasComponent(). It agrees with
   * hasComponent(), in hooks run while the component is removed too. Debug
   * builds check the id is alive, log an error and give null when it isn't.
   * @param id a living entity's id
   * @return its component, or null if it has none
   */
  template <typename TComponent>
  TComponent* find(Entity::EntityId id)
  {
    return finder<TComponent>()(id);
  }

  /**
   * find<TComponent>() for many ids in a row, as a pass over a list does:
   * the component type's storage is looked up once, when it's made. Make it
   * where the loop starts and keep it no longer: it misses a component type
   * first used after it was made. A Finder of a const TComponent reads
   * TComponent's storage and gives const.
   */
  template <typename TComponent>
  class Finder
  {
  public:
    /** One that finds nothing, for an empty list's loop. */
    Finder() = default;
    /**
     * A Finder over a registry's storage of TComponent: its pool, or its
     * family's members when other components derive from it.
     */
    explicit Finder(Registry& registry)
        : m_registry(&registry), m_componentId(static_cast<std::size_t>(
                                     Component<TComponent>::getId()))
    {
      if (registry.isExtended(m_componentId))
        m_members = registry.membersOf(m_componentId);
      else
        m_pool = registry.poolOf<TComponent>();
    }

    /**
     * The TComponent of the living entity `id`, which is known to have one
     * (a query row's required term): its slot, with no test.
     * @param id a living entity's id that holds a TComponent
     * @return its component
     */
    TComponent& held(Entity::EntityId id) const
    {
      return m_pool ? m_pool->get(id)
                    : *detail::memberAs<TComponent>((*m_members)[id]);
    }

    /**
     * The TComponent of the living entity `id`, as find() gives it.
     * @param id a living entity's id
     * @return its component, or null if it has none
     */
    TComponent* operator()(Entity::EntityId id) const
    {
#ifndef NDEBUG
      if (id >= m_registry->m_generations.size() || !m_registry->alive(id))
      {
        m_registry->findOnDead(id, detail::componentTypeKey<TComponent>());
        return nullptr;
      }
#endif
      // Bounded, so even a wrong id gives null rather than a stray read.
      const std::vector<Signature>& signatures =
          m_registry->m_entityComponentSignatures;

      if (id >= signatures.size() || !signatures[id].test(m_componentId))
        return nullptr;

      if (m_pool)
        return &m_pool->get(id);

      return m_members ? detail::memberAs<TComponent>((*m_members)[id])
                       : nullptr;
    }

  private:
    const Registry* m_registry = nullptr;
    Pool<std::remove_cv_t<TComponent>>* m_pool = nullptr;
    const std::vector<void*>* m_members = nullptr;
    std::size_t m_componentId = 0;
  };

  /** A Finder for TComponent (see find()), for a loop over living ids. */
  template <typename TComponent>
  Finder<TComponent> finder()
  {
    return Finder<TComponent>(*this);
  }

  /**
   * Whether the living entity `id` matches a query's terms, as its list
   * would (the typed hierarchy walks and Entity::matches() test with it).
   * @param id a living entity's id
   * @param signature the terms' canonical signature
   * @return whether its components match
   */
  bool matches(Entity::EntityId id, const QuerySignature& signature) const
  {
    return id < m_entityComponentSignatures.size() &&
           signature.matches(m_entityComponentSignatures[id]);
  }

  /** Every living entity, in id order. */
  std::vector<Entity> entities();

  /**
   * Carries out the entities made and destroyed since the last flush: the
   * new ones join the lists, the destroyed ones leave them and go (with the
   * sources of their `delete`-policy relationships). The scene calls it as
   * each frame starts.
   */
  void flushEntities();

  /**
   * The parent/child links of the entities, by id (see hierarchy.h, which
   * reads them). Only hierarchy::setParent and the flush that removes an
   * entity change them.
   */
  const HierarchyLinks& links() const { return m_links; }

  /**
   * Every living entity, parents before children, roots and siblings in id
   * order (HierarchyLinks::preorder). It's rebuilt first if a link changed or
   * an entity was created or removed since it was last built: O(entities)
   * then, and a read otherwise. The first call after such a change rewrites
   * it in place, so while iterating it, call nothing that may call
   * preorder() (a save, findEntity). Main thread only.
   * @return the index
   */
  const std::vector<HierarchyLinks::Placed>& preorder();

  /**
   * Gives the entity a TComponent made from `args`, replacing one it has. On
   * a handle that isn't valid it logs an error and adds nothing.
   */
  template <typename TComponent, typename... TArgs>
  void addComponent(const Entity& entity, TArgs&&... args)
  {
    add<TComponent>("addComponent", entity, std::forward<TArgs>(args)...);
  }

  /** Takes the entity's TComponent away; nothing if it has none. */
  template <typename TComponent>
  void removeComponent(const Entity& entity);

  /**
   * Gives `source` relationship R to `target` (Entity::addRelation()).
   * @return whether the source now has (R, target)
   */
  template <typename R, typename... TArgs>
  bool
  addRelation(const Entity& source, const EntityView& target, TArgs&&... args);

  /** Takes `source`'s relationship R away (Entity::removeRelation()). */
  template <typename R>
  void removeRelation(const Entity& source);

  /**
   * Takes the relationship whose component id is `relation` away from
   * `source`, as removeRelation<R>() does, for code that knows R only by id
   * (reflection, the editor).
   * @param source the source
   * @param relation R's component id
   */
  void removeRelation(const Entity& source, std::size_t relation);

  /**
   * Takes `entity` out of relationship R at both ends: its own R goes (as
   * removeRelation<R>()), then every source pointing at it loses R, in id
   * order, each with its removal hooks. Nothing for an entity that isn't
   * valid here.
   * @param entity the entity
   */
  template <typename R>
  void clearRelations(const Entity& entity);

  /**
   * clearRelations<R>() for code that knows R only by id.
   * @param entity the entity
   * @param relation R's component id
   */
  void clearRelations(const Entity& entity, std::size_t relation);

  /**
   * What destroying `entities` would destroy besides them: the sources of
   * `delete`-policy relationships that point at them, and at those in turn,
   * each once, in the order found. For a tool's confirmation before a delete.
   * @param entities what is to be destroyed
   * @param out what goes with them (cleared first)
   */
  void deletedWith(const std::vector<Entity>& entities,
                   std::vector<Entity>& out);

  /**
   * Goes up at every change of R's links: added, removed (a retarget is
   * both), and every source a destroyed target loses. For a cache built from
   * R's links, rebuilt when this has moved.
   */
  template <typename R>
  uint64_t relationChanges() const;

  /**
   * The links of the relationship whose component id is `relation`, for the
   * benches' memory report.
   * @param relation R's component id
   * @return its table, or null when R was never used in this registry
   */
  const RelationTable* relationTable(std::size_t relation) const
  {
    return relation < m_relationOf.size() ? m_relationOf[relation] : nullptr;
  }

  /** Whether the handle is valid and its entity has a TComponent. */
  template <typename TComponent>
  bool hasComponent(const Entity& entity) const;

  /**
   * The entity's TComponent, or its component derived from TComponent, in one
   * inline lookup: the handle's check, then the component's slot. In any hook
   * or callback run while a TComponent is being removed (removal hooks, and the
   * joining hooks of lists excluding it) it still gives the component (it's
   * destroyed after them), though hasComponent() and find() say it's gone.
   * @return the component, or null when it has none or the handle isn't
   *         valid
   */
  template <typename TComponent>
  TComponent* getComponent(const Entity& entity)
  {
    if (!isValid(entity))
      return nullptr;

    if (isExtended(static_cast<std::size_t>(Component<TComponent>::getId())))
      return member<TComponent>(entity.getId());

    return stored<TComponent>(entity.getId());
  }

  /**
   * The entity's TComponent itself, never one derived from it: for tools that
   * handle each component type once (the serializer, the Inspector).
   * @return the component, or null when the entity has none of exactly this
   *         type or the handle isn't valid
   */
  template <typename TComponent>
  TComponent* getExactComponent(const Entity& entity)
  {
    return isValid(entity) ? stored<TComponent>(entity.getId()) : nullptr;
  }

  /**
   * Adds a system made from `args`: given the registry, then its create()
   * runs, then it's told of the entities it follows. It updates from the next
   * frame on, after the systems added before it. A presentation system added
   * while nothing's presented (setPresenting()) is left out: made and given
   * back, but never set up, followed, run or found by a lookup.
   * @param args what its constructor takes
   * @return the system
   */
  template <typename TSystem, typename... TArgs>
  TSystem& addSystem(TArgs&&... args);

  /** Removes and destroys every system that is a TSystem. */
  template <typename TSystem>
  void removeSystem();

  /**
   * Whether a system that is a TSystem, of that type or one derived from it,
   * is in the registry.
   * @return true if tryGetSystem<TSystem>() finds one
   */
  template <typename TSystem>
  bool hasSystem() const;

  /**
   * The system that is a TSystem, as tryGetSystem() finds it. One missing is
   * a fatal error naming the type: use tryGetSystem() where it may be absent.
   * @return the system
   */
  template <typename TSystem>
  TSystem& getSystem() const;

  /**
   * The first system, in the order they were added, that is a TSystem: of
   * that type or one derived from it. The answer is remembered by type until a
   * system is added or removed, so a lookup costs the same whatever the
   * number of systems. While the registry is being destroyed there are none.
   *
   * Any thread may look systems up, but systems are added and removed only
   * while no other thread is looking one up: the lookup reads the list of
   * systems. A lookup that overlaps a change anyway remembers nothing.
   * System types must have distinct qualified names (see
   * detail::systemLookupId()); debug builds log a clash. Lookups are for
   * hosts, tools and the facilities: game code reaches engine features
   * through the facilities (docs/runtime/facilities), never a lookup.
   * @return the system, or null if there is none
   */
  template <typename TSystem>
  TSystem* tryGetSystem() const;

  /**
   * Calls fn(System&) for each system, in the order they were added (the
   * scene's frame, debug views, the editor).
   * @param fn what to call
   */
  template <typename Fn>
  void forEachSystem(Fn&& fn);

  /**
   * Adds a service (docs/core/services): made with `args`, given the
   * registry's events, then its create() runs, which makes its handles. It
   * runs from the next runServices() on, whenever its handles have something
   * new.
   * @param args what its constructor takes
   * @return the service
   */
  template <typename TService, typename... TArgs>
  TService& addService(TArgs&&... args);

  /**
   * Calls fn(Service&) for each service, in the order they were added (debug
   * views, the editor).
   * @param fn what to call
   */
  template <typename Fn>
  void forEachService(Fn&& fn);

  /**
   * Runs each enabled service whose event handles have something new: its
   * handlers, with one span each (as a system's run before its update()).
   * Scene::update() calls it at the start of each step, before the systems;
   * a headless host calls it before its systems each step.
   */
  void runServices();

  /**
   * Runs a system's update() as Scene::update() does: its event handles get
   * a new span (what arrived since its last update), its handlers run with
   * it, then the call. A headless host runs its systems through this.
   * @param system a system of this registry
   * @param deltaTime the time its update is given
   */
  void updateSystem(System& system, double deltaTime);

  /**
   * Runs a system's lateUpdate() as Scene::update() does, with a new span
   * for its event handles (its handlers run only before update()).
   * @param system a system of this registry
   * @param deltaTime the time its lateUpdate is given
   */
  void lateUpdateSystem(System& system, double deltaTime);

  /**
   * The registry's clocks and how its frames are stepped, read through the
   * `time()` facility (StepClock).
   * @return its clock
   */
  inline const StepClock& clock() const { return m_clock; }

  /**
   * How fast the systems' time runs against real time
   * (StepClock::setTimeScale()).
   * @param scale the time scale (below 0: 0)
   */
  inline void setTimeScale(double scale) { m_clock.setTimeScale(scale); }

  /**
   * The longest step a Stepped system takes, and the most steps a frame
   * (StepClock::setMaxTimeStep()).
   * @param seconds the longest step, in game seconds (0: a frame's)
   * @param mostSteps the most steps a frame
   */
  inline void setMaxTimeStep(double seconds, int mostSteps = 16)
  {
    m_clock.setMaxTimeStep(seconds, mostSteps);
  }

  /** @return whether what the registry's scene shows is seen (setPresenting())
   */
  inline bool presenting() const { return m_presenting; }

  /** @param paused whether the game is paused (StepClock::paused()) */
  inline void setPaused(bool paused) { m_clock.setPaused(paused); }

  /**
   * Whether what the registry's scene shows is seen (as it starts: yes). A
   * host that shows nothing (a headless run) says so before it adds any
   * system: from then on a presentation system (System::presentation()) is
   * left out as it's added, made but never set up, followed or run.
   * @param presenting whether it's seen
   */
  inline void setPresenting(bool presenting) { m_presenting = presenting; }

  /**
   * Goes up whenever an entity gains or loses a TComponent (one destroyed
   * included), so a system can keep a list of the entities that have one and
   * look again only when this has moved. Changing a component's values
   * doesn't count.
   */
  template <typename TComponent>
  uint64_t componentChanges() const;

  /**
   * The registry's one T, a type marked [[sfs::scene_data]]: data the scene
   * holds one of, apart from every entity (a match's scoreboard, the
   * weather). Every registered scene data type always exists (Registry()),
   * so code relies on it rather than checking for it; read it as
   * requireSceneData<const T>(), write it (its owner) as
   * requireSceneData<T>(). In constant time, an index into the registry's
   * slots. Compiles only for a marked type.
   * @return it; one the registry hasn't got (a type sfs-codegen didn't
   *         register) is logged as an error and made at its defaults
   */
  template <typename T>
  T& requireSceneData();

  /**
   * Sets every scene data the registry holds back to its type's defaults,
   * made afresh, at once: references to them go stale.
   */
  void resetSceneData();

  /**
   * The entities that match these terms, in id order: the living ones that
   * have been flushed (a new entity joins at the next flushEntities(), as it
   * joins systems; a destroyed one leaves at the flush). A term is a
   * component the entity must have, one Any<...> group it must have at least
   * one of, a With<...> group it must have all of (as plain terms, but its
   * rows don't bind them), or an Excluding<...> group it must have none of
   * (it wins over the others), e.g. query<TransformComponent, Any<A, B>,
   * With<D>, Excluding<C>>().
   * A Query<...> list of terms stands for those terms written out, so a long
   * list can be named once: `using Served = Query<A, B, Excluding<C>>;` then
   * query<Served>().
   * The registry makes the list the first time it's asked for (one scan) and
   * keeps it up to date from then on as components are added and removed,
   * so asking again, every frame or anywhere else, costs nothing, and
   * everyone asking for the same terms shares it (in any order, and terms
   * that always list the same entities count as the same: Any<A> is A, and
   * With<A> is A). The
   * list stays valid as long as the registry. Its rows unpack the terms'
   * components (queryView.h): `for (auto [e, a, b] : query<A, B>())`. To add
   * or remove these component types while going through it, go through a
   * copy.
   * @return a view of the shared list, read-only
   */
  template <typename... TTerms>
  QueryView<TTerms...> query();

  /**
   * The registry's event queues (docs/core/events): what one system tells
   * others. Systems send them and make their consumers and requesters with
   * EventVerbs; objects and UI do both here. Scene::update() starts each
   * frame's events after the flush (Events::update()); a headless host calls
   * events().update() once a frame, after flushEntities(). The flush
   * supersedes a destroyed entity's keyed events. The systems are destroyed
   * before it.
   * @return the events
   */
  Events& events() { return m_events; }

private:
  // A query list an entity just joined (or left), for the hooks.
  struct QueryChange
  {
    const detail::QueryList* list = nullptr;
    bool joined = false;
  };
  // The index of the list for a canonical signature, made and filled the
  // first time.
  uint32_t listOf(const QuerySignature& signature);
  // Whether an entity is waiting for its first flush (in no query yet).
  bool isPending(Entity::EntityId id) const;
  // An entity's components went from `before` to `after`, and it was (`wasIn`)
  // and now is (`isIn`) a flushed, living entity: it joins or leaves the
  // queries that now match it, then the systems following them are told.
  // Only the lists by index in `lists` are checked (null: every list).
  void syncQueries(Entity::EntityId id,
                   const Signature& before,
                   bool wasIn,
                   const Signature& after,
                   bool isIn,
                   const std::vector<uint32_t>* lists = nullptr);
  // A system just added (after its create()): it follows the queries of its
  // entities and observers, and is told of their members, entity by entity in
  // id order.
  void attach(System& system);
  // A system already in the registry follows its list `index` too (an
  // observe() after it was added), told of the members already there.
  void follow(System& system, std::size_t index);

  // An entity gained or lost the one component `componentId`, its
  // components being `before` until then: it joins or leaves the queries
  // that now match it (one waiting for a flush joins them then).
  void componentsChanged(const Entity& entity,
                         const Signature& before,
                         std::size_t componentId);
  // An entity's components went from `before` to what they are now, the
  // `changed` bits: each is counted, and the lists naming any of them synced
  // once (one waiting for a flush joins them then).
  // Returns whether any list was synced.
  bool componentsChanged(Entity::EntityId id,
                         const Signature& before,
                         const Signature& changed);
  // Whether other components derive from this one: it's read through its
  // family's members, as its holder's component may be of any of them.
  bool isExtended(std::size_t componentId) const
  {
    return (m_families.flags[componentId] &
            detail::ComponentFamilies::Extended) != 0;
  }
  // The component an entity holds of this one's family, or NO_BASE.
  uint16_t memberType(Entity::EntityId id, std::size_t componentId) const;
  // Whether an entity may be given this component: not while it holds another
  // of its family. Logged when it may not.
  bool mayJoinFamily(Entity::EntityId id,
                     std::size_t componentId,
                     std::string_view type) const;
  // An entity was given a component of a family, stored at `member`.
  void joinedFamily(Entity::EntityId id, std::size_t componentId, void* member);
  // Takes an entity's member of this component's family away.
  void leaveFamily(Entity::EntityId id, std::size_t componentId);
  // The members of this component's family, by entity id; null when the
  // registry has none.
  std::vector<void*>* membersOf(std::size_t componentId);
  // The same, made and filled if there are none.
  std::vector<void*>& ensureMembers(std::size_t componentId);
  // The member an entity is losing, while its hooks run (its bits are gone,
  // its slot isn't): null unless it's this component or derived from it.
  void* leavingMember(Entity::EntityId id, std::size_t componentId);
  // getComponent() of a component others derive from.
  template <typename TComponent>
  TComponent* member(Entity::EntityId id)
  {
    if (TComponent* held = finder<TComponent>()(id))
      return held;

    void* leaving = leavingMember(
        id, static_cast<std::size_t>(Component<TComponent>::getId()));
    return leaving ? detail::memberAs<TComponent>(leaving) : nullptr;
  }
  // Makes the registry's T at its defaults, unless it has one.
  template <typename T>
  T& addSceneData();
  // Makes one of every registered scene data type at its defaults.
  void makeSceneData();
  // requireSceneData() of a type the registry hasn't got: logged, naming it.
  static void sceneDataMissing(std::string_view type);
  // Counts a change for every component that differs between two
  // signatures.
  void countChanges(const Signature& before, const Signature& after);

  // addComponent() under the name of the call that asked (addComponent,
  // addTag): a handle that isn't valid is refused and logged.
  template <typename TComponent, typename... TArgs>
  void add(const char* action, const Entity& entity, TArgs&&... args);
  // Gives a living entity a TComponent made from `args`, replacing one it
  // has: add()'s store, once the handle is checked.
  template <typename TComponent, typename... TArgs>
  void put(const Entity& entity, TArgs&&... args);
  // TComponent's storage, made if it has none.
  template <typename TComponent>
  Pool<TComponent>& ensurePool();
  // An add to a handle that isn't valid: logged, naming the action, the
  // component type (its key) and why.
  static void
  refuseAdd(const Entity& entity, const char* action, std::string_view type);
  // find() given an id that isn't alive (checked in debug builds only):
  // logged.
  void findOnDead(Entity::EntityId id, std::string_view type) const;
  // A loop's list changed under it (QueryIterator's debug check): logged as an
  // error naming the query (its terms' type key) and the systems following
  // the list.
  void listChangedInLoop(const detail::QueryList& list,
                         std::string_view terms) const;

  // TComponent's storage, or null before one is added; a const
  // TComponent's is TComponent's.
  template <typename TComponent>
  Pool<std::remove_cv_t<TComponent>>* poolOf();
  // The TComponent stored for `id` in its own pool: its slot, or null. No
  // alive check.
  template <typename TComponent>
  TComponent* stored(Entity::EntityId id)
  {
    Pool<std::remove_cv_t<TComponent>>* pool = poolOf<TComponent>();
    return pool ? pool->find(id) : nullptr;
  }

  // Puts `child` under `parent` (HierarchyLinks::kNone: makes it a root), in
  // id order among its new siblings. Both are living ids, and the caller has
  // refused loops (hierarchy::setParent, the one caller).
  void relink(Entity::EntityId child, Entity::EntityId parent);
  // A removed entity's links go: it leaves its parent, and its children
  // become roots.
  void unlinkRemoved(Entity::EntityId id);

  // Which entity a one-entity relationship read asks for.
  enum class RelationRead : uint8_t
  {
    Other,  // relation(): the one at the other end, from either end
    Target, // target(): its target, as a source
    Source, // source(): its one source, as a target
  };
  // Why a one-entity relationship read gave nothing (misreadRelation()).
  enum class Misread : uint8_t
  {
    BothEnds,    // relation() of an entity that's a source and a target
    ManySources, // relation() or source() of a target of a many-to-one type
  };
  // Entity::relation(), target() and source(): the entity `read` asks for at
  // the other end of `entity`'s relationship R, or an invalid handle (an
  // ambiguous read logged, once per call site). A link read: O(1).
  template <typename R>
  Entity relationEnd(const Entity& entity,
                     RelationRead read,
                     const std::source_location& where);
  // Entity::hasRelation<R>(): whether a living entity is at either end of R:
  // its InRelation<R> bit, which R's lists follow.
  template <typename R>
  bool inRelation(const Entity& entity) const;
  // Every source of the relationship whose component id is `relation`
  // loses it, in id order, each with its removal hooks (clearRelations()).
  void clearSources(const Entity& target, std::size_t relation);
  // Entity::relations<R>(): the entities at the other end of `entity`'s R.
  template <typename R>
  RelationRange relationRange(const Entity& entity);
  // A one-entity read that gave nothing because it can't name one entity:
  // logged as an error, once per call site and relationship type.
  static void misreadRelation(const RelationTable& table,
                              Entity::EntityId id,
                              Misread why,
                              const char* call,
                              const std::source_location& where);

  // How linkRelation() went.
  enum class Linked : uint8_t
  {
    Refused, // logged; nothing changed
    Same,    // it had that target: only the data is replaced
    Added,   // linked to the target
  };
  // R's table, made the first time.
  template <typename R>
  RelationTable& relationTableOf();
  // A new table for a relationship, filled in by relationTableOf(): kept
  // for the registry's life and found by its component ids.
  RelationTable& keepRelationTable(std::unique_ptr<RelationTable> table);
  // "addRelation<R>: ", for a refusal's log.
  static std::string relationAction(const RelationTable& table);
  // A refused addRelation() (an invalid source or target, another registry,
  // itself): logged, saying which.
  void refuseRelation(const Entity& source,
                      const EntityView& target,
                      const RelationTable& table) const;
  // addRelation()'s checks and link: refusals logged, a link to another
  // target removed first (with its hooks), then the new link made.
  Linked linkRelation(const Entity& source,
                      const EntityView& target,
                      RelationTable& table);
  // Takes a source's relationship away: its hooks run while its data and
  // target are still there, then the link and the data go, and the target
  // stops being targeted when it was the last source.
  void unrelate(const Entity& source, RelationTable& table);
  // A living entity's bits of R set to what its links say: R's own bit
  // while it links to a target, Targeted<R> while it has a source, and
  // InRelation<R> while either holds; all in one change, with one sync of
  // the lists naming them. `leavingSource`, `leavingTarget`: as that end
  // goes, with its links still there, the bits it has once it's unlinked.
  // Whether lists were synced (their hooks may have changed links).
  bool settleEnd(Entity::EntityId id,
                 RelationTable& table,
                 bool leavingSource = false,
                 bool leavingTarget = false);
  // The flush's first step: the sources of `delete`-policy relationships
  // whose targets are being removed are removed too, and theirs, until no
  // more are found.
  void cascadeDeletes();
  // An entity to be removed at the flush, if it's in a relationship: marked,
  // so the flush tells it's going without searching the removals.
  void markRemoving(Entity::EntityId id);
  // During a flush: whether an entity in a relationship is removed already
  // or is to be.
  bool removing(Entity::EntityId id) const;
  // The flush's step for a removed entity, after its own removal: it leaves
  // its targets' lists (`had`: its components before the flush), and its
  // own sources lose the relationship (with their hooks) or are left to
  // their own removal.
  void relationsRemoved(Entity::EntityId id, const Signature& had);
  // Calls fn(source id) for each source of each `delete`-policy relationship
  // the living entity `id` is a target of.
  template <typename Fn>
  void forEachDeleteSource(Entity::EntityId id, Fn&& fn) const;
  // Calls fn(id) for `root` and then everything below it, parents first.
  template <typename Fn>
  void forEachInBranch(Entity::EntityId root, Fn&& fn) const;
  // Calls fn(component id) for each component set in `bits`.
  template <typename Fn>
  static void forEachBit(const Signature& bits, Fn&& fn);

private:
  friend class Entity;
  friend class Scene;
  friend class System;
  friend struct detail::HostAccess;
  friend struct detail::SceneDataAccess;
  template <typename... TTerms>
  friend class QueryIterator;
  friend bool hierarchy::setParent(Entity child, const Entity& parent);

  uint32_t m_entityCount = 0;
  uint64_t m_nextDebugId = 1;

  // Recycled lowest-first, so recreating a cleared set of entities (a scene
  // reload, an undo) reproduces their ids and order exactly, whatever order
  // they were freed in.
  std::set<uint32_t> m_freeEntityIds;
  std::vector<uint64_t> m_entityDebugIds;
  // Set on a free id's generation (bit 31), which no handle carries, so one
  // compare tells a living handle. The flush that removes an entity sets
  // (generation + 1) | DEAD, and createEntity() clears it as it reuses the
  // id: generations wrap at 2^31.
  static constexpr uint32_t DEAD = 1u << 31;
  // By id: its generation, DEAD set while the id is free.
  std::vector<uint32_t> m_generations;
  // Whether the id (in range) is in use by a living entity.
  bool alive(Entity::EntityId id) const { return !(m_generations[id] & DEAD); }
  // The hierarchy, its nodes sized with the arrays above.
  HierarchyLinks m_links;
  // By component id, R's or Targeted<R>'s: the table of relationship R, or
  // null. One load from a type's id to its links.
  std::array<RelationTable*, MAX_COMPONENTS> m_relationOf{};
  // The relationship tables, in the order they were made.
  std::vector<std::unique_ptr<RelationTable>> m_relations;
  // The component ids of every relationship type, of every Targeted<R>, and
  // of the Targeted<R> of `delete`-policy types: one AND tells an entity
  // with none of them.
  Signature m_relationBits;
  Signature m_targetedBits;
  Signature m_deleteTargetedBits;
  // Reused ids for a flush's cascade, a target's sources as they're cleared.
  std::vector<Entity::EntityId> m_relationScratch;
  // By id: whether an entity in a relationship is to be removed at the next
  // flush (markRemoving()), and the ids marked, to clear after it. Reused,
  // grown with the ids.
  std::vector<uint8_t> m_removing;
  std::vector<Entity::EntityId> m_marked;
  // Goes up when an entity is created or removed: with the links' version,
  // what tells whether the preorder index is out of date.
  uint64_t m_entitySetVersion = 0;
  std::set<Entity> m_entitiesToBeAdded;
  std::set<Entity> m_entitiesToBeRemoved;

  // vector index = component type id
  // ComponentPool index = entity id
  std::vector<std::unique_ptr<IPool>> m_componentPools;

  // The component families, and by a family's root id its members here: by
  // entity id, the address of the member the entity holds (null: none). Only
  // families in use have one. A deque, so one's address stays good as more
  // are made.
  const detail::ComponentFamilies& m_families = detail::componentFamilies();
  std::array<std::vector<void*>*, MAX_COMPONENTS> m_membersOf{};
  std::deque<std::vector<void*>> m_members;

  // Vector of component signatures, which allows us to tell which components
  // are turned on per entity
  std::vector<Signature> m_entityComponentSignatures;

  std::vector<std::unique_ptr<System>> m_systems;
  // Presentation systems added while nothing's presented (setPresenting()):
  // kept, so what addSystem() gave stays valid, but never set up or run.
  std::vector<std::unique_ptr<System>> m_leftOut;
  bool m_presenting = true;

  // tryGetSystem()'s answers, by detail::systemLookupId(): the system found
  // for that type, already cast to it, NO_SUCH_SYSTEM, or NOT_LOOKED_UP since
  // the systems last changed; and the type each was found for, to check a
  // remembered answer against in debug builds. They are atomic, so lookups
  // from other threads are safe while the systems don't change. A type whose
  // id is past the slots is looked up by a scan every time.
  static constexpr std::size_t SYSTEM_SLOTS = 256;
  static constexpr std::uintptr_t NOT_LOOKED_UP = 0;
  static constexpr std::uintptr_t NO_SUCH_SYSTEM = 1;
  mutable std::array<std::atomic<std::uintptr_t>, SYSTEM_SLOTS> m_systemSlots{};
  mutable std::array<std::atomic<const std::type_info*>, SYSTEM_SLOTS>
      m_systemSlotTypes{};
  // Goes up each time the systems change, so a lookup that scanned while they
  // did leaves no answer behind.
  std::atomic<uint64_t> m_systemsChanged{0};
  // The systems changed: every type is looked up again on its next ask.
  void forgetSystemLookups();
  // The first system that is a TSystem, in the order they were added; null if
  // none is.
  template <typename TSystem>
  TSystem* findSystem() const;

  // By component id: how often an entity gained or lost one.
  std::array<uint64_t, MAX_COMPONENTS> m_componentChanges{};
  // query()'s lists, by index: each one's canonical signature (dense, for a
  // flush to test them all), its list (a deque, so a list's references stay
  // valid as more are made) and whether a system has followed it (never
  // cleared: a change to lists no system follows tells no system).
  std::vector<QuerySignature> m_querySignatures;
  std::deque<detail::QueryList> m_queryLists;
  std::vector<uint8_t> m_queryFollowed;
  // The index of each signature's list.
  std::unordered_map<QuerySignature, uint32_t> m_queryIndex;
  // By component id: the lists whose signature names it (in all, any or
  // excluding), by index. Only those can change as an entity gains or loses
  // one.
  std::array<std::vector<uint32_t>, MAX_COMPONENTS> m_queriesNaming;
  // syncQueries()'s scratch, one per nesting depth (a hook's component
  // change syncs inside a sync), reused between calls. A deque, so a deeper
  // one added doesn't move those in use.
  std::deque<std::vector<QueryChange>> m_queryChanges;
  // How many syncQueries() calls are under way.
  uint32_t m_syncDepth = 0;
  // componentsChanged()'s merged lists, one per nesting depth, reused; and how
  // many such merged syncs are under way.
  std::deque<std::vector<uint32_t>> m_bitLists;
  uint32_t m_bitsDepth = 0;

  // Its time, moved on a frame and a step at a time by its scene.
  StepClock m_clock;

  // In the order added; destroyed first, by ~Registry().
  std::vector<std::unique_ptr<Service>> m_services;

  // By scene data slot id (detail::sceneDataId()): the registry's one of
  // each scene data type, or null for an id no registered type has. Each is
  // made on the heap once, so a reference to one lasts until
  // resetSceneData().
  std::vector<std::unique_ptr<void, void (*)(void*)>> m_sceneData;

  // The asset store its scene loads through, set by the scene that owns it
  // (null for a registry with no scene): read through detail::HostAccess.
  AssetStore* m_assetStore = nullptr;

  // The job system its scene runs jobs on (null for a registry with no
  // scene): read through detail::HostAccess.
  JobSystem* m_jobs = nullptr;

  // Outlives the services and systems, and their readers, because
  // ~Registry() destroys them in its body, before any member.
  Events m_events;
};

namespace detail
{

/**
 * The engine's way to make a registry's scene data at its defaults, for the
 * type-erased ops reflection keeps (reflect::SceneDataOps::make): game code
 * never makes scene data, as every registered type already exists.
 */
struct SceneDataAccess
{
  /**
   * Makes the registry's T at its defaults, unless it has one.
   * @param registry the registry
   * @return its T
   */
  template <typename T>
  static T& make(Registry& registry)
  {
    return registry.addSceneData<T>();
  }
};

} // namespace detail

} // namespace sfs

#include "engine/core/ecs/entity.inl"   // IWYU pragma: export
#include "engine/core/ecs/queryView.h"  // IWYU pragma: export
#include "engine/core/ecs/registry.inl" // IWYU pragma: export
#include "engine/core/ecs/service.inl"  // IWYU pragma: export
