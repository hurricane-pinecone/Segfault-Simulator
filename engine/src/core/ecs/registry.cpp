#include "engine/core/ecs/registry.h"

#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/hierarchyLinks.h"
#include "engine/core/ecs/links.h"
#include "engine/core/ecs/query.h"
#include "engine/core/ecs/relationTraits.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/events/eventOwner.h"
#include "engine/core/events/eventVerbs.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/typeKey.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <source_location>
#include <string>
#include <string_view>
#include <typeinfo>
#include <unordered_set>
#include <utility>
#include <vector>

namespace sfs
{

Registry::Registry() { makeSceneData(); }

Registry::~Registry()
{
  // The services first: a service's scheduler joins its workers while the
  // systems and the events they answer through still live.
  std::vector<std::unique_ptr<Service>> services = std::move(m_services);
  m_services.clear();

  for (std::unique_ptr<Service>& service : services)
    service.reset();

  // Taken out of the registry first, so a destructor that looks another system
  // up finds none rather than one already destroyed.
  std::vector<std::unique_ptr<System>> leaving = std::move(m_systems);
  m_systems.clear();
  forgetSystemLookups();

  for (std::unique_ptr<System>& system : leaving)
    system.reset();

  m_leftOut.clear();

  for (std::size_t id = 0; id < m_componentPools.size(); ++id)
    if (m_componentPools[id])
      detail::countComponentPools(id, -1);
}

void Registry::clearRelations(const Entity& entity, std::size_t relation)
{
  removeRelation(entity, relation);
  clearSources(entity, relation);
}

Entity Registry::createEntity()
{
  Entity::EntityId id;

  if (!m_freeEntityIds.empty())
  {
    id = *m_freeEntityIds.begin();
    m_freeEntityIds.erase(m_freeEntityIds.begin());
    m_generations[id] &= ~DEAD;
  }
  else
  {
    id = m_entityCount++;

    m_entityComponentSignatures.resize(m_entityCount);
    m_generations.resize(m_entityCount, 0);
    m_entityDebugIds.resize(m_entityCount, 0);
    m_links.nodes.resize(m_entityCount);

    for (std::vector<void*>& members : m_members)
      members.resize(m_entityCount, nullptr);
  }

  m_entityDebugIds[id] = m_nextDebugId++;
  m_links.nodes[id] = LinkNode();
  ++m_entitySetVersion;

  Entity entity{id, m_generations[id], m_entityDebugIds[id]};
  entity.setRegistry(this);

  m_entitiesToBeAdded.insert(entity);

  return entity;
}

void Registry::deletedWith(const std::vector<Entity>& entities,
                           std::vector<Entity>& out)
{
  out.clear();
  std::vector<uint8_t> seen(m_entityCount, 0);
  std::vector<Entity::EntityId> work;

  for (const Entity& entity : entities)
    if (isValid(entity) && entity.registryOf() == this)
    {
      seen[entity.getId()] = 1;
      work.push_back(entity.getId());
    }

  // As the flush's cascade: each source with its branch, transitively.
  const auto take = [&](Entity::EntityId id)
  {
    if (seen[id] || !alive(id))
      return;

    seen[id] = 1;
    out.push_back(getEntity(id));
    work.push_back(id);
  };

  while (!work.empty())
  {
    const Entity::EntityId id = work.back();
    work.pop_back();
    forEachDeleteSource(
        id, [&](Entity::EntityId source) { forEachInBranch(source, take); });
  }
}

void Registry::destroyEntity(const Entity& entity)
{
  if (!isValid(entity))
    return;

  m_entitiesToBeRemoved.insert(entity);
}

std::vector<Entity> Registry::entities()
{
  std::vector<Entity> result;

  for (Entity::EntityId id = 0; id < m_entityCount; ++id)
    if (alive(id))
      result.push_back(getEntity(id));

  return result;
}

void Registry::flushEntities()
{
  if (!m_relations.empty())
  {
    for (const Entity& entity : m_entitiesToBeRemoved)
      if (isValid(entity))
        markRemoving(entity.getId());

    if (m_deleteTargetedBits.any() && !m_marked.empty())
      cascadeDeletes();
  }

  for (const auto& entity : m_entitiesToBeRemoved)
  {
    if (!isValid(entity))
      continue;

    const auto id = entity.getId();

    // Still pending its first flush: in no query yet.
    if (!m_entitiesToBeAdded.contains(entity))
      syncQueries(id,
                  m_entityComponentSignatures[id],
                  true,
                  m_entityComponentSignatures[id],
                  false);

    // What it has as it goes: the pools to empty, and its relationships.
    const Signature had = m_entityComponentSignatures[id];
    countChanges(had, Signature());
    m_entityComponentSignatures[id].reset();
    unlinkRemoved(id);
    forEachBit(had,
               [&](std::size_t componentId)
               {
                 // A base's bit may be set with no storage of its own.
                 if (componentId < m_componentPools.size() &&
                     m_componentPools[componentId])
                   m_componentPools[componentId]->remove(id);

                 if (std::vector<void*>* members = m_membersOf[componentId])
                   (*members)[id] = nullptr;
               });

    m_events.entityRemoved(id, m_generations[id]);
    m_generations[id] = (m_generations[id] + 1) | DEAD;
    ++m_entitySetVersion;

    if ((had & m_relationBits).any() || (had & m_targetedBits).any())
      relationsRemoved(id, had);

    m_freeEntityIds.insert(id);
  }

  for (const Entity::EntityId id : m_marked)
    m_removing[id] = 0;

  m_marked.clear();
  m_entitiesToBeRemoved.clear();

  // One at a time, in id order: the others stay pending (their component
  // changes wait) while one joins and its hooks run.
  while (!m_entitiesToBeAdded.empty())
  {
    const Entity entity = *m_entitiesToBeAdded.begin();
    m_entitiesToBeAdded.erase(m_entitiesToBeAdded.begin());

    if (!isValid(entity))
      continue;

    const Signature& components = m_entityComponentSignatures[entity.getId()];
    syncQueries(entity.getId(), components, false, components, true);
  }
}

Entity Registry::getEntity(const EntityView& view)
{
  const Entity entity = detail::EntityAccess::entity(view);
  return entity.registryOf() == this && isValid(entity) ? entity : Entity();
}

void Registry::lateUpdateSystem(System& system, double deltaTime)
{
  detail::EventOwner& owner = detail::EventHost::owner(system);
  owner.begin();
  system.lateUpdate(deltaTime);
  owner.end();
}

const std::vector<HierarchyLinks::Placed>& Registry::preorder()
{
  constexpr Entity::EntityId NONE = HierarchyLinks::kNone;
  const uint64_t now = m_links.linkVersion + m_entitySetVersion;
  std::vector<HierarchyLinks::Placed>& out = m_links.preorder;

  if (m_links.preorderBuiltAt == now)
    return out;

  m_links.preorderBuiltAt = now;
  out.clear();
  out.reserve(m_entityCount);
  const DenseLinks& nodes = m_links.nodes;

  for (Entity::EntityId root = 0; root < m_entityCount; ++root)
  {
    if (!alive(root) || nodes[root].to != NONE)
      continue;

    // Down to the first child, else across to the next sibling of the
    // nearest entity on the way back up that has one.
    out.push_back({root, NONE});
    Entity::EntityId at = root;
    uint32_t atPos = static_cast<uint32_t>(out.size() - 1);

    while (true)
    {
      if (const Entity::EntityId child = nodes[at].first; child != NONE)
      {
        out.push_back({child, atPos});
        at = child;
        atPos = static_cast<uint32_t>(out.size() - 1);
        continue;
      }

      while (at != root && nodes[at].next == NONE)
      {
        atPos = out[atPos].parentPos;
        at = out[atPos].id;
      }

      if (at == root)
        break;

      at = nodes[at].next;
      out.push_back({at, out[atPos].parentPos});
      atPos = static_cast<uint32_t>(out.size() - 1);
    }
  }

  return out;
}

void Registry::removeRelation(const Entity& source, std::size_t relation)
{
  RelationTable* table =
      relation < m_relationOf.size() ? m_relationOf[relation] : nullptr;

  if (table && table->relation == relation && isValid(source))
    unrelate(source, *table);
}

void Registry::resetSceneData()
{
  m_sceneData.clear();
  makeSceneData();
}

void Registry::runServices()
{
  if (m_services.empty())
    return;

  SFS_PROFILE_SCOPE("services");

  // By index, and only those there now: a hook run from a service's change
  // may add a service (which grows the list), and it runs from the next run.
  for (std::size_t i = 0, count = m_services.size(); i < count; ++i)
  {
    Service& service = *m_services[i];

    if (!service.enabled() || !service.hasUnconsumedEvents())
      continue;

    const profiling::Scope timed("service/", typeid(service));
    detail::EventOwner& owner = detail::EventHost::owner(service);
    owner.begin();
    owner.dispatch();
    owner.end();
  }
}

void Registry::updateSystem(System& system, double deltaTime)
{
  detail::EventOwner& owner = detail::EventHost::owner(system);
  owner.begin();
  owner.dispatch();

  // A handler may have disabled it.
  if (system.enabled())
    system.update(deltaTime);

  owner.end();
}

void Registry::attach(System& system)
{
  // Observers' signatures are canonical as made; the registered one only
  // now, as registerComponent() must still see a second Any group as one.
  system.m_signature = system.m_signature.canonical();
  const std::size_t lists = system.listCount();
  system.m_lists.clear();
  system.m_lists.reserve(lists);

  for (std::size_t i = 0; i < lists; ++i)
  {
    const uint32_t index = listOf(system.signatureOf(i));
    m_queryFollowed[index] = 1;
    system.m_lists.push_back(&m_queryLists[index]);
  }

  for (Entity::EntityId id = 0; id < m_entityCount; ++id)
  {
    if (!alive(id) || isPending(id))
      continue;

    const Entity entity = getEntity(id);
    const Signature components = m_entityComponentSignatures[id];

    for (std::size_t i = 0; i < lists; ++i)
      if (system.signatureOf(i).matches(components))
        system.tellJoined(i, entity);
  }
}

void Registry::cascadeDeletes()
{
  std::vector<Entity::EntityId>& work = m_relationScratch;
  work.clear();

  for (const Entity::EntityId id : m_marked)
    if (alive(id) &&
        (m_entityComponentSignatures[id] & m_deleteTargetedBits).any())
      work.push_back(id);

  // A source taken by a `delete` policy goes with its branch, as a branch
  // destroy takes it; whatever joins that's a `delete`-policy target takes
  // its own sources in turn, each once, so a cycle ends where it began.
  const auto take = [&](Entity::EntityId id)
  {
    if (!alive(id))
      return;

    const bool added = m_entitiesToBeRemoved.insert(getEntity(id)).second;
    markRemoving(id);

    if (added && (m_entityComponentSignatures[id] & m_deleteTargetedBits).any())
      work.push_back(id);
  };

  while (!work.empty())
  {
    const Entity::EntityId id = work.back();
    work.pop_back();
    forEachDeleteSource(
        id, [&](Entity::EntityId source) { forEachInBranch(source, take); });
  }
}

void Registry::clearSources(const Entity& target, std::size_t relation)
{
  RelationTable* table =
      relation < m_relationOf.size() ? m_relationOf[relation] : nullptr;

  if (!table || !isValid(target))
    return;

  // A copy, as each removal changes the list; taken from the reused scratch,
  // which a nested clear (from a hook) finds empty.
  std::vector<Entity::EntityId> sources;
  sources.swap(m_relationScratch);
  sources.clear();
  const LinkNode* node = table->links.find(target.getId());

  for (Entity::EntityId id = node ? node->first : NO_LINK; id != NO_LINK;
       id = table->links.find(id)->next)
    sources.push_back(id);

  for (const Entity::EntityId id : sources)
    if (alive(id))
      unrelate(getEntity(id), *table);

  sources.clear();

  if (sources.capacity() > m_relationScratch.capacity())
    m_relationScratch.swap(sources);
}

void Registry::componentsChanged(const Entity& entity,
                                 const Signature& before,
                                 std::size_t componentId)
{
  const Entity::EntityId id = entity.getId();
  const Signature& after = m_entityComponentSignatures[id];
  ++m_componentChanges[componentId];

  // No list names it, or the entity is in no query yet (it joins them, as it
  // is then, at the next flush): nothing to sync.
  if (m_queriesNaming[componentId].empty() || isPending(id))
    return;

  syncQueries(id, before, true, after, true, &m_queriesNaming[componentId]);
}

bool Registry::componentsChanged(Entity::EntityId id,
                                 const Signature& before,
                                 const Signature& changed)
{
  const std::vector<uint32_t>* named = nullptr;
  bool several = false;

  forEachBit(changed,
             [&](std::size_t componentId)
             {
               ++m_componentChanges[componentId];

               if (m_queriesNaming[componentId].empty())
                 return;

               several = several || named;
               named = &m_queriesNaming[componentId];
             });

  // No list names one, or the entity is in no query yet (it joins them, as it
  // is then, at the next flush): nothing to sync.
  if (!named || isPending(id))
    return false;

  const Signature after = m_entityComponentSignatures[id];

  if (!several)
  {
    syncQueries(id, before, true, after, true, named);
    return true;
  }

  // Several bits' lists, merged once each into this depth's scratch (a hook
  // may change several again inside the sync).
  struct Depth
  {
    explicit Depth(uint32_t& depth) : depth(depth) { ++depth; }
    ~Depth() { --depth; }
    uint32_t& depth;
  };

  if (m_bitsDepth == m_bitLists.size())
    m_bitLists.emplace_back();

  std::vector<uint32_t>& lists = m_bitLists[m_bitsDepth];
  const Depth nested(m_bitsDepth);
  lists.clear();
  forEachBit(changed,
             [&](std::size_t componentId)
             {
               const std::vector<uint32_t>& naming =
                   m_queriesNaming[componentId];
               lists.insert(lists.end(), naming.begin(), naming.end());
             });
  std::sort(lists.begin(), lists.end());
  lists.erase(std::unique(lists.begin(), lists.end()), lists.end());
  syncQueries(id, before, true, after, true, &lists);
  return true;
}

void Registry::countChanges(const Signature& before, const Signature& after)
{
  forEachBit(
      before ^ after, [this](std::size_t id) { ++m_componentChanges[id]; });
}

std::vector<void*>& Registry::ensureMembers(std::size_t componentId)
{
  const std::size_t root = m_families.root[componentId];

  if (m_membersOf[root])
    return *m_membersOf[root];

  // Filled from what entities already hold: a type may be extended after the
  // registry first held it.
  std::vector<void*>& members = m_members.emplace_back(m_entityCount, nullptr);
  m_membersOf[root] = &members;

  for (Entity::EntityId id = 0; id < m_entityCount; ++id)
    if (const uint16_t type = memberType(id, root);
        type != detail::ComponentFamilies::NO_BASE)
      members[id] = m_componentPools[type]->address(id);

  return members;
}

void Registry::findOnDead(Entity::EntityId id, std::string_view type) const
{
  LOG_ERROR("find<" + detail::readableTypeName(type) + ">: entity " +
            std::to_string(id) + " isn't alive; giving null");
}

void Registry::follow(System& system, std::size_t index)
{
  if (index != system.m_lists.size() || index >= system.listCount())
  {
    LOG_ERROR("Registry::follow: list " + std::to_string(index) +
              " is out of order; not followed");
    return;
  }

  const uint32_t list = listOf(system.signatureOf(index));
  m_queryFollowed[list] = 1;
  system.m_lists.push_back(&m_queryLists[list]);
  // A callback may change the list.
  const std::vector<Entity> members = m_queryLists[list].entities;

  for (const Entity& entity : members)
    system.tellJoined(index, entity);
}

template <typename Fn>
void Registry::forEachDeleteSource(Entity::EntityId id, Fn&& fn) const
{
  forEachBit(m_entityComponentSignatures[id] & m_deleteTargetedBits,
             [&](std::size_t targeted)
             {
               const RelationTable& table = *m_relationOf[targeted];
               const LinkNode* node = table.links.find(id);

               for (Entity::EntityId source = node ? node->first : NO_LINK;
                    source != NO_LINK;
                    source = table.links.find(source)->next)
                 fn(source);
             });
}

template <typename Fn>
void Registry::forEachInBranch(Entity::EntityId root, Fn&& fn) const
{
  const DenseLinks& nodes = m_links.nodes;
  fn(root);

  // Down to the first child, else across to the next sibling of the nearest
  // entity on the way back up that has one.
  for (Entity::EntityId at = nodes[root].first; at != NO_LINK;)
  {
    fn(at);

    if (nodes[at].first != NO_LINK)
    {
      at = nodes[at].first;
      continue;
    }

    while (at != root && nodes[at].next == NO_LINK)
      at = nodes[at].to;

    at = at == root ? NO_LINK : nodes[at].next;
  }
}

void Registry::forgetSystemLookups()
{
  // Counted before the slots are cleared: a lookup storing after the clear
  // then sees the count changed and takes its answer back.
  m_systemsChanged.fetch_add(1);

  for (std::atomic<std::uintptr_t>& slot : m_systemSlots)
    slot.store(NOT_LOOKED_UP);

  for (std::atomic<const std::type_info*>& type : m_systemSlotTypes)
    type.store(nullptr, std::memory_order_relaxed);
}

bool Registry::isPending(Entity::EntityId id) const
{
  if (m_entitiesToBeAdded.empty())
    return false;

  const Entity probe{id, m_generations[id], m_entityDebugIds[id]};
  return m_entitiesToBeAdded.contains(probe);
}

void Registry::joinedFamily(Entity::EntityId id,
                            std::size_t componentId,
                            void* member)
{
  if (isExtended(m_families.root[componentId]))
    ensureMembers(componentId)[id] = member;

  const Signature before = m_entityComponentSignatures[id];
  const Signature& lineage = m_families.lineage[componentId];
  m_entityComponentSignatures[id] |= lineage;

  if (const Signature gained = lineage & ~before; gained.any())
    componentsChanged(id, before, gained);
}

RelationTable& Registry::keepRelationTable(std::unique_ptr<RelationTable> made)
{
  RelationTable& table = *m_relations.emplace_back(std::move(made));
  m_relationOf[table.relation] = &table;
  m_relationOf[table.targeted] = &table;
  m_relationBits.set(table.relation);
  m_targetedBits.set(table.targeted);

  if (table.onDeleteTarget == OnDeleteTarget::Delete)
    m_deleteTargetedBits.set(table.targeted);

  return table;
}

void Registry::leaveFamily(Entity::EntityId id, std::size_t componentId)
{
  const uint16_t type = memberType(id, componentId);
  const Signature before = m_entityComponentSignatures[id];
  const Signature lost = m_families.lineage[type];
  m_entityComponentSignatures[id] &= ~lost;
  componentsChanged(id, before, lost);

  if (std::vector<void*>* members = m_membersOf[m_families.root[type]])
    (*members)[id] = nullptr;

  m_componentPools[type]->remove(id);
}

void* Registry::leavingMember(Entity::EntityId id, std::size_t componentId)
{
  const std::vector<void*>* members = membersOf(componentId);

  if (!members || !(*members)[id])
    return nullptr;

  void* found = nullptr;
  forEachBit(
      m_families.derived[componentId] | Signature().set(componentId),
      [&](std::size_t type)
      {
        if (!found && type < m_componentPools.size() && m_componentPools[type])
          found = m_componentPools[type]->address(id);
      });
  return found;
}

Registry::Linked Registry::linkRelation(const Entity& source,
                                        const EntityView& target,
                                        RelationTable& table)
{
  if (!isValid(source) || detail::EntityAccess::registry(target) != this ||
      !target.isValid() || source.getId() == target.getId())
  {
    refuseRelation(source, target, table);
    return Linked::Refused;
  }

  const Entity::EntityId id = source.getId();
  const bool had = m_entityComponentSignatures[id].test(table.relation);
  const LinkNode* node = table.links.find(id);

  if (had && node && node->to == target.getId())
    return Linked::Same;

  // Linked but without R: its removal is under way, and this is one of its
  // hooks giving it R again.
  if (!had && node && node->to != NO_LINK)
  {
    LOG_ERROR(relationAction(table) + "entity " + std::to_string(id) +
              " is losing the relationship (this is from one of its removal "
              "hooks); nothing added");
    return Linked::Refused;
  }

  const LinkNode* above = table.links.find(target.getId());

  if (table.oneToOne && above && above->first != NO_LINK)
  {
    LOG_ERROR(relationAction(table) + "entity " +
              std::to_string(target.getId()) +
              " already has one, from entity " + std::to_string(above->first) +
              ", and takes one source; entity " + std::to_string(id) +
              " keeps what it had");
    return Linked::Refused;
  }

  // A retarget is a removal, with its hooks, and then an addition.
  if (had)
    unrelate(source, table);

  if (m_entityComponentSignatures[id].test(table.relation))
  {
    LOG_ERROR(relationAction(table) + "a removal hook of entity " +
              std::to_string(id) +
              " gave it the relationship again; nothing added");
    return Linked::Refused;
  }

  links::link(table.links, id, target.getId());
  ++table.changes;
  return Linked::Added;
}

void Registry::listChangedInLoop(const detail::QueryList& list,
                                 std::string_view terms) const
{
  std::string followers;

  for (const std::unique_ptr<System>& owned : m_systems)
  {
    const System& system = *owned;

    for (std::size_t i = 0; i < system.m_lists.size(); ++i)
      if (system.m_lists[i] == &list)
        followers += (followers.empty() ? "" : ", ") +
                     detail::readableTypeName(typeid(system)) +
                     (i == 0 ? " (its entities)" : " (an observer)");
  }

  LOG_ERROR("a query list changed while a loop went through it: " +
            detail::readableTypeName(terms) + ", the list of " +
            (followers.empty() ? std::string("no system") : followers) +
            ". The loop ends here in debug builds only, so release builds "
            "behave differently: never add or remove a component a list names "
            "while looping it; go through a copy");
}

uint32_t Registry::listOf(const QuerySignature& signature)
{
  const auto [found, made] = m_queryIndex.try_emplace(
      signature, static_cast<uint32_t>(m_querySignatures.size()));

  if (!made)
    return found->second;

  const uint32_t index = found->second;
  m_querySignatures.push_back(signature);
  m_queryFollowed.push_back(0);
  std::vector<Entity>& entities = m_queryLists.emplace_back().entities;
  const Signature named = signature.all | signature.any | signature.excluding;

  for (std::size_t componentId = 0; componentId < MAX_COMPONENTS; ++componentId)
    if (named.test(componentId))
      m_queriesNaming[componentId].push_back(index);

  for (Entity::EntityId id = 0; id < m_entityComponentSignatures.size(); ++id)
    if (alive(id) && !isPending(id) &&
        signature.matches(m_entityComponentSignatures[id]))
      entities.push_back(getEntity(id));

  return index;
}

void Registry::makeSceneData()
{
  for (const reflect::TypeInfo& type : reflect::types().types())
    if (type.kind == reflect::TypeKind::SceneData && type.sceneData.make)
      type.sceneData.make(*this);
}

void Registry::markRemoving(Entity::EntityId id)
{
  const Signature& components = m_entityComponentSignatures[id];

  if ((components & m_relationBits).none() &&
      (components & m_targetedBits).none())
    return;

  if (m_removing.size() < m_entityCount)
    m_removing.resize(m_entityCount, 0);

  if (m_removing[id] != 0)
    return;

  m_removing[id] = 1;
  m_marked.push_back(id);
}

bool Registry::mayJoinFamily(Entity::EntityId id,
                             std::size_t componentId,
                             std::string_view type) const
{
  const uint16_t held = memberType(id, componentId);

  if (held == detail::ComponentFamilies::NO_BASE || held == componentId)
    return true;

  LOG_ERROR("addComponent<" + detail::readableTypeName(type) + ">: entity " +
            std::to_string(id) +
            " already has another component of its family, and holds one at "
            "most; remove that one first");
  return false;
}

std::vector<void*>* Registry::membersOf(std::size_t componentId)
{
  const std::size_t root = m_families.root[componentId];

  if (m_membersOf[root])
    return m_membersOf[root];

  // None were made for it, but its root may have been held before any type
  // derived from it.
  const bool held =
      root < m_componentPools.size() && m_componentPools[root] != nullptr;
  return held ? &ensureMembers(componentId) : nullptr;
}

uint16_t Registry::memberType(Entity::EntityId id,
                              std::size_t componentId) const
{
  const std::size_t root = m_families.root[componentId];
  const Signature held = m_entityComponentSignatures[id] &
                         (m_families.derived[root] | Signature().set(root));
  uint16_t type = detail::ComponentFamilies::NO_BASE;

  // The one whose bases are all the rest.
  forEachBit(held,
             [&](std::size_t bit)
             {
               if (m_families.lineage[bit] == held)
                 type = static_cast<uint16_t>(bit);
             });
  return type;
}

void Registry::misreadRelation(const RelationTable& table,
                               Entity::EntityId id,
                               Misread why,
                               const char* call,
                               const std::source_location& where)
{
  // Logged once per call site and type, as a read in a loop would repeat it
  // every update. Only this error path allocates.
  static std::mutex mutex;
  static std::unordered_set<std::string> logged;
  const std::string at =
      std::string(where.file_name()) + ":" + std::to_string(where.line());

  {
    const std::lock_guard<std::mutex> lock(mutex);

    if (!logged.insert(at + " " + std::string(table.typeKey)).second)
      return;
  }

  const std::string type = detail::readableTypeName(table.typeKey);
  std::string what =
      std::string(call) + "<" + type + ">(): entity " + std::to_string(id);

  if (why == Misread::ManySources)
    what += " is a target of " + type +
            ", which takes many sources: walk relations<" + type + ">()";
  else if (table.oneToOne)
    what += " is at both ends of " + type + ": read target<" + type +
            ">() or source<" + type + ">()";
  else
    what += " is at both ends of " + type + ": read target<" + type +
            ">(), or walk relations<" + type + ">() for its sources";

  LOG_ERROR(what + "; giving an invalid view (" + at + ")");
}

void Registry::refuseAdd(const Entity& entity,
                         const char* action,
                         std::string_view type)
{
  const std::string what =
      std::string(action) + "<" + detail::readableTypeName(type) + ">: ";
  const Registry* registry = entity.registryOf();
  const auto id = entity.getId();
  std::string why;

  if (!registry || id == Entity::INVALID_ID)
    why = "the handle isn't an entity (a default-made Entity)";
  else if (id >= registry->m_generations.size() || !registry->alive(id))
    why = "entity " + std::to_string(id) + " was destroyed";
  else
    why = "entity " + std::to_string(id) +
          " was destroyed (its id now belongs to another entity)";

  LOG_ERROR(what + why + "; nothing added");
}

void Registry::refuseRelation(const Entity& source,
                              const EntityView& target,
                              const RelationTable& table) const
{
  const Registry* targetRegistry = detail::EntityAccess::registry(target);
  std::string why;

  if (!isValid(source))
    why = source.getId() == Entity::INVALID_ID
              ? "the source isn't an entity (a default-made Entity)"
              : "the source, entity " + std::to_string(source.getId()) +
                    ", was destroyed";
  else if (!targetRegistry || target.getId() == Entity::INVALID_ID)
    why = "the target isn't an entity (a default-made Entity)";
  else if (targetRegistry != this)
    why = "the target, entity " + std::to_string(target.getId()) +
          ", is in another registry";
  else if (!target.isValid())
    why = "the target, entity " + std::to_string(target.getId()) +
          ", was destroyed";
  else
    why =
        "entity " + std::to_string(source.getId()) + " can't be its own target";

  LOG_ERROR(relationAction(table) + why + "; nothing added");
}

std::string Registry::relationAction(const RelationTable& table)
{
  return "addRelation<" + detail::readableTypeName(table.typeKey) + ">: ";
}

void Registry::relationsRemoved(Entity::EntityId id, const Signature& had)
{
  // As a source: it leaves its target's list, and a target left with none
  // stops being targeted. One being removed too keeps its tag for its own
  // removal, which takes it out of the lists naming it.
  forEachBit(had & m_relationBits,
             [&](std::size_t relation)
             {
               RelationTable& table = *m_relationOf[relation];
               const Entity::EntityId target = links::unlink(table.links, id);

               if (target == NO_LINK)
                 return;

               ++table.changes;

               if (!removing(target))
                 settleEnd(target, table);
             });

  // As a target: each source left (a `remove` policy) loses the relationship
  // with its hooks, which read its data and an invalid target; one being
  // removed too is unlinked and left to its own removal.
  forEachBit(had & m_targetedBits,
             [&](std::size_t targeted)
             {
               RelationTable& table = *m_relationOf[targeted];
               std::vector<Entity::EntityId> sources;
               sources.swap(m_relationScratch);
               sources.clear();
               const LinkNode* node = table.links.find(id);

               for (Entity::EntityId source = node ? node->first : NO_LINK;
                    source != NO_LINK;
                    source = table.links.find(source)->next)
                 sources.push_back(source);

               for (const Entity::EntityId source : sources)
               {
                 // A hook run for an earlier source may have moved this one.
                 if (table.links.find(source)->to != id)
                   continue;

                 ++table.changes;

                 if (removing(source))
                 {
                   links::unlink(table.links, source);
                   continue;
                 }

                 // Its hooks read its data while it's still linked.
                 settleEnd(source, table, true);
                 links::unlink(table.links, source);
                 m_componentPools[table.relation]->remove(source);
               }

               sources.clear();

               if (sources.capacity() > m_relationScratch.capacity())
                 m_relationScratch.swap(sources);
             });
}

void Registry::relink(Entity::EntityId child, Entity::EntityId parent)
{
  if (m_links.nodes[child].to == parent)
    return;

  links::unlink(m_links.nodes, child);
  ++m_links.linkVersion;

  if (parent != NO_LINK)
    links::link(m_links.nodes, child, parent);
}

bool Registry::removing(Entity::EntityId id) const
{
  return !alive(id) || (id < m_removing.size() && m_removing[id] != 0);
}

void Registry::sceneDataMissing(std::string_view type)
{
  LOG_ERROR("requireSceneData<" + detail::readableTypeName(type) +
            ">: the scene has none (is the type registered? sfs-codegen "
            "registers every [[sfs::scene_data]] type it reads); made one at "
            "its defaults");
}

bool Registry::settleEnd(Entity::EntityId id,
                         RelationTable& table,
                         bool leavingSource,
                         bool leavingTarget)
{
  const LinkNode* node = table.links.find(id);
  const bool source = !leavingSource && node && node->to != NO_LINK;
  const bool target = !leavingTarget && node && node->first != NO_LINK;
  Signature& bits = m_entityComponentSignatures[id];
  const bool sourceChanges = bits.test(table.relation) != source;
  const bool targetChanges = bits.test(table.targeted) != target;
  const bool endChanges = bits.test(table.inRelation) != (source || target);

  if (!sourceChanges && !targetChanges && !endChanges)
    return false;

  const Signature before = bits;
  bits.set(table.relation, source);
  bits.set(table.targeted, target);
  bits.set(table.inRelation, source || target);
  return componentsChanged(id, before, before ^ bits);
}

void Registry::syncQueries(Entity::EntityId id,
                           const Signature& before,
                           bool wasIn,
                           const Signature& after,
                           bool isIn,
                           const std::vector<uint32_t>* lists)
{
  // A hook may change a component, which syncs again inside this sync: each
  // nesting depth has a scratch of its own, kept with its capacity.
  struct Depth
  {
    explicit Depth(uint32_t& depth) : depth(depth) { ++depth; }
    ~Depth() { --depth; }
    uint32_t& depth;
  };

  if (m_syncDepth == m_queryChanges.size())
    m_queryChanges.emplace_back();

  std::vector<QueryChange>& changes = m_queryChanges[m_syncDepth];
  const Depth nested(m_syncDepth);
  changes.clear();
  bool followed = false;
  const Entity entity = getEntity(id);
  const auto sync = [&](uint32_t index)
  {
    const QuerySignature& signature = m_querySignatures[index];
    const bool was = wasIn && signature.matches(before);
    const bool is = isIn && signature.matches(after);

    if (was == is)
      return;

    // Kept in id order, as a scan would list them.
    detail::QueryList& list = m_queryLists[index];
    std::vector<Entity>& entities = list.entities;
    auto at = std::lower_bound(entities.begin(),
                               entities.end(),
                               id,
                               [](const Entity& member, Entity::EntityId key)
                               { return member.getId() < key; });

    if (is)
      entities.insert(at, entity);
    else if (at != entities.end() && at->getId() == id)
      entities.erase(at);

    ++list.version;
    changes.push_back({&list, is});
    followed = followed || m_queryFollowed[index] != 0;
  };

  if (lists)
    for (const uint32_t index : *lists)
      sync(index);
  else
    for (uint32_t index = 0; index < m_querySignatures.size(); ++index)
      sync(index);

  if (followed)
    for (std::size_t s = 0; s < m_systems.size(); ++s)
    {
      System& system = *m_systems[s];

      for (std::size_t i = 0; i < system.m_lists.size(); ++i)
        for (const QueryChange& change : changes)
        {
          if (change.list != system.m_lists[i])
            continue;

          if (change.joined)
            system.tellJoined(i, entity);
          else
            system.tellLeft(i, entity);

          break;
        }
    }
}

void Registry::unlinkRemoved(Entity::EntityId id)
{
  const LinkNode& node = m_links.nodes[id];

  if (node.to == NO_LINK && node.first == NO_LINK)
    return;

  links::unlink(m_links.nodes, id);
  links::orphanSources(m_links.nodes, id);
  ++m_links.linkVersion;
}

void Registry::unrelate(const Entity& source, RelationTable& table)
{
  const Entity::EntityId id = source.getId();

  if (!m_entityComponentSignatures[id].test(table.relation))
    return;

  // Each end's bits change while the data and the link are still there for
  // its hooks: the source's first, so a hook can't give it R back as it
  // goes (a linked source without R's bit is one losing it), then the
  // target's, when this was its last source.
  bool hooked = settleEnd(id, table, true);
  const LinkNode* node = table.links.find(id);
  const Entity::EntityId linkedTo = node ? node->to : NO_LINK;

  if (linkedTo != NO_LINK && node->next == NO_LINK && alive(linkedTo) &&
      table.links.find(linkedTo)->first == id)
    hooked = settleEnd(linkedTo, table, false, true) || hooked;

  const Entity::EntityId target = links::unlink(table.links, id);
  ++table.changes;
  m_componentPools[table.relation]->remove(id);

  // Hooks that ran may have joined either end to R again.
  if (!hooked)
    return;

  settleEnd(id, table);

  if (target != NO_LINK && alive(target))
    settleEnd(target, table);
}

} // namespace sfs
