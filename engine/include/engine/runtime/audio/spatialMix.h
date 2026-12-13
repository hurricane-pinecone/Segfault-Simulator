#pragma once

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>

namespace sfs
{

/**
 * How a sound at a point is heard from a listener: which way it comes from
 * and how faint it is, in the mixer's terms (SDL_mixer's Mix_SetPosition()).
 */
struct SpatialMix
{
  /**
   * Which way it comes from, in degrees clockwise seen from above: 0 ahead,
   * 90 to the right, 180 behind, 270 to the left.
   */
  int16_t angle = 0;
  /** How far it sounds: 0 at full volume, 255 at its faintest. */
  uint8_t distance = 0;
  /** Whether it's heard at all: false beyond its greatest distance. */
  bool audible = true;
};

/**
 * How a sound at a point is heard from a listener. Its volume is full within
 * `minDistance` and falls off linearly to nothing at `maxDistance`, as Unity's
 * linear rolloff. The listener faces its +X with +Z up, as a camera does.
 * @param listener the listener's world matrix
 * @param position the sound's world position
 * @param minDistance how near it's heard at full volume, in metres
 * @param maxDistance how far it's heard at all, in metres (at least
 *        minDistance)
 * @return its direction and loudness
 */
SpatialMix spatialMix(const glm::mat4& listener,
                      const glm::vec3& position,
                      float minDistance,
                      float maxDistance);

} // namespace sfs
