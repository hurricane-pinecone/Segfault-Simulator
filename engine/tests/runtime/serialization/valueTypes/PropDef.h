#pragma once

#include "engine/core/assets/prefabRef.h"
#include "engine/core/assets/scriptableObject.h"

#include <array>

// A prop kind's shared data, naming its prefab, reflected by sfs-codegen for
// valueTypesTests.
namespace tests
{

/** A prop kind's shared data. */
struct PropDef : sfs::ScriptableObject
{
  /** The prefab it's placed from. */
  sfs::PrefabRef prefab;
  /** Its tints' strengths. */
  std::array<float, 3> tints{1.0f, 1.0f, 1.0f};
};

} // namespace tests
