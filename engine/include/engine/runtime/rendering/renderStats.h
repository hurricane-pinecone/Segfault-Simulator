#pragma once

#include <cstddef>

namespace sfs
{

/** What the last frame drew, for HUDs and profiling. */
struct RenderStats
{
  /** Mesh draw commands submitted (one a mesh, however many instances). */
  std::size_t drawCalls = 0;
  /** Instances drawn, over every command. */
  std::size_t instances = 0;
  /**
   * Instances of the biggest command (the most instanced mesh): what one big
   * draw's GPU timing row covers, its label naming only the mesh.
   */
  std::size_t largestBatch = 0;
  /** Instances casting the sun's shadows, over every command. */
  std::size_t shadowInstances = 0;
  /** Point lights, emission's included. */
  std::size_t pointLights = 0;
  /** Point lights placed for emissive surfaces. */
  std::size_t emissionLights = 0;
  /** Point lights casting shadows. */
  std::size_t shadowedLights = 0;
  /** Instances casting shadows for the shadowed point lights. */
  std::size_t lightShadowInstances = 0;
  /** Grass fields drawn. */
  std::size_t grassFields = 0;
  /** Colliders drawn as debug lines (drawColliders). */
  std::size_t colliders = 0;
  /** Every debug line, the colliders' included. */
  std::size_t debugLines = 0;
};

} // namespace sfs
