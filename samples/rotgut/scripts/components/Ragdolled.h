#pragma once

#include <engine/core/ecs/entity.h>

namespace rotgut
{

/** A body with a ragdoll, and where it is: a part of its own prefab, set
 *  there (authored). */
struct [[sfs::component]] Ragdolled
{
  /** The model node holding its RagdollComponent. */
  sfs::Entity ragdoll;
  /** Its middle bone: where it lies when it's down, and what is still when
   *  it has come to rest. */
  sfs::Entity middle;
};

} // namespace rotgut
