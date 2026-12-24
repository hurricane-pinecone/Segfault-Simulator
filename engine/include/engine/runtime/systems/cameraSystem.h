#pragma once

#include "engine/core/components/cameraCollisionComponent.h"
#include "engine/core/components/cameraFollowComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/ecs/system.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/camera.h"
#include "engine/runtime/rendering/util/activeCamera.h"

#include <glm/glm/common.hpp>
#include <glm/glm/exponential.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <vector>

namespace sfs
{

/**
 * Moves cameras that follow something (CameraFollowComponent): eases each one
 * toward its target and advances its shake. The same in every render style.
 * Also resolves the scene's active camera (activeCamera(); game code asks
 * cameras().active()).
 *
 * After every game object's update (lateUpdate()), it keeps the view of each
 * camera with a CameraCollisionComponent clear of solid colliders, pitching
 * it up about its pivot over what's in the way.
 */
class CameraSystem : public System
{
public:
  // The scene's active camera (see findActiveCamera), or an invalid entity.
  Entity activeCamera() const
  {
    return registry ? findActiveCamera(*registry) : Entity{};
  }

  /**
   * A shake's next offset, `dt` seconds on: its amplitude rides a
   * (1 - elapsed/duration)^decay envelope; two detuned oscillators give an
   * elliptical wobble rather than a straight-line jitter.
   */
  static void advanceShake(CameraFollowComponent& follow, float dt)
  {
    if (follow.shakeStrength <= 0.0f)
    {
      follow.shakeOffset = {0.0f, 0.0f};
      return;
    }

    follow.shakeElapsed += dt;

    if (follow.shakeElapsed >= follow.shakeDuration)
    {
      follow.shakeStrength = 0.0f;
      follow.shakeOffset = {0.0f, 0.0f};
      return;
    }

    const float k = 1.0f - follow.shakeElapsed / follow.shakeDuration;
    const float amplitude = follow.shakeStrength * follow.shakeMaxOffset *
                            glm::pow(k, follow.shakeDecay);
    follow.shakeOffset = {glm::sin(follow.shakeElapsed * 73.0f) * amplitude,
                          glm::cos(follow.shakeElapsed * 91.0f) * amplitude};
  }

  /**
   * Lifts each camera with a CameraCollisionComponent (and a
   * CameraComponent and TransformComponent) over the static colliders
   * between its eye and its pivot, from the pose its controller left it in.
   * @param deltaTime the frame's real time, for easing the lift
   */
  void lateUpdate(double deltaTime) override;

  /**
   * Start a screen shake on a following camera, restarting any in progress.
   *
   * @param float strength - normalised 0..1 (clamped), scaled by its
   *                         shakeMaxOffset
   * @param float duration - length in seconds, default 0.5
   * @param float decay - fade-curve exponent over the duration (1 = linear,
   *                       >1 = fast initial drop then tail), default 1
   */
  static void shake(const Entity& camera,
                    float strength,
                    float duration = 0.5f,
                    float decay = 1.0f)
  {
    CameraFollowComponent* follow =
        camera.getComponent<CameraFollowComponent>();

    if (!follow)
      return;

    follow->shakeStrength = glm::clamp(strength, 0.0f, 1.0f);
    follow->shakeDuration = glm::max(duration, 0.0001f);
    follow->shakeDecay = glm::max(decay, 0.0f);
    follow->shakeElapsed = 0.0f;
  }

  void update(double deltaTime) override
  {
    for (auto [cameraEntity, cameraTransform, follow] :
         getEntities<TransformComponent, CameraFollowComponent>())
    {
      // Shake is independent of following, so advance it before the target
      // checks below can `continue` past the rest of the loop.
      advanceShake(follow, static_cast<float>(deltaTime));

      const Entity& target = follow.target;

      if (!target.isValid() || !target.hasComponent<TransformComponent>())
        continue;

      // In the world, so a parented camera or target follows as well.
      const glm::vec3 desired =
          hierarchy::worldPosition(target) + follow.offset;
      const glm::vec3 current = hierarchy::worldPosition(cameraEntity);

      float t =
          1.0f - glm::exp(-follow.smoothing * static_cast<float>(deltaTime));

      const glm::vec3 next = glm::mix(current, desired, t);
      cameraTransform.position =
          hierarchy::parentOf(cameraEntity).isValid()
              ? glm::vec3(
                    glm::inverse(hierarchy::parentWorldMatrix(cameraEntity)) *
                    glm::vec4(next, 1.0f))
              : next;
    }
  }

protected:
  void create() override
  {
    registerComponent<TransformComponent>();
    registerComponent<CameraFollowComponent>();
    // The player's view: real time, however fast the game's going.
    setTimeStep(TimeStep::Real);
  }

private:
  // A blocker's shape in the world, for finding its top under a point.
  struct Blocker
  {
    enum class Kind
    {
      Box,
      Sphere,
      Capsule
    } kind = Kind::Box;
    Aabb bounds;          // in the world
    glm::mat4 toLocal{1}; // box: world to the entity's own space
    Aabb box;             // box: the box in the entity's own space
    glm::vec3 a{0.0f};    // sphere: centre; capsule: one end of its axis
    glm::vec3 b{0.0f};    // capsule: the other end
    float radius = 0.0f;
  };

  // The pitch at which the view's line to its pivot passes over what stands
  // in the way with the eye `back` (a direction over the ground) of the pivot.
  float clearPitch(const CameraCollisionComponent& collision,
                   const Camera& view,
                   const glm::vec2& back,
                   float focus) const;
  // Moves its lift on toward the one wanted, without a jump.
  static void
  easeLift(CameraCollisionComponent& collision, float wanted, float deltaTime);
  // Fill m_blockers with the blockers within `reach` of `pivot` across the
  // ground that the camera's settings count.
  void gatherBlockers(const CameraCollisionComponent& collision,
                      const glm::vec3& pivot,
                      float reach);
  // The highest top of the blockers at a point, or nothing where none is.
  bool topAt(const glm::vec2& point, float& top) const;
  // The pitch for what's in the way (clearPitch()) and, by degrees, for what a
  // turn to either side would bring there.
  float wantedPitch(const CameraCollisionComponent& collision,
                    const Camera& view,
                    float focus) const;

  // Scratch: the blockers near the camera being lifted.
  std::vector<Blocker> m_blockers;
};

} // namespace sfs
