#include "engine/runtime/audio/spatialMix.h"

#include <glm/glm/common.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <cmath>

namespace sfs
{

namespace
{
// Nearer than this, a sound has no direction: it's where the listener is.
constexpr float SAME_PLACE = 1e-4f;
} // namespace

SpatialMix spatialMix(const glm::mat4& listener,
                      const glm::vec3& position,
                      float minDistance,
                      float maxDistance)
{
  SpatialMix mix;
  const glm::vec3 offset = position - glm::vec3(listener[3]);
  const float distance = glm::length(offset);
  const float nearest = glm::max(minDistance, 0.0f);
  const float farthest = glm::max(maxDistance, nearest);

  if (distance > farthest)
  {
    mix.audible = false;
    mix.distance = 255;
    return mix;
  }

  if (distance > SAME_PLACE)
  {
    // +X ahead and +Z up make -Y the listener's right.
    const glm::vec3 ahead = glm::normalize(glm::vec3(listener[0]));
    const glm::vec3 right =
        glm::normalize(glm::cross(ahead, glm::vec3(listener[2])));
    const float degrees = glm::degrees(
        std::atan2(glm::dot(offset, right), glm::dot(offset, ahead)));
    mix.angle = static_cast<int16_t>(
        std::lround(degrees < 0.0f ? degrees + 360.0f : degrees) % 360);
  }

  const float span = farthest - nearest;
  const float faint = span > 0.0f
                          ? glm::clamp((distance - nearest) / span, 0.0f, 1.0f)
                          : (distance > nearest ? 1.0f : 0.0f);
  mix.distance = static_cast<uint8_t>(std::lround(faint * 255.0f));
  return mix;
}

} // namespace sfs
