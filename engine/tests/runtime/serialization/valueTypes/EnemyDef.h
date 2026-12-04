#pragma once

#include "engine/core/assets/scriptableObject.h"
#include "Spawner.h"

#include <string>
#include <vector>

// Shared enemy data with lists of structs, reflected by sfs-codegen for
// valueTypesTests.
namespace tests
{

/** An enemy kind's shared data. */
struct EnemyDef : sfs::ScriptableObject
{
  /** Its name. */
  std::string displayName;
  /** The waves it comes in. */
  std::vector<Wave> waves;
  /** How its doors open. */
  Swing swing = Swing::Sliding;
};

} // namespace tests
