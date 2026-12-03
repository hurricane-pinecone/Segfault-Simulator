#pragma once

// Walks along the registry's links (links.h), in id order: a parent's
// children (the hierarchy's dense links) and a target's sources (a
// relationship's paged links). One walk serves both, given how it steps from
// one node to the next; what it yields is a handle (an Entity, or a read-only
// EntityView) or a row of a query's terms (a QueryRow, or a read-only
// ViewRow). hierarchy.h and relations.h name the walks they give out.

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/links.h"
#include "engine/core/ecs/query.h"
#include "engine/core/ecs/queryView.h"
#include "engine/core/ecs/registry.h"

#include <cstddef>
#include <iterator>
#include <tuple>
#include <type_traits>
#include <vector>

namespace sfs
{

template <typename... TTerms>
class ViewRow;

namespace detail
{

/**
 * A term as a read-only walk binds it: components const, Any members const,
 * the rest as written.
 */
template <typename TTerm>
struct ConstTerm
{
  using type = const TTerm;
};
template <typename... Ts>
struct ConstTerm<Any<Ts...>>
{
  using type = Any<const Ts...>;
};
template <typename... Ts>
struct ConstTerm<With<Ts...>>
{
  using type = With<Ts...>;
};
template <typename... Ts>
struct ConstTerm<Excluding<Ts...>>
{
  using type = Excluding<Ts...>;
};
template <typename... Ts>
struct ConstTerm<Query<Ts...>>
{
  using type = Query<typename ConstTerm<Ts>::type...>;
};
template <typename R>
struct ConstTerm<Target<R>>
{
  using type = Target<R>;
};

/** What a read-only row gives for a binding: a view for an entity. */
template <typename TResult>
struct ViewResult
{
  using type = TResult;
};
template <>
struct ViewResult<Entity>
{
  using type = EntityView;
};

/**
 * Steps along dense links (the hierarchy's): the node is read by id each hop,
 * so entities created during a walk (which grow the links) don't move it.
 */
struct DenseStep
{
  /**
   * The id after `id` in its list.
   * @param id a linked id
   * @return the next one; NO_LINK at the end
   */
  Entity::EntityId next(Entity::EntityId id) { return (*links)[id].next; }

  /** A walk begins at `id`: nothing to keep. */
  void start(Entity::EntityId) {}

  /** The links walked. */
  const DenseLinks* links = nullptr;
};

/**
 * Steps along paged links (a relationship's): a hop within a page reads the
 * next node from the current one, so it costs one load as a dense hop does.
 * Pages never move, so creating entities during a walk is safe.
 */
struct PagedStep
{
  /**
   * The id after `id` in its list.
   * @param id the current id, whose node is `node`
   * @return the next one; NO_LINK at the end
   */
  Entity::EntityId next(Entity::EntityId id)
  {
    links->step(id, node);
    return id;
  }

  /** A walk begins at `id`: its node is found once. */
  void start(Entity::EntityId id) { node = links ? links->find(id) : nullptr; }

  /** The links walked. */
  const PagedLinks* links = nullptr;
  /** The current id's node. */
  const LinkNode* node = nullptr;
};

/** The ComponentRow of a read-only row, its terms already const. */
template <typename... TTerms>
struct ComponentRowOf<ViewRow<TTerms...>>
{
  using type = ComponentRow<TTerms...>;
};

} // namespace detail

/**
 * One entity of a read-only typed walk (relations::sourcesOf<R, Terms>(), a
 * view's childrenOf<Terms>()):
 * it unpacks as [entity, bound components...], the entity an EntityView and
 * the components const (a Target<R2> term binds a view too). A row binding
 * exactly one component, a required one, converts to it. It's valid for the
 * loop step that made it.
 */
template <typename... TTerms>
class ViewRow : public detail::RowBase<TTerms...>
{
public:
  using detail::RowBase<TTerms...>::RowBase;

  /** The row's source. */
  EntityView entity() const { return *this->m_entity; }

  /**
   * Element I of the row's unpacking.
   * @return 0: the source; then each bound component in term order, const
   */
  template <std::size_t I>
  decltype(auto) get() const
  {
    if constexpr (I == 0)
      return EntityView(*this->m_entity);
    else
    {
      using Bound = std::tuple_element_t<
          I - 1,
          typename detail::RowBase<TTerms...>::Fetch::Bindings>;
      using Result = typename detail::ViewResult<
          typename detail::Fetch<Bound>::Result>::type;
      return static_cast<Result>(
          this->m_fetch->template fetch<I - 1>(this->m_entity->getId()));
    }
  }

  /** The row's source, for loops that go through the sources alone. */
  operator EntityView() const { return *this->m_entity; }
};

/**
 * A list of linked entities in id order (a parent's children, a target's
 * sources), as a forward range of THandle (Entity, or the read-only
 * EntityView). It reads the links as it goes and allocates nothing. Changing
 * the links being walked (reparenting the children, adding or removing the
 * relationship) isn't safe while walking: walk a copy.
 */
template <typename THandle, typename TStep>
class LinkRange
{
public:
  class iterator
  {
  public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = THandle;
    using difference_type = std::ptrdiff_t;
    using pointer = void;
    using reference = THandle;

    iterator() = default;
    /** At `id` (NO_LINK: the end), stepping with `step`. */
    iterator(Registry* registry, TStep step, Entity::EntityId id)
        : m_registry(registry), m_step(step), m_id(id)
    {
      if (m_id != NO_LINK)
        m_step.start(m_id);
    }

    /** The entity here. */
    THandle operator*() const { return m_registry->getEntity(m_id); }
    iterator& operator++()
    {
      m_id = m_step.next(m_id);
      return *this;
    }
    iterator operator++(int)
    {
      iterator before = *this;
      ++*this;
      return before;
    }
    bool operator==(const iterator& other) const { return m_id == other.m_id; }

  private:
    Registry* m_registry = nullptr;
    TStep m_step;
    Entity::EntityId m_id = NO_LINK;
  };

  LinkRange() = default;
  /** The list beginning at `first` (NO_LINK: empty). */
  LinkRange(Registry* registry, TStep step, Entity::EntityId first)
      : m_registry(registry), m_step(step), m_first(first)
  {
  }

  iterator begin() const { return {m_registry, m_step, m_first}; }
  /** Whether the list is empty. */
  bool empty() const { return m_first == NO_LINK; }
  iterator end() const { return {m_registry, m_step, NO_LINK}; }

private:
  Registry* m_registry = nullptr;
  TStep m_step;
  Entity::EntityId m_first = NO_LINK;
};

/**
 * The entities of a list of links (a parent's children, a target's sources)
 * that match TTerms (as a query matches them), in id order, as TRow (the
 * QueryRow of the terms, or the read-only ViewRow): rows that unpack the
 * terms' components as a query's do. Unlike a query it includes entities
 * still waiting for their first flush. It reads the links as it goes and
 * allocates nothing; per entity, one signature test plus the fetches bound.
 * Changing the links, or the terms' components, while walking isn't safe:
 * walk a copy.
 */
template <typename TRow, typename TStep, typename... TTerms>
class LinkRows
{
public:
  class iterator
  {
  public:
    using iterator_concept = std::forward_iterator_tag;
    using iterator_category = std::input_iterator_tag;
    using value_type = TRow;
    using difference_type = std::ptrdiff_t;
    using reference = TRow;

    iterator() = default;
    /** At the first match at or after `id`, stepping with `step`. */
    iterator(Registry* registry, TStep step, Entity::EntityId id)
        : m_registry(registry), m_fetch(*registry), m_step(step), m_id(id)
    {
      if (m_id != NO_LINK)
        m_step.start(m_id);

      settle();
    }

    /** The row of the entity here, valid for this step. */
    TRow operator*() const { return {&m_current, &m_fetch}; }
    iterator& operator++()
    {
      m_id = m_step.next(m_id);
      settle();
      return *this;
    }
    iterator operator++(int)
    {
      iterator before = *this;
      ++*this;
      return before;
    }
    bool operator==(const iterator& other) const { return m_id == other.m_id; }

  private:
    // Moves on to the first matching entity at or after m_id.
    void settle()
    {
      const QuerySignature& signature = detail::querySignature<TTerms...>();

      while (m_id != NO_LINK && !m_registry->matches(m_id, signature))
        m_id = m_step.next(m_id);

      if (m_id != NO_LINK)
        m_current = m_registry->getEntity(m_id);
    }

    Registry* m_registry = nullptr;
    typename TRow::Fetch m_fetch;
    TStep m_step;
    Entity::EntityId m_id = NO_LINK;
    Entity m_current;
  };

  LinkRows() = default;
  /** The list beginning at `first` (NO_LINK: empty). */
  LinkRows(Registry* registry, TStep step, Entity::EntityId first)
      : m_registry(registry), m_step(step), m_first(first)
  {
  }

  iterator begin() const
  {
    return m_registry ? iterator(m_registry, m_step, m_first) : iterator();
  }
  /**
   * The same rows without their entity: `for (auto [wheel, transform] :
   * childrenOf<Wheel, TransformComponent>(root).components())`.
   */
  ComponentView<LinkRows> components() const
  {
    return ComponentView<LinkRows>(*this);
  }
  /** Whether no entity matches. */
  bool empty() const { return begin() == end(); }
  iterator end() const { return {}; }

private:
  Registry* m_registry = nullptr;
  TStep m_step;
  Entity::EntityId m_first = NO_LINK;
};

namespace detail
{

/**
 * The first row's entity of a walk (findChild(), findSource()).
 * @param rows the walk
 * @return its first entity, as the row gives it; invalid when it's empty
 */
template <typename TRows>
auto firstOf(const TRows& rows)
{
  using Handle = std::remove_cvref_t<decltype((*rows.begin()).entity())>;
  const auto first = rows.begin();
  return first == rows.end() ? Handle() : Handle((*first).entity());
}

/**
 * Every entity of a walk, in its order, into `out` (cleared first), so a
 * buffer kept and reused allocates nothing (findChildren(), findSources()).
 * @param rows the walk
 * @param out the entities
 */
template <typename TRows, typename THandle>
void collect(const TRows& rows, std::vector<THandle>& out)
{
  out.clear();

  for (const auto& row : rows)
    out.push_back(row.entity());
}

} // namespace detail

} // namespace sfs

template <typename... TTerms>
struct std::tuple_size<sfs::ViewRow<TTerms...>>
    : std::integral_constant<std::size_t,
                             1 + sfs::detail::Fetchers<TTerms...>::count>
{
};

template <typename... TTerms>
struct std::tuple_element<0, sfs::ViewRow<TTerms...>>
{
  using type = sfs::EntityView;
};

template <std::size_t I, typename... TTerms>
struct std::tuple_element<I, sfs::ViewRow<TTerms...>>
{
  using type = typename sfs::detail::ViewResult<
      typename sfs::detail::Fetch<std::tuple_element_t<
          I - 1,
          typename sfs::detail::Fetchers<TTerms...>::Bindings>>::Result>::type;
};
