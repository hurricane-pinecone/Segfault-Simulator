#pragma once

#include "Door.h"
#include "engine/core/reflection/enumSet.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <string>
#include <vector>

// A spawner: a list of structs that hold lists, enums and sets, reflected by
// sfs-codegen for valueTypesTests.
namespace tests
{

/** One wave of a spawner. */
struct [[sfs::reflect]] Wave
{
  /** Its name. */
  std::string name;
  /** Seconds before it starts. */
  float delay = 5.0f;
  /** Where its enemies appear. */
  std::vector<glm::vec3> points;
  /** How the gate opens for it. */
  Swing gate = Swing::Outward;
  /** The ways out it may use. */
  sfs::EnumSet<Swing> exits;
};

/** Spawns enemies in waves. */
struct [[sfs::component]] Spawner
{
  /** Its waves, in order. */
  std::vector<Wave> waves;
  /** The order its gates open in. */
  std::vector<Swing> order;
};

} // namespace tests
