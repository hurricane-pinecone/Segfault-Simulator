#include "engine/core/ecs/componentFamily.h"

#include "engine/core/ecs/entityDeclaration.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/typeKey.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

namespace sfs::detail
{

namespace
{

// The table, every component starting as its own root.
ComponentFamilies& table()
{
  static ComponentFamilies families = []
  {
    ComponentFamilies made;
    made.base.fill(ComponentFamilies::NO_BASE);
    made.flags.fill(0);

    for (std::size_t id = 0; id < MAX_COMPONENTS; ++id)
    {
      made.root[id] = static_cast<uint16_t>(id);
      made.lineage[id].set(id);
    }

    return made;
  }();
  return families;
}

// How many live registries store each component type.
std::array<std::atomic<int>, MAX_COMPONENTS>& pools()
{
  static std::array<std::atomic<int>, MAX_COMPONENTS> counts{};
  return counts;
}

// Works root, lineage, derived and the family flags out from the base links.
void rebuild(ComponentFamilies& families)
{
  families.flags.fill(0);
  families.derived.fill(Signature());

  for (std::size_t id = 0; id < MAX_COMPONENTS; ++id)
  {
    families.lineage[id].reset();
    families.lineage[id].set(id);
    std::size_t at = id;

    while (families.base[at] != ComponentFamilies::NO_BASE)
    {
      families.flags[id] |= ComponentFamilies::Derived;
      at = families.base[at];
      families.lineage[id].set(at);
      families.derived[at].set(id);
      families.flags[at] |= ComponentFamilies::Extended;
    }

    families.root[id] = static_cast<uint16_t>(at);
  }
}

// Why a type can't have this base, or empty when it can.
std::string
whyNot(const ComponentFamilies& families, std::size_t component, uint16_t base)
{
  const Signature moving =
      families.derived[component] | Signature().set(component);
  std::size_t below = 1;

  for (std::size_t id = 0; id < MAX_COMPONENTS; ++id)
  {
    if (!moving.test(id))
      continue;

    if (pools()[id].load() > 0)
      return "a scene already holds one, or a type derived from it. Declare "
             "components before making a scene";

    below = std::max(below, (families.lineage[id] & moving).count());
  }

  if (base == ComponentFamilies::NO_BASE)
    return {};

  if (moving.test(base))
    return "it would be its own base";

  if (families.lineage[base].count() + below >
      static_cast<std::size_t>(ComponentFamilies::MAX_CHAIN))
    return "a chain of components has " +
           std::to_string(ComponentFamilies::MAX_CHAIN) + " types at most";

  return {};
}

} // namespace

const ComponentFamilies& componentFamilies() { return table(); }

void countComponentPools(std::size_t component, int change)
{
  pools()[component] += change;
}

bool declareFamily(std::size_t component,
                   uint16_t base,
                   std::string_view typeKey)
{
  static std::mutex mutex;
  const std::scoped_lock lock(mutex);
  ComponentFamilies& families = table();

  if (families.base[component] == base)
    return true;

  if (const std::string why = whyNot(families, component, base); !why.empty())
  {
    LOG_ERROR("Component " + readableTypeName(typeKey) +
              " can't be given its base: " + why);
    return false;
  }

  families.base[component] = base;
  rebuild(families);
  return true;
}

} // namespace sfs::detail
