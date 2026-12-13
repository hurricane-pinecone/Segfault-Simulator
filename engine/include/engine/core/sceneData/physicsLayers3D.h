#pragma once

#include <array>
#include <cstdint>

namespace sfs
{

/**
 * Which collider layers pass through which, in a 3D scene: Unity's layer
 * collision matrix. A body is on its colliders' layer (the lowest, if they
 * differ); two bodies collide unless either's layer ignores the other's. By
 * default nothing ignores anything. Queries (raycasts, overlaps) filter by
 * layer themselves and don't read it. PhysicsSystem3D reads it each update.
 */
struct [[sfs::scene_data]] PhysicsLayers3D
{
  /** Bit b of entry a: layer a's bodies pass through layer b's. */
  std::array<uint32_t, 32> ignores{};
};

/**
 * Lets two layers' bodies pass through each other, or collide again, both
 * ways (Unity's Physics.IgnoreLayerCollision).
 * @param layers the scene's
 * @param a a layer, 0 to 31
 * @param b another, or the same
 * @param ignore true: they pass through; false: they collide
 */
inline void
ignoreLayerCollision(PhysicsLayers3D& layers, int a, int b, bool ignore = true)
{
  if (a < 0 || a > 31 || b < 0 || b > 31)
    return;

  const auto set = [&](int from, int to)
  {
    const uint32_t bit = 1u << static_cast<uint32_t>(to);
    layers.ignores[static_cast<std::size_t>(from)] =
        ignore ? layers.ignores[static_cast<std::size_t>(from)] | bit
               : layers.ignores[static_cast<std::size_t>(from)] & ~bit;
  };
  set(a, b);
  set(b, a);
}

/**
 * Whether two layers' bodies collide.
 * @param layers the scene's
 * @param a a layer, 0 to 31
 * @param b another, or the same
 * @return false if either ignores the other
 */
inline bool layersCollide(const PhysicsLayers3D& layers, int a, int b)
{
  if (a < 0 || a > 31 || b < 0 || b > 31)
    return true;

  return !((layers.ignores[static_cast<std::size_t>(a)] >>
            static_cast<uint32_t>(b)) &
           1u) &&
         !((layers.ignores[static_cast<std::size_t>(b)] >>
            static_cast<uint32_t>(a)) &
           1u);
}

} // namespace sfs
