#pragma once

// A relationship's target side (docs/core/relationships): the sources that
// point at an entity, walked from the links the registry keeps, and their
// cleanup. The source side is on Entity (addRelation, removeRelation, target,
// hasRelation). What these give is read-only (EntityView, const components):
// code reads what it reaches, and changes only what it was handed or holds in
// its own lists. Main thread only, as the hierarchy is.

#include "engine/core/ecs/component.h"
#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/links.h"
#include "engine/core/ecs/linkWalks.h"
#include "engine/core/ecs/query.h"
#include "engine/core/ecs/queryView.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/relationTraits.h"

#include <cstddef>
#include <iterator>
#include <tuple>
#include <type_traits>
#include <vector>

namespace sfs
{

namespace detail
{

/**
 * Where a walk of `target`'s sources of R begins: the registry, a step over
 * R's links and the first source.
 * @param target the target
 * @return the registry (null when the target isn't valid or R was never
 *         used), the step, and the first source's id (NO_LINK: none)
 */
template <typename R>
std::tuple<Registry*, PagedStep, Entity::EntityId>
relationWalk(const EntityView& target)
{
  (void)sizeof(RequireRelation<R>);
  Registry* registry = EntityAccess::registry(target);

  if (!registry || !target.isValid())
    return {nullptr, PagedStep(), NO_LINK};

  const RelationTable* table =
      registry->relationTable(Component<std::remove_cv_t<R>>::getId());

  if (!table)
    return {nullptr, PagedStep(), NO_LINK};

  const LinkNode* node = table->links.find(target.getId());
  return {registry, PagedStep{&table->links}, node ? node->first : NO_LINK};
}

} // namespace detail

namespace relations
{

/**
 * A target's sources of one relationship type, in id order, as a forward
 * range of EntityView (sourcesOf<R>()): see LinkRange.
 */
using SourceRange = LinkRange<EntityView, detail::PagedStep>;

/**
 * A target's sources that match TTerms, in id order, as read-only rows
 * (sourcesOf<R, Terms...>()): see LinkRows and ViewRow.
 */
template <typename... TTerms>
using SourceRows =
    LinkRows<ViewRow<typename detail::ConstTerm<TTerms>::type...>,
             detail::PagedStep,
             typename detail::ConstTerm<TTerms>::type...>;

/**
 * The sources of relationship R that point at `target`, in id order: `for
 * (const sfs::EntityView& member : sourcesOf<MemberOf>(team))`. Cost: O(1)
 * to make, one node read a source to walk, no allocation.
 * @param target the target
 * @return its sources; empty for a target that isn't valid
 */
template <typename R>
SourceRange sourcesOf(const EntityView& target)
{
  const auto [registry, step, first] = detail::relationWalk<R>(target);
  return registry ? SourceRange(registry, step, first) : SourceRange();
}

/**
 * The sources of R pointing at `target` that match the terms, as read-only
 * rows (see SourceRows).
 * @param target the target
 * @return its matching sources; empty for a target that isn't valid
 */
template <typename R, typename TTerm, typename... TTerms>
SourceRows<TTerm, TTerms...> sourcesOf(const EntityView& target)
{
  const auto [registry, step, first] = detail::relationWalk<R>(target);
  return registry ? SourceRows<TTerm, TTerms...>(registry, step, first)
                  : SourceRows<TTerm, TTerms...>();
}

/**
 * The first source of R (in id order) pointing at `target`: for a
 * `one_to_one` type, its only one.
 * @param target the target
 * @return it, or an invalid view when it has none
 */
template <typename R>
EntityView sourceOf(const EntityView& target)
{
  const SourceRange sources = sourcesOf<R>(target);
  return sources.empty() ? EntityView() : *sources.begin();
}

/**
 * The first source of R (in id order) pointing at `target` that matches the
 * terms, e.g. findSource<MemberOf, Captain>(team).
 * @param target the target
 * @return it, or an invalid view when none matches
 */
template <typename R, typename TTerm, typename... TTerms>
EntityView findSource(const EntityView& target)
{
  return detail::firstOf(sourcesOf<R, TTerm, TTerms...>(target));
}

/**
 * Every source of R pointing at `target` that matches the terms, in id
 * order, into `out` (cleared first), so a buffer kept and reused allocates
 * nothing; a copy to walk while changing the relationship.
 * @param target the target
 * @param out the sources
 */
template <typename R, typename... TTerms>
void findSources(const EntityView& target, std::vector<EntityView>& out)
{
  if constexpr (sizeof...(TTerms) == 0)
  {
    out.clear();

    for (const EntityView& source : sourcesOf<R>(target))
      out.push_back(source);
  }
  else
    detail::collect(sourcesOf<R, TTerms...>(target), out);
}

/**
 * Whether any source of R points at `target`: one signature bit
 * (Targeted<R>).
 * @param target the target
 * @return false for a target that isn't valid
 */
template <typename R>
bool isTargeted(const EntityView& target)
{
  (void)sizeof(detail::RequireRelation<R>);
  return target.hasComponent<Targeted<std::remove_cv_t<R>>>();
}

/**
 * Every source of R pointing at `target` loses it, in id order, each with its
 * removal hooks, as removeRelation<R>() on each would (it walks a copy).
 * Nothing for a target that isn't valid.
 * @param target the target
 */
template <typename R>
void clearSources(const Entity& target)
{
  (void)sizeof(detail::RequireRelation<R>);

  if (Registry* registry = detail::EntityAccess::registry(target))
    registry->clearSources(
        target,
        static_cast<std::size_t>(Component<std::remove_cv_t<R>>::getId()));
}

} // namespace relations

template <typename R>
LinkRange<Entity, detail::PagedStep>
Registry::sourcesOf(const EntityView& target)
{
  const auto [registry, step, first] = detail::relationWalk<R>(target);
  return registry == this
             ? LinkRange<Entity, detail::PagedStep>(this, step, first)
             : LinkRange<Entity, detail::PagedStep>();
}

template <typename R>
Entity Registry::sourceOf(const EntityView& target)
{
  const LinkRange<Entity, detail::PagedStep> sources = sourcesOf<R>(target);
  return sources.empty() ? Entity() : *sources.begin();
}

template <typename R, typename TTerm, typename... TTerms>
LinkRows<QueryRow<TTerm, TTerms...>, detail::PagedStep, TTerm, TTerms...>
Registry::sourcesOf(const EntityView& target)
{
  using Rows =
      LinkRows<QueryRow<TTerm, TTerms...>, detail::PagedStep, TTerm, TTerms...>;
  const auto [registry, step, first] = detail::relationWalk<R>(target);
  return registry == this ? Rows(this, step, first) : Rows();
}

template <typename R, typename... TTerms>
void Registry::findSources(const EntityView& target, std::vector<Entity>& out)
{
  if constexpr (sizeof...(TTerms) == 0)
  {
    out.clear();

    for (const Entity& source : sourcesOf<R>(target))
      out.push_back(source);
  }
  else
    detail::collect(sourcesOf<R, TTerms...>(target), out);
}

} // namespace sfs
