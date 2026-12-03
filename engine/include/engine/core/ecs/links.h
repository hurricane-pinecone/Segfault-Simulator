#pragma once

// Links between entities, kept by the Registry by entity id: the one link
// algorithm the hierarchy (a child to its parent) and every relationship type
// (a source to its target) share. Each entity has a 16-byte node: what it
// links to, and as a target its first source; a target's sources are a list in
// id order through their nodes. The hierarchy keeps a node for every id (dense
// links); a relationship type keeps pages of 64 nodes, made the first time it
// touches one (paged links). Engine-internal: game code reads links through
// hierarchy.h and relations.h.

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/pool.h"
#include "engine/core/ecs/relationTraits.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace sfs
{

class Registry;

/** No entity: an unlinked node's target, a target's empty list, a list's end.
 */
inline constexpr Entity::EntityId NO_LINK = Entity::InvalidId;

/**
 * One entity's links, by its id: 16 bytes, so a walk is one cache access per
 * hop. A target's sources are kept in id order.
 */
struct LinkNode
{
  /** What it links to (the hierarchy: its parent); NO_LINK for none. */
  Entity::EntityId to = NO_LINK;
  /** As a target, its first (lowest id) source; NO_LINK when it has none. */
  Entity::EntityId first = NO_LINK;
  /** The next source of its target; NO_LINK for the last (and when unlinked).
   */
  Entity::EntityId next = NO_LINK;
  /**
   * The previous source of its target. A first source's is its target's last
   * source, so appending needs no other field. NO_LINK when unlinked.
   */
  Entity::EntityId prev = NO_LINK;
};

/** Links with a node for every id (the hierarchy's). */
using DenseLinks = std::vector<LinkNode>;

/**
 * Links in pages of 64 nodes, a page made the first time a link touches one
 * of its ids (a relationship type's): 1 KiB a page, nothing for the ids a type
 * never links.
 */
class PagedLinks
{
public:
  /**
   * The node of `id`, its page made (its nodes unlinked) if it has none.
   * @param id an entity id
   * @return its node
   */
  LinkNode& at(Entity::EntityId id);

  /**
   * The bytes its pages take, for the benches' memory report.
   * @return the pages' size plus the page table's
   */
  std::size_t bytes() const;

  /**
   * The node of `id`, for reading.
   * @param id an entity id
   * @return its node, or null when its page was never made (it's unlinked)
   */
  const LinkNode* find(Entity::EntityId id) const
  {
    const std::size_t page = id / PAGE_SIZE;
    return page < m_pages.size() && m_pages[page]
               ? &(*m_pages[page])[id % PAGE_SIZE]
               : nullptr;
  }

  /**
   * Steps a walk along a target's sources, from the node of source `id` to the
   * next source's: within a page, from the node itself, so a hop is one load
   * as in dense links.
   * @param id the source's id; becomes the next source's (NO_LINK at the end)
   * @param node its node; becomes the next source's (null at the end)
   */
  void step(Entity::EntityId& id, const LinkNode*& node) const
  {
    const Entity::EntityId next = node->next;
    node = next != NO_LINK && next / PAGE_SIZE == id / PAGE_SIZE
               ? node + (next - id)
               : find(next);
    id = next;
  }

  /** How many nodes a page holds. */
  static constexpr std::size_t PAGE_SIZE = 64;

private:
  using Page = std::array<LinkNode, PAGE_SIZE>;

  std::vector<std::unique_ptr<Page>> m_pages;
};

/**
 * What the Registry keeps for one relationship type R (relations.h): its
 * links, by entity id, and what it is. Made the first time R is used.
 */
struct RelationTable
{
  /** The sources' links to their targets. */
  PagedLinks links;
  /** Goes up at every link change (Registry::relationChanges<R>()). */
  uint64_t changes = 0;
  /** R's type key, for logs. */
  std::string_view typeKey;
  /**
   * Fills (true) or empties (false) the Targeted<R> slot of an entity id as
   * its bit is set or cleared, so an Any<...> row finds it.
   */
  void (*fillTargeted)(IPool& pool, Entity::EntityId id, bool on) = nullptr;
  /** The Targeted<R> storage fillTargeted() fills. */
  IPool* targetedPool = nullptr;
  /** R's component id. */
  uint16_t relation = 0;
  /** Targeted<R>'s component id. */
  uint16_t targeted = 0;
  /** What the sources do when a target is destroyed. */
  OnDeleteTarget onDeleteTarget = OnDeleteTarget::Remove;
  /** Whether a target takes at most one source. */
  bool oneToOne = false;
};

namespace links
{

/** The node of `id` in dense links. */
inline LinkNode& node(DenseLinks& links, Entity::EntityId id)
{
  return links[id];
}

/** The node of `id` in paged links, its page made if it has none. */
inline LinkNode& node(PagedLinks& links, Entity::EntityId id)
{
  return links.at(id);
}

/**
 * Links `source`, which links to nothing, to `target`, among the target's
 * sources in id order: appended in O(1), as loads and spawns make sources in
 * rising id order; a reused lower id walks back to its place.
 * @param links the links
 * @param source the source's id, unlinked
 * @param target the target's id
 */
template <typename TLinks>
void link(TLinks& links, Entity::EntityId source, Entity::EntityId target)
{
  LinkNode& at = node(links, source);
  LinkNode& above = node(links, target);
  at.to = target;

  if (above.first == NO_LINK)
  {
    above.first = source;
    at.prev = source;
    return;
  }

  const Entity::EntityId first = above.first;
  const Entity::EntityId last = node(links, first).prev;

  if (source < first)
  {
    at.next = first;
    at.prev = last;
    node(links, first).prev = source;
    above.first = source;
    return;
  }

  Entity::EntityId before = last;

  while (before > source)
    before = node(links, before).prev;

  at.prev = before;
  at.next = node(links, before).next;

  if (at.next != NO_LINK)
    node(links, at.next).prev = source;
  else
    node(links, first).prev = source;

  node(links, before).next = source;
}

/**
 * Takes `source` out of its target's sources, leaving it linked to nothing.
 * @param links the links
 * @param source the source's id
 * @return the target it was linked to; NO_LINK when it was linked to none
 */
template <typename TLinks>
Entity::EntityId unlink(TLinks& links, Entity::EntityId source)
{
  LinkNode& at = node(links, source);
  const Entity::EntityId target = at.to;

  if (target == NO_LINK)
    return NO_LINK;

  LinkNode& above = node(links, target);

  if (above.first == source)
  {
    // The first source's prev is the last source, which stays so.
    above.first = at.next;

    if (at.next != NO_LINK)
      node(links, at.next).prev = at.prev;
  }
  else
  {
    node(links, at.prev).next = at.next;

    if (at.next != NO_LINK)
      node(links, at.next).prev = at.prev;
    else
      node(links, above.first).prev = at.prev;
  }

  at.to = NO_LINK;
  at.next = NO_LINK;
  at.prev = NO_LINK;
  return target;
}

/**
 * Unlinks every source of `target` at once, leaving each linked to nothing
 * and the target with none: what a removed parent's children become.
 * @param links the links
 * @param target the target's id
 */
template <typename TLinks>
void orphanSources(TLinks& links, Entity::EntityId target)
{
  LinkNode& above = node(links, target);

  for (Entity::EntityId source = above.first; source != NO_LINK;)
  {
    LinkNode& orphan = node(links, source);
    source = orphan.next;
    orphan.to = NO_LINK;
    orphan.next = NO_LINK;
    orphan.prev = NO_LINK;
  }

  above.first = NO_LINK;
}

} // namespace links

} // namespace sfs
