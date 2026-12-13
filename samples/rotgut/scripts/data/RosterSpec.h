#pragma once

#include <sfs/sfs.h>
#include "data/RecruitSpec.h"

namespace rotgut
{

/** The survivors a run can meet ("roster"), each joining once at most. */
struct RosterSpec : sfs::ScriptableObject
{
  /** Who. */
  sfs::AssetRefList<RecruitSpec> recruits;
};

} // namespace rotgut
