#pragma once

#include <sfs/sfs.h>

namespace rotgut
{

/**
 * A gun's muzzle, on its light (PointLightComponent): MuzzleSystem flashes
 * it as the gun that holds it fires.
 */
struct [[sfs::component]] Muzzle
{
  /** The light's intensity at the flash's height. */
  [[sfs::range(0, 50)]] float glow = 6.0f;
  /** How fast the flash dies away, its height a second. */
  [[sfs::range(1, 100)]] float fade = 30.0f;
  /** The flash now, 1 as it fires down to 0. */
  [[sfs::hide]] float flash = 0.0f;
};

} // namespace rotgut
