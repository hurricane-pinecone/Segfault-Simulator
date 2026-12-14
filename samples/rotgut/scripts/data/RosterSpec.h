#pragma once

#include <engine/core/assets/scriptableObject.h>
#include "data/RecruitSpec.h"

namespace rotgut
{

/** The survivors a run can meet (Settings::roster), each joining once at most.
 */
struct RosterSpec : sfs::ScriptableObject
{
  /** Who. */
  sfs::AssetRefList<RecruitSpec> recruits;
};

} // namespace rotgut
