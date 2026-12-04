#pragma once

// The entities at the other end of one entity's relationship
// (Entity::relations<R>(), docs/core/relationships): its target, then its
// sources, read from the registry's links as the walk goes.
// IWYU pragma: private, include "engine/core/ecs/entity.h"

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/links.h"

#include <cstddef>
#include <iterator>

namespace sfs
{

/**
 * The entities at the other end of one entity's relationship R, as a forward
 * range of read-only EntityViews: its target first, when it's a source, then
 * its sources in id order, when it's a target (both, for an entity in the
 * middle of a chain). It reads the links as it goes and allocates nothing.
 * Changing R's links while walking (adding or removing R) isn't safe: walk a
 * copy. Main thread only.
 */
class RelationRange
{
public:
  class iterator
  {
  public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = EntityView;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    using reference = EntityView;

    iterator() = default;
    /**
     * At the target `target` (NO_LINK: none), then the sources from
     * `firstSource` (NO_LINK: none), along `links`.
     */
    iterator(Registry* registry,
             const PagedLinks* links,
             Entity::EntityId target,
             Entity::EntityId firstSource)
        : m_registry(registry), m_links(links), m_firstSource(firstSource)
    {
      if (target == NO_LINK)
      {
        enterSources();
        return;
      }

      m_id = target;
      m_atTarget = true;
    }

    /** The entity here, as a view. */
    EntityView operator*() const
    {
      return detail::EntityAccess::entityAt(*m_registry, m_id);
    }

    iterator& operator++()
    {
      if (m_atTarget)
      {
        m_atTarget = false;
        enterSources();
        return *this;
      }

      m_links->step(m_id, m_node);
      return *this;
    }

    iterator operator++(int)
    {
      iterator before = *this;
      ++*this;
      return before;
    }

    bool operator==(const iterator& other) const
    {
      return m_id == other.m_id && m_atTarget == other.m_atTarget;
    }

  private:
    // Moves on to the first source, or the end when there's none.
    void enterSources()
    {
      m_id = m_firstSource;
      m_node = m_id != NO_LINK ? m_links->find(m_id) : nullptr;
    }

    Registry* m_registry = nullptr;
    const PagedLinks* m_links = nullptr;
    const LinkNode* m_node = nullptr;
    Entity::EntityId m_id = NO_LINK;
    Entity::EntityId m_firstSource = NO_LINK;
    bool m_atTarget = false;
  };

  /** An empty range. */
  RelationRange() = default;

  /**
   * The range of `target` (NO_LINK: none) and the sources from
   * `firstSource` (NO_LINK: none), along R's links.
   */
  RelationRange(Registry* registry,
                const PagedLinks* links,
                Entity::EntityId target,
                Entity::EntityId firstSource)
      : m_registry(registry), m_links(links), m_target(target),
        m_firstSource(firstSource)
  {
  }

  iterator begin() const
  {
    return {m_registry, m_links, m_target, m_firstSource};
  }

  /** Whether there's no entity at the other end. */
  bool empty() const { return m_target == NO_LINK && m_firstSource == NO_LINK; }

  iterator end() const { return {}; }

private:
  Registry* m_registry = nullptr;
  const PagedLinks* m_links = nullptr;
  Entity::EntityId m_target = NO_LINK;
  Entity::EntityId m_firstSource = NO_LINK;
};

} // namespace sfs
