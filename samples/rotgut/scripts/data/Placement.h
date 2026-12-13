#pragma once
// sfs-ignore-file(no-script-type): helpers, nothing to register

#include <engine/runtime/facilities/physics3D.h>
#include <engine/runtime/systems/collisionWorld3D.h>
#include <engine/runtime/systems/overlapFilter3D.h>

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <optional>

namespace rotgut
{

/**
 * A clear spot to put something: candidate points drawn one after another
 * until one has a sphere of `room` free of bodies at `height` above it.
 * @param physics the physics facility, for the overlap test
 * @param draw gives the next candidate point on the ground
 * @param tries how many candidates to draw at most
 * @param room the free sphere's radius, metres
 * @param height how high its middle is above the ground, metres
 * @param filter which bodies count as in the way
 * @return the first clear point, or none if every try was blocked
 */
template <typename Draw>
std::optional<glm::vec2> findClearSpot(const sfs::facility::Physics3D& physics,
                                       Draw&& draw,
                                       int tries,
                                       float room,
                                       float height,
                                       const sfs::OverlapFilter3D& filter = {})
{
  const sfs::CollisionShape3D sphere{
      sfs::CollisionShape3D::Kind::Sphere, glm::vec3(room), glm::vec3(0.0f)};

  for (int attempt = 0; attempt < tries; ++attempt)
  {
    const glm::vec2 at = draw();

    if (!physics.overlaps(sphere,
                          glm::vec3(at, height),
                          glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
                          filter))
      return at;
  }

  return std::nullopt;
}

} // namespace rotgut
