#pragma once

namespace sfs
{

/**
 * How thick the air is: what a scene's height fog (FogSettings) hides things
 * with, so weather or a time of day can thicken and clear it. The renderer
 * reads it each frame. Nothing shows of it while the fog's off. A 3D scene's.
 */
struct [[sfs::scene_data]] Fog
{
  /**
   * How much of the light a metre of it takes at the fog's base height
   * (0.0001: clear air, seen through for tens of kilometres; 0.002: hazy;
   * 0.02: mist, things 50 m away about two-thirds hidden).
   */
  [[sfs::range(0, 0.2)]] float density = 0.02f;
};

} // namespace sfs
