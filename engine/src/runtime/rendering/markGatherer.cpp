#include "engine/runtime/rendering/markGatherer.h"

#include "engine/core/components/deformerComponent.h"
#include "engine/core/components/groundComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/components/wheelComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ground/groundGrid.h"
#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMaterial.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/deformationMap.h"
#include "engine/core/rendering/groundSurface.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/rendering/meshLibrary.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace sfs
{

namespace
{

// How far above the ground a deformer's underside is looked at (metres):
// enough for a ridge and the lugs above the tyre's lowest point (a wheel
// sunk below the ground, above its lowest point).
constexpr float ABOVE_GROUND = 0.12f;
// The farthest a mesh is pressed along between presses (metres): further, it
// was put there, not driven: FARTHEST_SWEEP, or as far as FASTEST (m/s) goes
// in the game time since.
constexpr float FARTHEST_SWEEP = 1.0f;
constexpr float FASTEST = 25.0f;
// How far a mesh goes before it presses again (metres). One rolling (a wheel)
// is pressed where it is, often enough that the ground under each lug is
// pressed within ROLL_ERROR of as deep as rolling over it would (a wheel of
// radius r, pressed each s, is at most s * s / 8r above its lowest: 8 cm on
// one of 80 cm, 5 cm on one of 30); one sliding (a blade) is swept along the
// way it went, each SLIDE_STRIDE, or sooner once it's sunk or risen (lowered)
// RISE_STRIDE or turned enough to move any of it a texel.
constexpr float ROLL_ERROR = 0.001f;
constexpr float ROLL_STRIDE_MOST = 0.12f;
constexpr float SLIDE_STRIDE = 0.06f;
constexpr float RISE_STRIDE = 0.003f;

} // namespace

void MarkGatherer::gather(Registry& registry,
                          MeshLibrary& meshes,
                          AssetStore* assets,
                          std::span<const Ground> grounds,
                          double now)
{
  SFS_PROFILE_SCOPE("deformation/gather");
  m_assets = assets;
  m_meshes = &meshes;
  m_now = now;
  m_pressing.clear();

  for (auto [entity, deformer] : registry.query<DeformerComponent>())
  {
    // Nothing to press: where each mesh last pressed is forgotten.
    if (grounds.empty())
    {
      deformer.presses.clear();
      continue;
    }

    for (DeformerPress& press : deformer.presses)
      press.seen = false;

    if (!deformer.enabled)
      continue;

    m_pressing.push_back({.mesh = entity, .owner = entity});

    if (deformer.children)
      childrenOf(entity, entity);
  }

  // In id order, so a scene leaves the same marks every run.
  std::sort(m_pressing.begin(),
            m_pressing.end(),
            [](const Pressing& a, const Pressing& b)
            { return a.mesh.getId() < b.mesh.getId(); });

  for (const Pressing& pressing : m_pressing)
    if (pressing.mesh.hasComponent<TransformComponent>() &&
        pressing.mesh.hasComponent<MeshRendererComponent>())
      look(pressing, grounds);

  for (DeformerComponent& deformer : registry.query<DeformerComponent>())
    std::erase_if(deformer.presses,
                  [](const DeformerPress& press) { return !press.seen; });
}

std::optional<float> MarkGatherer::below(const GroundSurface& surface,
                                         const Seen& seen,
                                         const Aabb& world,
                                         bool rolled)
{
  // Near the ground under it at all?
  const glm::vec2 middle = (glm::vec2(world.min) + glm::vec2(world.max)) * 0.5f;
  const std::optional<GroundSurface::Point> under = surface.at(middle);

  if (!under)
    return std::nullopt;

  // A wheel sat down into the ground, in mud, is looked at from its lowest,
  // so it costs no more than on firm ground. Its lowest point, not its
  // bounds': turned, their corners reach as much as 1.4 x its radius below
  // its axle, and from there nothing of it would be under `below`: it'd
  // press only at each quarter turn, a rut of separate scoops.
  const float floor = rolled
                          ? glm::min(under->height, lowestOf(seen, world.min.z))
                          : under->height;
  return floor + ABOVE_GROUND;
}

void MarkGatherer::childrenOf(const Entity& mesh, const Entity& owner)
{
  for (const Entity& child : hierarchy::childrenOf(mesh))
  {
    if (child.hasComponent<DeformerComponent>())
      continue;

    m_pressing.push_back({.mesh = child, .owner = owner});
    childrenOf(child, owner);
  }
}

void MarkGatherer::describe(const Seen& seen, MarkPress& press) const
{
  const DeformerComponent& deformer =
      *seen.owner.getComponent<const DeformerComponent>();
  press.ridge = deformer.ridge;
  press.sink = deformer.sinkDepth;
  press.softnessResponse = deformer.softnessResponse;
  press.sunk = deformer.sinkDepth;
  press.treadDepth = deformer.treadDepth;
  press.treadSize = deformer.treadSize;

  if (m_assets && !deformer.tread.empty())
    press.tread = m_assets->imageTexture(deformer.tread);

  // A loaded wheel stands as deep as it sinks already.
  if (const WheelComponent* wheel = wheelOf(seen))
  {
    press.sink = 0.0f;
    press.sunk = wheel->ground.rest;
  }

  // As an animator poses it: found here, as its pose is worked out when it's
  // asked for.
  if (m_meshes->skinPose(seen.handle, seen.mesh.getId()))
    underside(m_meshes->posedPositions(seen.handle, seen.mesh.getId()),
              m_meshes->indices(seen.handle),
              seen.model,
              press.below,
              DEFORMATION_TEXEL,
              press.bottom);
}

void MarkGatherer::look(const Pressing& pressing,
                        std::span<const Ground> grounds)
{
  DeformerComponent& deformer =
      *pressing.owner.getComponent<DeformerComponent>();
  const Seen seen{
      .handle = pressing.mesh.getComponent<const MeshRendererComponent>()->mesh,
      .mesh = pressing.mesh,
      .model = hierarchy::worldMatrix(pressing.mesh),
      .owner = pressing.owner};
  const auto last = std::find_if(deformer.presses.begin(),
                                 deformer.presses.end(),
                                 [&](const DeformerPress& press)
                                 { return press.mesh == pressing.mesh; });

  if (last == deformer.presses.end())
  {
    deformer.presses.push_back(DeformerPress{
        .at = m_now, .mesh = pressing.mesh, .model = seen.model, .seen = true});
    pressed(seen, MarkPress{.stride = SLIDE_STRIDE}, grounds);
    return;
  }

  // Only once it's gone far enough since it last pressed (pressing again
  // where it stands changes nothing).
  last->seen = true;
  const Aabb* bounds = m_meshes->posedBounds(seen.handle, seen.mesh.getId());
  const float radius =
      bounds && !bounds->empty()
          ? glm::max(glm::length(bounds->min), glm::length(bounds->max))
          : 0.0f;
  const glm::vec3 went(seen.model[3] - last->model[3]);
  const float along = glm::length(glm::vec2(went));
  float turned = 0.0f;

  for (int axis = 0; axis < 3; ++axis)
    turned = glm::max(
        turned,
        glm::length(glm::vec3(seen.model[axis] - last->model[axis])) * radius);

  // A wheel turns as it goes; one steered where it stands slides. Gone further
  // than its turning can tell (it turns round in under 6.3 radii): as last
  // time.
  constexpr float TEXEL = DEFORMATION_TEXEL;
  const bool rolled =
      along > radius
          ? last->rolled
          : along >= 0.5f * TEXEL && turned >= TEXEL && turned > 0.5f * along;
  float stride = SLIDE_STRIDE;

  // Its radius is how far it reaches below its middle (its axle).
  if (rolled)
    stride =
        glm::clamp(std::sqrt(8.0f * ROLL_ERROR *
                             glm::max(seen.model[3].z -
                                          bounds->transformed(seen.model).min.z,
                                      0.0f)),
                   TEXEL,
                   ROLL_STRIDE_MOST);

  if (along < stride &&
      (rolled || (std::abs(went.z) < RISE_STRIDE && turned < TEXEL)))
    return;

  // Enough of its presses waiting: later, along all the way it's gone.
  if (last->waiting >= MOST_WAITING && !grounds.empty() &&
      last->waitingIn == grounds.front().taken)
    return;

  const MarkPress press{
      .farthest = glm::max(
          FARTHEST_SWEEP, FASTEST * static_cast<float>(m_now - last->at)),
      .motion = glm::vec2(went),
      .rolled = rolled,
      .stride = stride};

  if (last->waitingIn != grounds.front().taken)
  {
    last->waiting = 0;
    last->waitingIn = grounds.front().taken;
  }

  if (pressed(seen, press, grounds))
    ++last->waiting;

  last->at = m_now;
  last->model = seen.model;
  last->rolled = rolled;
}

float MarkGatherer::lowestOf(const Seen& seen, float bound)
{
  if (m_meshes->skinPose(seen.handle, seen.mesh.getId()))
    return bound;

  const std::shared_ptr<const UndersideMesh> ready = readyMesh(seen.handle);
  return ready->empty() ? bound
                        : glm::max(lowestPoint(*ready, seen.model), bound);
}

bool MarkGatherer::pressed(const Seen& seen,
                           const MarkPress& press,
                           std::span<const Ground> grounds)
{
  // A skinned mesh as an animator poses it (a foot down where it steps).
  const Aabb* bounds = m_meshes->posedBounds(seen.handle, seen.mesh.getId());

  if (!bounds || bounds->empty())
    return false;

  const Aabb world = bounds->transformed(seen.model);
  bool any = false;

  for (const Ground& ground : grounds)
  {
    const GroundSurface& surface = *ground.surface;

    if (ground.entity == seen.mesh || world.max.x < surface.low().x ||
        world.max.y < surface.low().y || world.min.x > surface.high().x ||
        world.min.y > surface.high().y)
      continue;

    const std::optional<float> below =
        this->below(surface, seen, world, press.rolled);

    if (!below || world.min.z > *below)
      continue;

    SFS_PROFILE_COUNT("deformation/meshes pressed", 1);
    MarkPress step = press;
    step.below = *below;
    step.model = seen.model;
    describe(seen, step);

    // Its underside found by the worker, unless it's posed.
    if (!m_meshes->skinPose(seen.handle, seen.mesh.getId()))
      step.mesh = readyMesh(seen.handle);

    if (ground.cells)
    {
      // Over all it went across.
      const glm::vec2 back = glm::length(press.motion) < press.farthest
                                 ? -press.motion
                                 : glm::vec2(0.0f);
      const glm::vec2 low(world.min);
      const glm::vec2 high(world.max);
      step.softness = softnessOver(*ground.cells,
                                   glm::min(low, low + back),
                                   glm::max(high, high + back));
    }

    ground.steps->push_back(std::move(step));
    any = true;
  }

  return any;
}

std::shared_ptr<const UndersideMesh> MarkGatherer::readyMesh(MeshHandle handle)
{
  // Made ready once (again if the mesh is changed).
  const std::span<const glm::vec3> positions = m_meshes->positions(handle);
  const std::span<const uint32_t> indices = m_meshes->indices(handle);
  Ready& ready = m_ready[handle.id];

  if (!ready.mesh || ready.positions != positions.data() ||
      ready.vertices != positions.size() || ready.indices != indices.data() ||
      ready.corners != indices.size())
    ready = {.corners = indices.size(),
             .indices = indices.data(),
             .mesh = std::make_shared<const UndersideMesh>(positions, indices),
             .positions = positions.data(),
             .vertices = positions.size()};

  return ready.mesh;
}

SoftnessPatch MarkGatherer::softnessOver(const GroundComponent& cells,
                                         glm::vec2 low,
                                         glm::vec2 high)
{
  const GroundGrid& grid = cells.grid;
  SoftnessPatch patch;

  if (grid.empty())
    return patch;

  // The cells round it, and one more each way to blend with.
  const glm::vec2 most(grid.size() - 1);
  const auto cellOf = [&](glm::vec2 point)
  {
    return glm::ivec2(
        glm::clamp(glm::floor((point - grid.origin()) / grid.cellSize() - 0.5f),
                   glm::vec2(0.0f),
                   most));
  };
  const glm::ivec2 first = cellOf(low);
  const glm::ivec2 last = glm::min(cellOf(high) + 1, grid.size() - 1);
  patch.origin = grid.centreOf(first);
  patch.size = last - first + 1;
  patch.spacing = grid.cellSize();
  patch.softness.reserve(std::size_t(patch.size.x) * patch.size.y);

  for (int y = first.y; y <= last.y; ++y)
    for (int x = first.x; x <= last.x; ++x)
    {
      const std::size_t cell = grid.indexOf({x, y});
      const std::size_t kind = grid.materialAt(cell);
      const GroundMaterial* material = cells.materials.get(kind);
      patch.softness.push_back(
          material ? ground::softness(*material, grid.stateAt(cell)) : 1.0f);
    }

  return patch;
}

const WheelComponent* MarkGatherer::wheelOf(const Seen& seen)
{
  for (Entity part = seen.mesh; part.isValid();
       part = hierarchy::parentOf(part))
  {
    if (const WheelComponent* wheel = part.getComponent<const WheelComponent>())
      return wheel->load > 0.0f ? wheel : nullptr;

    if (part == seen.owner)
      break;
  }

  return nullptr;
}

} // namespace sfs
