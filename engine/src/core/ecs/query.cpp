#include "engine/core/ecs/query.h"

#include "engine/core/ecs/componentFamily.h"
#include "engine/core/ecs/entityDeclaration.h"

#include <array>
#include <cstddef>

namespace sfs
{

namespace
{

// The components of `set` with none of `related[component]` in `among`.
Signature unrelated(const Signature& set,
                    const std::array<Signature, MAX_COMPONENTS>& related,
                    const Signature& among)
{
  Signature kept = set;

  for (std::size_t id = 0; id < MAX_COMPONENTS; ++id)
  {
    if (!set.test(id))
      continue;

    Signature others = related[id];
    others.reset(id);

    if ((others & among).any())
      kept.reset(id);
  }

  return kept;
}

// `set` with every component's `related` ones added.
Signature withRelated(const Signature& set,
                      const std::array<Signature, MAX_COMPONENTS>& related)
{
  Signature all = set;

  for (std::size_t id = 0; id < MAX_COMPONENTS; ++id)
    if (set.test(id))
      all |= related[id];

  return all;
}

} // namespace

QuerySignature QuerySignature::canonical() const
{
  const detail::ComponentFamilies& families = detail::componentFamilies();
  QuerySignature result = *this;
  result.any = unrelated(any, families.lineage, any);

  if (result.any.count() == 1)
  {
    result.all |= result.any;
    result.any.reset();
  }
  else if ((result.any & withRelated(result.all, families.lineage)).any())
    result.any.reset();

  result.all = unrelated(result.all, families.derived, result.all);
  result.excluding = unrelated(excluding, families.lineage, excluding);
  return result;
}

bool QuerySignature::implies(const QuerySignature& other) const
{
  const detail::ComponentFamilies& families = detail::componentFamilies();
  const Signature has = withRelated(all, families.lineage);

  if ((other.all & ~has).any() ||
      (other.excluding & ~withRelated(excluding, families.derived)).any())
    return false;

  return other.any.none() || (other.any & has).any() ||
         (any.any() &&
          (any & ~withRelated(other.any, families.derived)).none());
}

} // namespace sfs
