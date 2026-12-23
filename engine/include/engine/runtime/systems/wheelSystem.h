#pragma once

#include "engine/core/components/transformComponent.h"
#include "engine/core/components/wheelComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>

#include <vector>

namespace sfs
{

class GroundSystem;
struct VehicleComponent;
struct VehicleSpec;

/**
 * Rolls the scene's wheels (WheelComponent). Each step it:
 *
 * - works out each vehicle's wheelbase and fixed axle (VehicleComponent) from
 *   its spec and its wheels;
 * - drives the vehicles physics moves (a RigidBody3DComponent that isn't
 *   kinematic): each wheel's suspension holds the body up, and the wheel
 *   pushes, brakes and steers with the grip its load gives it;
 * - finds what ground is under each wheel (WheelComponent::ground), and ruts
 *   and packs the ground it has left with the load on it.
 *
 * A game that moves its vehicles itself writes each wheel's load and places
 * the vehicle by what its wheels found.
 */
class WheelSystem : public System
{
protected:
  void create() override;
  void update(double deltaTime) override;

private:
  using Entities = Query<WheelComponent, With<TransformComponent>>;

  // A wheel as placed: its hub, which way it rolls, and its size.
  struct Placed
  {
    glm::vec3 hub{0.0f};
    glm::vec2 forward{1.0f, 0.0f};
    float radius = 0.0f;
    float width = 0.0f;
  };

  // A dynamic vehicle for a step: its body, frame and shares.
  struct Driven
  {
    Entity body;
    const VehicleSpec* spec = nullptr;
    const VehicleComponent* vehicle = nullptr;
    glm::vec3 forward{1.0f, 0.0f, 0.0f};
    glm::vec3 up{0.0f, 0.0f, 1.0f};
    // The body's mass over its wheels, kilograms.
    float share = 0.0f;
    // How many of its wheels are driven.
    int driven = 0;
  };

  // A push a wheel gives its vehicle's body, kept until every wheel has read
  // how the body moves.
  struct Push
  {
    glm::vec3 at{0.0f};
    glm::vec3 impulse{0.0f};
  };

  // The wheels below an entity added onto m_wheels, but not those of anything
  // with a body of its own: that's something the vehicle carries or has on it.
  void addWheels(const Entity& below);
  // A vehicle's own wheels, onto m_wheels.
  void collectWheels(const Entity& vehicle);
  // How long a wheel's contact with the ground is.
  static float contactLengthOf(const WheelComponent& wheel, float radius);
  // Drives one vehicle by its wheels, if it's a dynamic body.
  void drive(const Entity& entity, const VehicleComponent& vehicle, float dt);
  // One wheel of a driven vehicle: held up by its suspension, pushed along
  // and held from sliding by its grip, its push put onto m_pushes.
  void drive(const Driven& driven, const Entity& entity, float dt);
  // Works out a vehicle's wheelbase and fixed axle.
  void measure(const Entity& entity, VehicleComponent& vehicle);
  // Where a wheel is, how big, and the way it rolls (either way along it).
  Placed placedOf(const Entity& entity, const WheelComponent& wheel) const;
  // Finds the ground under each wheel, and presses what it has left.
  void roll();

  // Whether a wheel has come or gone since the vehicles were measured.
  bool m_changed = true;
  // Scratch: what a vehicle's wheels push it with.
  std::vector<Push> m_pushes;
  // Scratch: a vehicle's wheels.
  std::vector<Entity> m_wheels;
};

} // namespace sfs
