#include "engine/runtime/facilities/jobs.h"

#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/registry.h"

#include <typeinfo>

namespace sfs::facility
{

Jobs Jobs::in(const Registry* registry, const std::type_info* owner)
{
  return Jobs(registry ? detail::HostAccess::jobs(*registry) : nullptr, owner);
}

} // namespace sfs::facility
