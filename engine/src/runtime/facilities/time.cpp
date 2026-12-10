#include "engine/runtime/facilities/time.h"

#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/stepClock.h"

namespace sfs::facility
{

Time Time::in(const Registry* registry)
{
  // A registry with no scene has never been stepped: its clock reads zero.
  static const StepClock UNSTEPPED;
  return Time(registry ? registry->clock() : UNSTEPPED);
}

} // namespace sfs::facility
