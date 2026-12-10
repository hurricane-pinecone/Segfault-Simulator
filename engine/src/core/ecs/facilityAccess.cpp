#include "engine/core/ecs/facilityAccess.h"

#include "engine/core/ecs/registry.h"

namespace sfs::detail
{

AssetStore* HostAccess::assetStore(const Registry& registry)
{
  return registry.m_assetStore;
}

JobSystem* HostAccess::jobs(const Registry& registry)
{
  return registry.m_jobs;
}

} // namespace sfs::detail
