#pragma once

#include "engine/core/ecs/component.h"
#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/links.h"
#include "engine/core/ecs/pool.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/relationRange.h"
#include "engine/core/ecs/relationTraits.h"
#include "engine/core/ecs/sceneData.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/events/eventVerbs.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/fatalError.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <source_location>
#include <string>
#include <type_traits>
#include <typeinfo>
#include <utility>

namespace sfs
{

template <typename TComponent>
Pool<std::remove_cv_t<TComponent>>* Registry::poolOf()
{
  using Stored = std::remove_cv_t<TComponent>;
  const auto componentId = static_cast<std::size_t>(Component<Stored>::getId());
  return componentId < m_componentPools.size()
             ? static_cast<Pool<Stored>*>(m_componentPools[componentId].get())
             : nullptr;
}

template <typename TComponent>
Pool<TComponent>& Registry::ensurePool()
{
  const auto componentId =
      static_cast<std::size_t>(Component<TComponent>::getId());

  if (componentId >= m_componentPools.size())
    m_componentPools.resize(componentId + 1);

  if (!m_componentPools[componentId])
    m_componentPools[componentId] = std::make_unique<Pool<TComponent>>();

  return *static_cast<Pool<TComponent>*>(m_componentPools[componentId].get());
}

template <typename TComponent, typename... TArgs>
void Registry::add(const char* action, const Entity& entity, TArgs&&... args)
{
  static_assert(!std::is_const_v<TComponent> && !std::is_volatile_v<TComponent>,
                "add the component itself, not a const one: const is for "
                "reading it (getComponent<const T>, a const query term)");
  (void)sizeof(detail::NotARelation<TComponent>);
  (void)sizeof(detail::NotARelationTag<TComponent>);

  if (!isValid(entity))
  {
    refuseAdd(entity, action, detail::componentTypeKey<TComponent>());
    return;
  }

  put<TComponent>(entity, std::forward<TArgs>(args)...);
}

template <typename TComponent, typename... TArgs>
void Registry::put(const Entity& entity, TArgs&&... args)
{
  const auto componentId =
      static_cast<std::size_t>(Component<TComponent>::getId());
  const auto entityId = entity.getId();
  ensurePool<TComponent>().set(entityId, std::forward<TArgs>(args)...);

  const Signature before = m_entityComponentSignatures[entityId];
  m_entityComponentSignatures[entityId].set(componentId, true);

  if (!before.test(componentId))
    componentsChanged(entity, before, componentId);
}

template <typename R, typename... TArgs>
bool Registry::addRelation(const Entity& source,
                           const EntityView& target,
                           TArgs&&... args)
{
  (void)sizeof(detail::RequireRelation<R>);
  static_assert(!std::is_const_v<R> && !std::is_volatile_v<R>,
                "add the relationship itself, not a const one: const is for "
                "reading it");
  RelationTable& table = relationTableOf<R>();
  const Linked linked = linkRelation(source, target, table);

  if (linked == Linked::Refused)
    return false;

  // The same target again: the pair's data is replaced in place, as
  // addComponent() over a component replaces it.
  if (linked == Linked::Same)
  {
    ensurePool<R>().set(source.getId(), std::forward<TArgs>(args)...);
    return true;
  }

  // The data first, then each end's bits, each end in one change: its
  // lists' hooks read the data and the link.
  ensurePool<R>().set(source.getId(), std::forward<TArgs>(args)...);
  settleEnd(source.getId(), table);

  // A hook may have taken it away again.
  if (const LinkNode* above = table.links.find(target.getId());
      above && above->first != NO_LINK)
    settleEnd(target.getId(), table);

  return true;
}

template <typename R>
void Registry::clearRelations(const Entity& entity)
{
  (void)sizeof(detail::RequireRelation<R>);
  clearRelations(
      entity,
      static_cast<std::size_t>(Component<std::remove_cv_t<R>>::getId()));
}

template <typename R>
void Registry::removeRelation(const Entity& source)
{
  (void)sizeof(detail::RequireRelation<R>);
  removeRelation(
      source,
      static_cast<std::size_t>(Component<std::remove_cv_t<R>>::getId()));
}

template <typename R>
Entity Registry::relationEnd(const Entity& entity,
                             RelationRead read,
                             const std::source_location& where)
{
  (void)sizeof(detail::RequireRelation<R>);
  const RelationTable* table = m_relationOf[static_cast<std::size_t>(
      Component<std::remove_cv_t<R>>::getId())];

  if (!table || !isValid(entity))
    return {};

  const LinkNode* node = table->links.find(entity.getId());

  if (!node)
    return {};

  const bool isSource = node->to != NO_LINK;
  const bool isTarget = node->first != NO_LINK;
  const char* call = read == RelationRead::Other ? "relation" : "source";

  if (read == RelationRead::Other && isSource && isTarget)
  {
    misreadRelation(*table, entity.getId(), Misread::BothEnds, call, where);
    return {};
  }

  if (read != RelationRead::Source && isSource)
    return getEntity(node->to);

  if (read == RelationRead::Target || !isTarget)
    return {};

  if (!table->oneToOne)
  {
    misreadRelation(*table, entity.getId(), Misread::ManySources, call, where);
    return {};
  }

  return getEntity(node->first);
}

template <typename R>
bool Registry::inRelation(const Entity& entity) const
{
  (void)sizeof(detail::RequireRelation<R>);
  using Relation = std::remove_cv_t<R>;

  if (!isValid(entity))
    return false;

  return m_entityComponentSignatures[entity.getId()].test(
      Component<detail::InRelation<Relation>>::getId());
}

template <typename R>
RelationRange Registry::relationRange(const Entity& entity)
{
  (void)sizeof(detail::RequireRelation<R>);
  const RelationTable* table = m_relationOf[static_cast<std::size_t>(
      Component<std::remove_cv_t<R>>::getId())];

  if (!table || !isValid(entity))
    return {};

  const LinkNode* node = table->links.find(entity.getId());

  if (!node)
    return {};

  // A target destroyed in this flush is no longer at the other end.
  const Entity::EntityId target =
      node->to != NO_LINK && alive(node->to) ? node->to : NO_LINK;
  return RelationRange(this, &table->links, target, node->first);
}

template <typename R>
uint64_t Registry::relationChanges() const
{
  (void)sizeof(detail::RequireRelation<R>);
  const RelationTable* table = m_relationOf[static_cast<std::size_t>(
      Component<std::remove_cv_t<R>>::getId())];
  return table ? table->changes : 0;
}

template <typename R>
RelationTable& Registry::relationTableOf()
{
  const auto relation = static_cast<std::size_t>(Component<R>::getId());

  if (RelationTable* table = m_relationOf[relation])
    return *table;

  using Traits = detail::RelationTraits<R>;
  auto table = std::make_unique<RelationTable>();
  table->relation = static_cast<uint16_t>(relation);
  table->targeted =
      static_cast<uint16_t>(Component<detail::Targeted<R>>::getId());
  table->inRelation =
      static_cast<uint16_t>(Component<detail::InRelation<R>>::getId());
  table->onDeleteTarget = Traits::ON_DELETE_TARGET;
  table->oneToOne = Traits::ONE_TO_ONE;
  table->typeKey = detail::componentTypeKey<R>();
  // The tags are signature bits alone: nothing reads a slot of theirs, and
  // their pools stay empty, there for the flush's removals.
  ensurePool<detail::Targeted<R>>();
  ensurePool<detail::InRelation<R>>();
  return keepRelationTable(std::move(table));
}

template <typename Fn>
void Registry::forEachBit(const Signature& bits, Fn&& fn)
{
#if defined(__GLIBCXX__)
  // Straight from set bit to set bit.
  for (std::size_t id = bits._Find_first(); id < bits.size();
       id = bits._Find_next(id))
    fn(id);
#else
  // Stops after the last set bit.
  for (std::size_t id = 0, left = bits.count(); left > 0; ++id)
    if (bits.test(id))
    {
      --left;
      fn(id);
    }
#endif
}

template <typename TComponent>
void Registry::removeComponent(const Entity& entity)
{
  static_assert(!std::is_const_v<TComponent> && !std::is_volatile_v<TComponent>,
                "remove the component itself, not a const one: const is for "
                "reading it (getComponent<const T>, a const query term)");
  (void)sizeof(detail::NotARelation<TComponent>);
  (void)sizeof(detail::NotARelationTag<TComponent>);
  const int componentId = Component<TComponent>::getId();

  if (!isValid(entity))
    return;

  const auto entityId = entity.getId();
  const Signature before = m_entityComponentSignatures[entityId];

  if (!before.test(componentId))
    return;

  m_entityComponentSignatures[entityId].set(componentId, false);
  componentsChanged(entity, before, static_cast<std::size_t>(componentId));

  if (Pool<TComponent>* pool = poolOf<TComponent>())
    pool->remove(static_cast<std::size_t>(entityId));
}

template <typename... TTerms>
QueryView<TTerms...> Registry::query()
{
  return QueryView<TTerms...>(
      this, &m_queryLists[listOf(detail::querySignature<TTerms...>())]);
}

template <typename T>
T* Registry::sceneData()
{
  (void)sizeof(detail::RequireSceneData<T>);
  const std::size_t id = detail::sceneDataId<T>();
  return id < m_sceneData.size()
             ? static_cast<std::remove_cv_t<T>*>(m_sceneData[id].get())
             : nullptr;
}

template <typename T, typename... TArgs>
T& Registry::addSceneData(TArgs&&... args)
{
  (void)sizeof(detail::RequireSceneData<T>);
  static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>,
                "add the scene data itself, not a const one: const is for "
                "reading it (sceneData<const T>())");
  const std::size_t id = detail::sceneDataId<T>();

  while (m_sceneData.size() <= id)
    m_sceneData.emplace_back(nullptr, [](void*) {});

  if (m_sceneData[id])
  {
    sceneDataExists(detail::componentTypeKey<T>());
    return *static_cast<T*>(m_sceneData[id].get());
  }

  T* made = nullptr;

  if constexpr (std::is_constructible_v<T, TArgs&&...>)
    made = new T(std::forward<TArgs>(args)...);
  else
    made = new T{std::forward<TArgs>(args)...};

  m_sceneData[id] = {made, [](void* data) { delete static_cast<T*>(data); }};
  return *made;
}

template <typename T>
void Registry::removeSceneData()
{
  (void)sizeof(detail::RequireSceneData<T>);
  static_assert(!std::is_const_v<T> && !std::is_volatile_v<T>,
                "remove the scene data itself, not a const one");

  if (const std::size_t id = detail::sceneDataId<T>(); id < m_sceneData.size())
    m_sceneData[id].reset();
}

template <typename TComponent>
uint64_t Registry::componentChanges() const
{
  return m_componentChanges[static_cast<std::size_t>(
      Component<TComponent>::getId())];
}

template <typename TComponent>
bool Registry::hasComponent(const Entity& entity) const
{
  (void)sizeof(detail::NotARelationHas<TComponent>);
  const int componentId = Component<TComponent>::getId();
  return isValid(entity) &&
         m_entityComponentSignatures[entity.getId()].test(componentId);
}

template <typename TSystem, typename... TArgs>
TSystem& Registry::addSystem(TArgs&&... args)
{
  auto system = std::make_unique<TSystem>(std::forward<TArgs>(args)...);
  system->setRegistry(this);
  detail::EventHost::attach(*system, &m_events);

  TSystem* ptr = system.get();

  if (!m_presenting && ptr->presentation())
  {
    m_leftOut.emplace_back(std::move(system));
    return *ptr;
  }

  m_systems.emplace_back(std::move(system));
  forgetSystemLookups();

  System* base = ptr;
  detail::EventHost::declaring(*base, true);
  base->create();
  detail::EventHost::declaring(*base, false);
  attach(*base);

  return *ptr;
}

template <typename TService, typename... TArgs>
TService& Registry::addService(TArgs&&... args)
{
  static_assert(std::is_base_of_v<Service, TService>,
                "addService<T>() adds an sfs::Service (docs/core/services); "
                "add a System with addSystem<T>()");
  auto service = std::make_unique<TService>(std::forward<TArgs>(args)...);
  TService* ptr = service.get();
  Service* base = ptr;
  base->m_registry = this;
  detail::EventHost::attach(*base, &m_events);
  m_services.emplace_back(std::move(service));

  detail::EventHost::declaring(*base, true);
  base->create();
  detail::EventHost::declaring(*base, false);
  return *ptr;
}

template <typename Fn>
void Registry::forEachService(Fn&& fn)
{
  for (const std::unique_ptr<Service>& service : m_services)
    fn(*service);
}

template <typename TSystem>
void Registry::removeSystem()
{
  // Forgotten before as well as after: a destructor that looks a system up
  // mustn't be handed the one being destroyed.
  forgetSystemLookups();
  m_systems.erase(
      std::remove_if(m_systems.begin(),
                     m_systems.end(),
                     [](const std::unique_ptr<System>& system) {
                       return dynamic_cast<TSystem*>(system.get()) != nullptr;
                     }),
      m_systems.end());
  forgetSystemLookups();
}

template <typename TSystem>
bool Registry::hasSystem() const
{
  return tryGetSystem<TSystem>() != nullptr;
}

template <typename TSystem>
TSystem& Registry::getSystem() const
{
  if (auto* casted = tryGetSystem<TSystem>())
  {
    return *casted;
  }

  // getSystem assumes the caller registered the system; reaching here is a
  // setup bug, not a recoverable runtime error: say which type is missing and
  // end the game (see fatalError()). Callers that may legitimately have no
  // such system use tryGetSystem.
  fatalError(std::string("getSystem: the scene has no ") +
             detail::readableTypeName(detail::componentTypeKey<TSystem>()) +
             " system (add it, or use tryGetSystem)");
}

template <typename TSystem>
TSystem* Registry::tryGetSystem() const
{
  const auto id = static_cast<std::size_t>(detail::systemLookupId<TSystem>());

  if (id >= SYSTEM_SLOTS)
    return findSystem<TSystem>();

  std::atomic<std::uintptr_t>& slot = m_systemSlots[id];
  const std::uintptr_t known = slot.load(std::memory_order_acquire);

  if (known != NOT_LOOKED_UP)
  {
    // Two system types with one name share a slot: the answer may be the
    // other's.
    const std::type_info* foundFor =
        debugFeatures::compiled() && debugFeatures::enabled()
            ? m_systemSlotTypes[id].load(std::memory_order_acquire)
            : nullptr;

    if (foundFor && *foundFor != typeid(TSystem))
    {
      static std::atomic<bool> logged{false};

      if (!logged.exchange(true))
        LOG_ERROR(
            "tryGetSystem: two system types are named " +
            detail::readableTypeName(detail::componentTypeKey<TSystem>()) +
            "; give them distinct names (looked up by a scan instead)");

      return findSystem<TSystem>();
    }

    return known == NO_SUCH_SYSTEM ? nullptr
                                   : reinterpret_cast<TSystem*>(known);
  }

  // Remembered only if the systems didn't change while they were scanned,
  // and taken back if they changed as it was stored.
  const uint64_t changed = m_systemsChanged.load();
  TSystem* found = findSystem<TSystem>();
  std::uintptr_t answer =
      found ? reinterpret_cast<std::uintptr_t>(found) : NO_SUCH_SYSTEM;

  if (m_systemsChanged.load() == changed)
  {
    m_systemSlotTypes[id].store(&typeid(TSystem));
    slot.store(answer);

    if (m_systemsChanged.load() != changed)
      slot.compare_exchange_strong(answer, NOT_LOOKED_UP);
  }

  return found;
}

template <typename TSystem>
TSystem* Registry::findSystem() const
{
  for (const auto& system : m_systems)
    if (auto* casted = dynamic_cast<TSystem*>(system.get()))
      return casted;

  return nullptr;
}

template <typename Fn>
void Registry::forEachSystem(Fn&& fn)
{
  for (auto& system : m_systems)
    fn(*system);
}

} // namespace sfs
