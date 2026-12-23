#include "engine/runtime/systems/wheelSystem.h"

#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/components/vehicleComponent.h"
#include "engine/core/components/wheelComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundPressedEvent.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/sceneData/gravity.h"
#include "engine/runtime/facilities/meshes.h"
#include "engine/runtime/facilities/physics3D.h"
#include "engine/runtime/navigation/vehicle/vehicleSpec.h"
#include "engine/runtime/systems/groundSystem.h"
#include "engine/runtime/systems/raycastHit3D.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>
#include <glm/glm/gtc/quaternion.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <span>

namespace sfs
{

namespace
{

// A tyre's contact with the ground, of its radius, where a wheel doesn't say.
constexpr float CONTACT_OF_RADIUS = 0.7f;
// The bodies a wheel's look at the ground goes through to its first other.
constexpr std::size_t MOST_THROUGH = 8;
// The slowest the engine's power is divided by, m/s: slower, it pushes with
// the force it has at this speed.
constexpr float SLOWEST_PULL = 1.0f;
// How much of its slide across, or of its roll under brakes, a wheel stops in
// a step. The wheels act together, so all of it would swing the body back.
constexpr float STOPPED_A_STEP = 0.5f;

} // namespace

void WheelSystem::create()
{
  registerComponent<WheelComponent>();
  registerComponent<TransformComponent>();

  const auto changed = [this](const Entity&) { m_changed = true; };
  observe<WheelComponent>(changed, changed);
}

void WheelSystem::update(double deltaTime)
{
  GroundSystem* grounds = registry->tryGetSystem<GroundSystem>();
  const float mostSink = grounds ? grounds->mostSink() : 0.0f;

  for (auto [entity, vehicle] :
       registry->query<With<TransformComponent>, VehicleComponent>())
  {
    vehicle.mostSink = mostSink;
    measure(entity, vehicle);
    drive(entity, vehicle, static_cast<float>(deltaTime));
  }

  m_changed = false;
  roll();
}

void WheelSystem::addWheels(const Entity& below)
{
  for (const Entity& child : hierarchy::childrenOf(below))
  {
    if (child.hasComponent<RigidBody3DComponent>() ||
        child.hasComponent<VehicleComponent>())
      continue;

    if (child.hasComponent<WheelComponent>())
      m_wheels.push_back(child);

    addWheels(child);
  }
}

void WheelSystem::collectWheels(const Entity& vehicle)
{
  m_wheels.clear();
  addWheels(vehicle);
}

float WheelSystem::contactLengthOf(const WheelComponent& wheel, float radius)
{
  return wheel.contactLength > 0.0f ? wheel.contactLength
                                    : CONTACT_OF_RADIUS * radius;
}

void WheelSystem::drive(const Entity& entity,
                        const VehicleComponent& vehicle,
                        float dt)
{
  const RigidBody3DComponent* body =
      entity.getComponent<RigidBody3DComponent>();
  const VehicleSpec* spec = vehicle.spec.get();

  if (!body || body->kinematic || !spec || dt <= 0.0f)
    return;

  collectWheels(entity);

  if (m_wheels.empty())
    return;

  const glm::mat4 world = hierarchy::worldMatrix(entity);
  Driven driven{.body = entity,
                .spec = spec,
                .vehicle = &vehicle,
                .forward = glm::normalize(glm::vec3(world[0])),
                .up = glm::normalize(glm::vec3(world[2])),
                .share = body->mass / static_cast<float>(m_wheels.size())};

  for (const Entity& wheel : m_wheels)
    if (wheel.getComponent<WheelComponent>()->driven)
      ++driven.driven;

  // Every wheel reads how the body moves before any pushes it, so none answers
  // to another's push.
  m_pushes.clear();

  for (const Entity& wheel : m_wheels)
    drive(driven, wheel, dt);

  const facility::Physics3D physics = this->physics();

  for (const Push& push : m_pushes)
    physics.addImpulseAt(entity, push.impulse, push.at);
}

void WheelSystem::drive(const Driven& driven, const Entity& entity, float dt)
{
  WheelComponent& wheel = *entity.getComponent<WheelComponent>();
  TransformComponent& transform = *entity.getComponent<TransformComponent>();

  if (!wheel.placed)
    wheel.placed = WheelComponent::Placing{
        .position = transform.position, .rotation = transform.rotation};

  const facility::Physics3D physics = this->physics();
  const WheelComponent::Suspension& spring = wheel.suspension;
  const float radius = placedOf(entity, wheel).radius;
  const glm::vec3 rest(hierarchy::parentWorldMatrix(entity) *
                       glm::vec4(wheel.placed->position, 1.0f));
  // It hangs its sag below where it was placed, and moves up from there.
  const float reach = spring.travel + radius;
  const glm::vec3 top = rest + driven.up * (spring.travel - spring.sag);
  std::array<RaycastHit3D, MOST_THROUGH> hits;
  const std::size_t found = physics.raycastAll({top, -driven.up}, hits, reach);
  const EntityView own = hierarchy::rootOf(EntityView(driven.body));
  const RaycastHit3D* under = nullptr;

  for (std::size_t i = 0; i < found && !under; ++i)
    if (hierarchy::rootOf(hits[i].entity) != own)
      under = &hits[i];

  const float pressed =
      under ? glm::clamp(reach - under->distance, 0.0f, spring.travel) : 0.0f;
  const VehicleComponent::Controls& asked = driven.vehicle->controls;
  const float steer = wheel.steered
                          ? glm::clamp(asked.steer, -1.0f, 1.0f) *
                                glm::radians(glm::clamp(
                                    driven.spec->maxSteerAngle, 0.0f, 80.0f))
                          : 0.0f;
  const glm::vec3 forward = glm::angleAxis(steer, driven.up) * driven.forward;
  const glm::vec3 left = glm::cross(driven.up, forward);
  wheel.load = 0.0f;
  float along = glm::dot(physics.velocityAt(driven.body, rest), forward);

  if (under)
  {
    const float gravity = glm::length(physics.gravity());
    const float stiffness =
        driven.share * gravity / glm::max(spring.sag, 1.0e-3f);
    const float damping =
        2.0f * spring.damping * std::sqrt(stiffness * driven.share);
    const glm::vec3 contact = top - driven.up * under->distance;
    const glm::vec3 going = physics.velocityAt(driven.body, contact);
    along = glm::dot(going, forward);
    const float hold = glm::max(
        stiffness * pressed - damping * glm::dot(going, driven.up), 0.0f);
    wheel.load = gravity > 0.0f ? hold / gravity : 0.0f;

    // Its engine's push, and what its brakes and grip hold back at most.
    const float most = hold * wheel.grip * dt;
    const float speed = glm::max(std::abs(along), SLOWEST_PULL);
    const float throttle = glm::clamp(asked.throttle, -1.0f, 1.0f);
    const float fastest =
        throttle < 0.0f ? driven.spec->reverseSpeed : driven.spec->topSpeed;
    float push = 0.0f;

    if (wheel.driven && along * throttle < fastest * std::abs(throttle))
      push = throttle * 1000.0f * driven.spec->power * dt /
             (speed * static_cast<float>(driven.driven));

    const float brakes = glm::clamp(asked.brake, 0.0f, 1.0f) * 1000.0f *
                         driven.spec->brakeForce * dt /
                         static_cast<float>(m_wheels.size());
    const float stops = STOPPED_A_STEP * driven.share * std::abs(along);
    push -= std::copysign(glm::min(brakes, stops), along);

    // What stops it sliding sideways, the two together within its grip.
    glm::vec2 grip(
        push, -STOPPED_A_STEP * driven.share * glm::dot(going, left));
    const float wants = glm::length(grip);

    if (wants > most)
      grip *= most / wants;

    m_pushes.push_back({.at = contact,
                        .impulse = driven.up * (hold * dt) + forward * grip.x +
                                   left * grip.y});
  }

  // Its node where it's pushed up to, steered, and turned as far as it went.
  wheel.turned =
      std::remainder(wheel.turned + along * dt / glm::max(radius, 0.01f),
                     glm::two_pi<float>());
  const glm::mat4 parent = glm::inverse(hierarchy::parentWorldMatrix(entity)) *
                           hierarchy::worldMatrix(driven.body);
  const glm::vec3 up = glm::normalize(glm::vec3(parent[2]));
  const glm::vec3 axle = glm::normalize(glm::vec3(parent[1]));
  transform.position = wheel.placed->position + up * (pressed - spring.sag);
  transform.rotation = glm::angleAxis(steer, up) *
                       glm::angleAxis(wheel.turned, axle) *
                       wheel.placed->rotation;
}

void WheelSystem::measure(const Entity& entity, VehicleComponent& vehicle)
{
  const VehicleSpec* spec = vehicle.spec.get();
  const bool given = spec && spec->wheelbase > 0.0f;
  const bool placed = spec && spec->axle != glm::vec3(0.0f);

  if (given)
    vehicle.wheelbase = spec->wheelbase;

  if (placed)
    vehicle.fixedAxle = spec->axle.x;

  // Measured once: wheels turn about their axles, which stay where they are.
  if (vehicle.wheelbase > 0.0f && !m_changed)
    return;

  collectWheels(entity);
  const glm::mat4 toVehicle = glm::inverse(hierarchy::worldMatrix(entity));
  float fixed = 0.0f;
  float steered = 0.0f;
  int fixedCount = 0;
  int steeredCount = 0;
  float back = std::numeric_limits<float>::max();
  float front = std::numeric_limits<float>::lowest();
  float half = 0.0f;

  for (const Entity& wheel : m_wheels)
  {
    const glm::vec4 at = toVehicle * hierarchy::worldMatrix(wheel)[3];
    const float x = at.x;
    back = glm::min(back, x);
    front = glm::max(front, x);
    half = glm::max(half, std::abs(at.y));

    if (wheel.getComponent<WheelComponent>()->steered)
    {
      steered += x;
      ++steeredCount;
      continue;
    }

    fixed += x;
    ++fixedCount;
  }

  if (fixedCount > 0)
    fixed /= static_cast<float>(fixedCount);

  if (steeredCount > 0)
    steered /= static_cast<float>(steeredCount);

  vehicle.fixedAxle = placed ? spec->axle.x : fixed;
  vehicle.wheels.reset();

  if (!m_wheels.empty())
    vehicle.wheels =
        VehicleComponent::WheelSpan{.back = back - vehicle.fixedAxle,
                                    .front = front - vehicle.fixedAxle,
                                    .half = half};

  if (given)
    return;

  vehicle.wheelbase =
      fixedCount > 0 && steeredCount > 0 ? std::abs(steered - fixed) : 0.0f;
}

WheelSystem::Placed WheelSystem::placedOf(const Entity& entity,
                                          const WheelComponent& wheel) const
{
  const glm::mat4 world = hierarchy::worldMatrix(entity);
  Placed placed{
      .hub = glm::vec3(world[3]), .radius = wheel.radius, .width = wheel.width};
  const MeshRendererComponent* renderer =
      entity.getComponent<MeshRendererComponent>();
  const facility::Meshes meshes = this->meshes();
  const Aabb* bounds =
      renderer && meshes.available() ? meshes.bounds(renderer->mesh) : nullptr;
  // Its axle is its own +Y, or with a mesh the way that's round about.
  int axle = 1;

  if (bounds && !bounds->empty())
  {
    const glm::vec3 size = (bounds->max - bounds->min) *
                           glm::vec3(glm::length(glm::vec3(world[0])),
                                     glm::length(glm::vec3(world[1])),
                                     glm::length(glm::vec3(world[2])));

    // How far from round it is about each way.
    const glm::vec3 uneven(std::abs(size.y - size.z),
                           std::abs(size.z - size.x),
                           std::abs(size.x - size.y));

    for (int i = 0; i < 3; ++i)
      if (uneven[i] < uneven[axle])
        axle = i;

    if (placed.radius <= 0.0f)
      placed.radius =
          0.5f * glm::max(size[(axle + 1) % 3], size[(axle + 2) % 3]);

    if (placed.width <= 0.0f)
      placed.width = size[axle];
  }

  const glm::vec2 across(world[axle]);
  const float level = glm::length(across);

  if (level > 1.0e-4f)
    placed.forward = glm::vec2(across.y, -across.x) / level;

  return placed;
}

void WheelSystem::roll()
{
  GroundSystem* grounds = registry->tryGetSystem<GroundSystem>();

  if (!grounds)
    return;

  const facility::Physics3D physics = this->physics();
  const float gravity =
      physics.available() ? glm::length(physics.gravity()) : STANDARD_GRAVITY;

  for (auto [entity, wheel] : getEntities<Entities>())
  {
    const Placed placed = placedOf(entity, wheel);
    const std::optional<GroundSystem::Under> under =
        grounds->at(glm::vec2(placed.hub));

    if (!under || placed.radius <= 0.0f || placed.width <= 0.0f)
    {
      wheel.ground = {};
      wheel.track = {};
      continue;
    }

    const GroundPatch patch{.centre = glm::vec2(placed.hub),
                            .forward = placed.forward,
                            .length = contactLengthOf(wheel, placed.radius),
                            .width = placed.width};
    const float pressure =
        wheel.load * gravity / (1000.0f * patch.length * patch.width);
    wheel.ground = under->grid->under(under->materials, patch, pressure);

    // Off the ground it presses nothing, and starts again where it lands.
    if (wheel.load <= 0.0f)
    {
      wheel.track = {};
      continue;
    }

    if (const std::optional<GroundPatch> pressed =
            under->grid->roll(under->materials, wheel.track, patch, pressure))
      send(GroundPressedEvent{
          .by = entity, .patch = *pressed, .pressure = pressure});
  }
}

} // namespace sfs
