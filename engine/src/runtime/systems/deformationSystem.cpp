#include "engine/runtime/systems/deformationSystem.h"

#include "engine/core/components/deformableSurfaceComponent.h"
#include "engine/core/components/deformerComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/meshLibrary.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

// How far above the ground a deformer's underside is looked at (metres):
// enough for a ridge and the lugs above the tyre's lowest point (a wheel
// sunk below the ground, above its lowest point).
constexpr float ABOVE_GROUND = 0.12f;
// How far a tyre's lugs stand proud (metres): a rut's floor that deep is
// left as its lugs marked it when its walls slump (PressSettings::tread).
constexpr float TREAD = 0.03f;
// Most presses a step for one of a deformer's meshes along the way it went
// since it last pressed (sliding, and rolling: each of more places, their
// lowest, if there are more), and the farthest it's pressed along (further
// in a step, it was put there, not driven): FARTHEST_SWEEP, or as far as
// FASTEST goes in the step's game time.
constexpr int MOST_SWEEPS = 16;
constexpr int MOST_ROLLS = 4;
constexpr float FARTHEST_SWEEP = 1.0f;
constexpr float FASTEST = 25.0f;
// How far a deformer's mesh goes before it presses again (metres), rather
// than each step, so what it costs goes with the distance, not the step
// rate. One rolling (a wheel) is pressed where it is, often enough that
// the ground under each lug is pressed within ROLL_ERROR of as deep as
// pressing it each step would (a wheel of radius r, pressed each s, is at
// most s * s / 8r above its lowest: 8 cm on one of 80 cm, 5 cm on one of
// 30); one sliding (a blade) is swept along the way it went, each
// SLIDE_STRIDE, or sooner once it's sunk or risen (lowered) RISE_STRIDE or
// turned enough to move any of it a texel.
constexpr float ROLL_ERROR = 0.001f;
constexpr float ROLL_STRIDE_MOST = 0.12f;
constexpr float SLIDE_STRIDE = 0.06f;
constexpr float RISE_STRIDE = 0.003f;
// The ground under a deformer is looked up at the corners of blocks of this
// many texels square (DeformationSystem::groundUnder()).
constexpr int GROUND_BLOCK = 4;

} // namespace

DeformationSystem::DeformationSystem(MeshLibrary& meshes, AssetStore& assets)
    : m_assets(assets), m_meshes(meshes)
{
}

void DeformationSystem::create()
{
  m_noPress = debugFeatures::flag("SFS_DEFORMATION_NO_PRESS");

  if (m_noPress)
    LOG_INFO("Deformers press nothing (SFS_DEFORMATION_NO_PRESS)");
}

void DeformationSystem::update(double deltaTime)
{
  // Which surfaces are deformable changes with their materials, which are
  // only drawn once a frame.
  const uint64_t frame = time().frame();

  if (m_lookedIn != frame)
  {
    m_lookedIn = frame;
    lookForSurfaces();
  }

  // Each step presses where the deformers went in the last one (so the step's
  // systems stand on the ground as it left it): before the first, none has
  // gone anywhere.
  const bool first = !m_stepped;
  m_stepped = true;

  if (m_noPress || first)
    return;

  SFS_PROFILE_SCOPE("deformation/press");
  deform(static_cast<float>(deltaTime));
}

void DeformationSystem::clearRegion(const Entity& ground,
                                    std::span<const glm::vec2> polygon)
{
  if (DeformableSurfaceComponent* surface =
          ground.isValid() ? ground.getComponent<DeformableSurfaceComponent>()
                           : nullptr)
    surface->map.clear(polygon);
}

void DeformationSystem::clearRegion(const Entity& ground,
                                    glm::vec2 low,
                                    glm::vec2 high)
{
  if (DeformableSurfaceComponent* surface =
          ground.isValid() ? ground.getComponent<DeformableSurfaceComponent>()
                           : nullptr)
    surface->map.clear(low, high);
}

std::optional<float> DeformationSystem::heightAt(const Entity& ground,
                                                 glm::vec2 point) const
{
  const DeformableSurfaceComponent* surface =
      ground.isValid() ? ground.getComponent<const DeformableSurfaceComponent>()
                       : nullptr;

  if (!surface || !surface->surface)
    return std::nullopt;

  const std::optional<GroundSurface::Point> at = surface->surface->at(point);

  if (!at)
    return std::nullopt;

  return at->height + surface->map.sample(point);
}

bool DeformationSystem::load(const Entity& ground,
                             std::span<const uint8_t> bytes)
{
  DeformationMap* into = map(ground);
  return into && into->load(bytes);
}

DeformationMap* DeformationSystem::map(const Entity& ground)
{
  DeformableSurfaceComponent* surface = surfaceOf(ground);
  return surface ? &surface->map : nullptr;
}

float DeformationSystem::offsetAt(const Entity& ground, glm::vec2 point) const
{
  const DeformableSurfaceComponent* surface =
      ground.isValid() ? ground.getComponent<const DeformableSurfaceComponent>()
                       : nullptr;
  return surface ? surface->map.sample(point) : 0.0f;
}

void DeformationSystem::relax(const Entity& ground, float smooth, float fade)
{
  if (DeformableSurfaceComponent* surface =
          ground.isValid() ? ground.getComponent<DeformableSurfaceComponent>()
                           : nullptr)
    surface->map.relax(smooth, fade);
}

void DeformationSystem::relax(const Entity& ground,
                              std::span<const glm::ivec2> tiles,
                              std::span<const glm::vec4> corners)
{
  if (DeformableSurfaceComponent* surface =
          ground.isValid() ? ground.getComponent<DeformableSurfaceComponent>()
                           : nullptr)
    surface->map.relax(tiles, corners);
}

std::vector<uint8_t> DeformationSystem::save(const Entity& ground) const
{
  const DeformableSurfaceComponent* surface =
      ground.isValid() ? ground.getComponent<const DeformableSurfaceComponent>()
                       : nullptr;
  return surface ? surface->map.save() : DeformationMap().save();
}

void DeformationSystem::setContacts(const Entity& ground,
                                    DeformerContacts contacts)
{
  if (DeformableSurfaceComponent* surface = surfaceOf(ground))
    surface->contacts = std::move(contacts);
}

void DeformationSystem::setSoftness(const Entity& ground, float softness)
{
  DeformableSurfaceComponent* surface = surfaceOf(ground);

  if (!surface)
    return;

  surface->softness = std::clamp(softness, 0.0f, 1.0f);
  surface->softnessAt = nullptr;
}

void DeformationSystem::setSoftness(const Entity& ground,
                                    SurfaceSoftness softness)
{
  if (DeformableSurfaceComponent* surface = surfaceOf(ground))
    surface->softnessAt = std::move(softness);
}

void DeformationSystem::stamp(const Entity& ground,
                              glm::vec2 center,
                              float heading,
                              glm::vec2 size,
                              float depth,
                              const std::string& shape)
{
  DeformationMap* into = map(ground);

  if (!into)
    return;

  const std::shared_ptr<const TextureData> image =
      shape.empty() ? nullptr : m_assets.imageTexture(shape);
  PressSettings settings;
  settings.ridge = 0.4f;
  settings.ridgeWidth = 0.06f;
  settings.ridgeMost = std::max(0.005f, depth * 0.5f);
  into->stamp(center, heading, size, depth, image.get(), settings);
}

const DeformationSystem::Corner&
DeformationSystem::cornerAt(const DeformableSurfaceComponent& surface,
                            const Underside& bottom,
                            int x,
                            int y,
                            int across)
{
  Corner& corner = m_corners[std::size_t(y) * across + x];

  if (corner.asked)
    return corner;

  corner.asked = true;
  const glm::vec2 point =
      surface.map.centerOf(bottom.from + glm::ivec2(x, y) * GROUND_BLOCK);
  corner.on = surface.surface->at(point, corner.triangle).has_value();
  const float softness =
      surface.softnessAt ? surface.softnessAt(point) : surface.softness;
  corner.softness = std::clamp(softness, 0.0f, 1.0f);
  return corner;
}

void DeformationSystem::deform(float seconds)
{
  // Nothing to press: where each mesh last pressed is forgotten.
  const bool anySurface =
      !registry->query<DeformableSurfaceComponent>().empty();

  for (DeformerComponent& deformer : registry->query<DeformerComponent>())
  {
    if (!anySurface)
    {
      deformer.presses.clear();
      continue;
    }

    for (DeformerPress& press : deformer.presses)
      press.seen = false;
  }

  if (!anySurface)
    return;

  const float farthest = std::max(FARTHEST_SWEEP, FASTEST * seconds);
  meshesToPress();

  for (const Pressing& pressing : m_pressing)
    pressIfMoved(pressing, farthest);

  for (DeformerComponent& deformer : registry->query<DeformerComponent>())
    std::erase_if(deformer.presses,
                  [](const DeformerPress& press) { return !press.seen; });
}

float DeformationSystem::footprintOf(const DeformableSurfaceComponent& surface,
                                     const Underside& piece,
                                     glm::ivec2 from,
                                     const Underside& over,
                                     const DeformerComponent& deformer,
                                     glm::vec2 forward,
                                     const TextureData* tread,
                                     Pressed& pressed)
{
  // Each texel pressed down to its sink below the underside, deeper on soft
  // soil and where the tread presses.
  const glm::vec2 side(-forward.y, forward.x);
  m_footprint.from = from;
  m_footprint.size = piece.size;
  m_footprint.target.assign(
      piece.bottom.size(), std::numeric_limits<float>::quiet_NaN());
  m_footprint.coverage.assign(piece.coverage.begin(), piece.coverage.end());
  float deepest = 0.0f;

  for (int y = 0; y < piece.size.y; ++y)
    for (int x = 0; x < piece.size.x; ++x)
    {
      const std::size_t i = std::size_t(y) * piece.size.x + x;
      const glm::ivec2 at = from + glm::ivec2(x, y) - over.from;
      const std::size_t under = std::size_t(at.y) * over.size.x + at.x;

      if (std::isnan(piece.bottom[i]) || std::isnan(m_groundHeight[under]))
        continue;

      const float soft = m_groundSoftness[under];
      const float sink =
          deformer.sinkDepth *
          glm::mix(
              1.0f, soft, std::clamp(deformer.softnessResponse, 0.0f, 1.0f));
      float pattern = 0.0f;

      if (tread)
      {
        const glm::vec2 c = surface.map.centerOf(from + glm::ivec2(x, y));
        const float size = std::max(deformer.treadSize, 0.01f);
        const glm::vec2 uv =
            glm::vec2(glm::dot(c, forward), glm::dot(c, side)) / size;
        pattern = redAt(*tread, glm::fract(uv)) * deformer.treadDepth * soft;
      }

      m_footprint.target[i] =
          piece.bottom[i] - m_groundHeight[under] - sink - pattern;
      deepest = std::min(deepest, m_footprint.target[i]);
      pressed.softness += soft;
      ++pressed.texels;
    }

  return deepest;
}

void DeformationSystem::groundInBlock(const DeformableSurfaceComponent& surface,
                                      const Underside& bottom,
                                      glm::ivec2 first,
                                      glm::ivec2 last,
                                      const Corner* const (&corners)[4])
{
  const GroundSurface& ground = *surface.surface;
  const glm::ivec2 size = bottom.size;
  bool oneTriangle = true;

  for (const Corner* corner : corners)
    oneTriangle =
        oneTriangle && corner->on && corner->triangle == corners[0]->triangle;

  for (int y = first.y; y < last.y; ++y)
    for (int x = first.x; x < last.x; ++x)
    {
      const std::size_t i = std::size_t(y) * size.x + x;

      if (std::isnan(bottom.bottom[i]))
        continue;

      const glm::vec2 point =
          surface.map.centerOf(bottom.from + glm::ivec2(x, y));

      if (oneTriangle)
        m_groundHeight[i] = ground.heightOn(corners[0]->triangle, point);
      else if (const std::optional<GroundSurface::Point> here =
                   ground.at(point))
        m_groundHeight[i] = here->height;

      const glm::vec2 f = glm::vec2(glm::ivec2(x, y) - first) /
                          static_cast<float>(GROUND_BLOCK);
      m_groundSoftness[i] =
          glm::mix(glm::mix(corners[0]->softness, corners[1]->softness, f.x),
                   glm::mix(corners[2]->softness, corners[3]->softness, f.x),
                   f.y);
    }
}

void DeformationSystem::groundUnder(const DeformableSurfaceComponent& surface,
                                    const Underside& bottom)
{
  // Looked up at the corners of blocks of GROUND_BLOCK x GROUND_BLOCK texels
  // (each once, and only around texels under the deformer). Where a block's
  // corners are all on one of the surface's triangles, the texels between
  // are on its plane (else each is looked up); the softness is the corners'
  // between them (the same, where it's the same at all four: a game's
  // softness is asked for once a block, not for each texel).
  const glm::ivec2 size = bottom.size;
  const glm::ivec2 blocks = (size + GROUND_BLOCK - 1) / GROUND_BLOCK;
  const int across = blocks.x + 1;
  m_corners.assign(std::size_t(across) * (blocks.y + 1), Corner{});
  const std::size_t count = std::size_t(size.x) * size.y;
  m_groundHeight.assign(count, std::numeric_limits<float>::quiet_NaN());
  m_groundSoftness.assign(count, 0.0f);

  for (int by = 0; by < blocks.y; ++by)
    for (int bx = 0; bx < blocks.x; ++bx)
    {
      const glm::ivec2 first = glm::ivec2(bx, by) * GROUND_BLOCK;
      const glm::ivec2 last = glm::min(first + GROUND_BLOCK, size);
      bool any = false;

      for (int y = first.y; y < last.y && !any; ++y)
        for (int x = first.x; x < last.x && !any; ++x)
          any = !std::isnan(bottom.bottom[std::size_t(y) * size.x + x]);

      if (!any)
        continue;

      const Corner* const corners[4] = {
          &cornerAt(surface, bottom, bx, by, across),
          &cornerAt(surface, bottom, bx + 1, by, across),
          &cornerAt(surface, bottom, bx, by + 1, across),
          &cornerAt(surface, bottom, bx + 1, by + 1, across)};
      groundInBlock(surface, bottom, first, last, corners);
    }
}

void DeformationSystem::laySurface(const Entity& entity,
                                   MeshHandle mesh,
                                   DeformableSurfaceComponent& surface)
{
  const Aabb* bounds = m_meshes.bounds(mesh);

  if (m_meshes.isMissing(mesh) || !bounds || bounds->empty())
    return;

  const glm::mat4 model = hierarchy::worldMatrix(entity);

  if (surface.surface && surface.mesh == mesh.id && surface.model == model)
    return;

  surface.surface =
      std::make_shared<const GroundSurface>(m_meshes.positions(mesh),
                                            m_meshes.indices(mesh),
                                            m_meshes.uvs(mesh),
                                            model);
  surface.mesh = mesh.id;
  surface.model = model;
}

std::optional<float> DeformationSystem::lookedAtBelow(const GroundSurface& lay,
                                                      const Entity& mesh,
                                                      MeshHandle handle,
                                                      const glm::mat4& model,
                                                      const Aabb& world,
                                                      bool rolled)
{
  // Near the ground under it at all?
  const glm::vec2 middle = (glm::vec2(world.min) + glm::vec2(world.max)) * 0.5f;
  const std::optional<GroundSurface::Point> under = lay.at(middle);

  if (!under)
    return std::nullopt;

  // A wheel sat down into the ground, in mud, is looked at from its lowest,
  // so it costs no more than on firm ground. Its lowest point, not its
  // bounds': turned, their corners reach as much as 1.4 x its radius below
  // its axle, and from there nothing of it would be under `below`: it'd
  // press only at each quarter turn, a rut of separate scoops.
  const float floor =
      rolled ? std::min(under->height,
                        lowestPointOf(mesh, handle, model, world.min.z))
             : under->height;
  return floor + ABOVE_GROUND;
}

void DeformationSystem::lookForSurfaces()
{
  for (DeformableSurfaceComponent& surface :
       registry->query<DeformableSurfaceComponent>())
    surface.deformable = false;

  m_found.clear();

  for (auto [entity, renderer] :
       registry->query<With<TransformComponent>, MeshRendererComponent>())
  {
    const std::optional<DrawnTerrain> drawn = drawnTerrain(m_meshes, renderer);

    if (!drawn || !drawn->look->terrain->deformable)
      continue;

    DeformableSurfaceComponent* surface =
        entity.getComponent<DeformableSurfaceComponent>();

    if (!surface)
    {
      m_found.push_back(entity);
      continue;
    }

    surface->deformable = true;
    laySurface(entity, renderer.mesh, *surface);
  }

  // Surfaces new since: given their component once the query's done.
  for (const Entity& entity : m_found)
  {
    DeformableSurfaceComponent* surface = surfaceOf(entity);
    surface->deformable = true;
    laySurface(
        entity, entity.getComponent<MeshRendererComponent>()->mesh, *surface);
  }
}

void DeformationSystem::lowestOf(const Underside& here,
                                 std::span<const glm::ivec2> shifts,
                                 Underside& out)
{
  glm::ivec2 low(std::numeric_limits<int>::max());
  glm::ivec2 high(std::numeric_limits<int>::lowest());

  for (const glm::ivec2 shift : shifts)
  {
    low = glm::min(low, here.from - shift);
    high = glm::max(high, here.from + here.size - shift);
  }

  out.from = low;
  out.size = high - low;
  out.bottom.assign(std::size_t(out.size.x) * out.size.y,
                    std::numeric_limits<float>::quiet_NaN());
  out.coverage.assign(out.bottom.size(), 0.0f);

  for (const glm::ivec2 shift : shifts)
  {
    const glm::ivec2 at = here.from - shift - out.from;

    for (int y = 0; y < here.size.y; ++y)
      for (int x = 0; x < here.size.x; ++x)
      {
        const std::size_t from = std::size_t(y) * here.size.x + x;
        const float z = here.bottom[from];

        if (std::isnan(z))
          continue;

        const std::size_t to = std::size_t(at.y + y) * out.size.x + at.x + x;

        if (std::isnan(out.bottom[to]) || z < out.bottom[to])
          out.bottom[to] = z;

        out.coverage[to] = std::max(out.coverage[to], here.coverage[from]);
      }
  }
}

float DeformationSystem::lowestPointOf(const Entity& mesh,
                                       MeshHandle handle,
                                       const glm::mat4& model,
                                       float bound)
{
  if (m_meshes.skinPose(handle, mesh.getId()))
    return bound;

  const UndersideMesh& ready = readyMesh(handle);

  if (ready.empty())
    return bound;

  return std::max(lowestPoint(ready, model), bound);
}

void DeformationSystem::meshesToPress()
{
  // Each deformer's own mesh, and a deformer's that covers its children
  // those below it that have none of their own: only the meshes the
  // renderers' query has (joined, with a transform), in its order, id order,
  // the order they're pressed in.
  m_pressing.clear();

  for (auto [entity, deformer] : registry->query<const DeformerComponent>())
  {
    if (!deformer.enabled)
      continue;

    m_pressing.push_back({.mesh = entity, .owner = entity});

    if (deformer.children)
      pressingBelow(entity, entity);
  }

  const std::vector<Entity>& meshes =
      registry->query<With<TransformComponent>, MeshRendererComponent>()
          .entities();
  std::erase_if(m_pressing,
                [&](const Pressing& pressing)
                {
                  const auto at = std::lower_bound(
                      meshes.begin(),
                      meshes.end(),
                      pressing.mesh.getId(),
                      [](const Entity& mesh, Entity::EntityId id)
                      { return mesh.getId() < id; });
                  return at == meshes.end() || *at != pressing.mesh;
                });
  std::sort(m_pressing.begin(),
            m_pressing.end(),
            [](const Pressing& a, const Pressing& b)
            { return a.mesh.getId() < b.mesh.getId(); });
}

DeformationSystem::Moved DeformationSystem::movedFrom(const glm::mat4& was,
                                                      const glm::mat4& now,
                                                      float radius)
{
  Moved moved;
  moved.along = glm::length(glm::vec2(now[3] - was[3]));
  moved.rise = std::abs(now[3].z - was[3].z);

  for (int axis = 0; axis < 3; ++axis)
    moved.turned = std::max(
        moved.turned, glm::length(glm::vec3(now[axis] - was[axis])) * radius);

  return moved;
}

void DeformationSystem::placesAlong(glm::vec2 motion,
                                    bool rolled,
                                    float stride,
                                    float farthest,
                                    float texel)
{
  // Pressed all along the way it went since it last pressed, its underside
  // moved back along it: sliding (a blade's edge), at each texel, so each
  // blade cuts a groove, not a row of dimples, and the soil it pushes aside
  // rises evenly along it; rolling, at each stride, where it went further
  // than two in a step, so its track's unbroken.
  const float moved = glm::length(motion);
  int places = 1;

  if (moved > 1e-6f && moved < farthest)
  {
    const float each = rolled ? stride : texel;

    if (!rolled || moved > 2.0f * stride)
      places = static_cast<int>(std::ceil(moved / std::max(each, texel)));
  }

  m_shifts.clear();

  for (int k = 1; k <= places; ++k)
  {
    const glm::ivec2 shift =
        k >= places
            ? glm::ivec2(0)
            : glm::ivec2(glm::round(
                  motion * (1.0f - static_cast<float>(k) / places) / texel));

    if (m_shifts.empty() || shift != m_shifts.back())
      m_shifts.push_back(shift);
  }
}

DeformationSystem::Pressed
DeformationSystem::pressAlong(DeformableSurfaceComponent& surface,
                              const Underside& over,
                              const DeformerComponent& deformer,
                              const glm::mat4& model,
                              glm::vec2 motion,
                              bool rolled,
                              const TextureData* tread)
{
  // At most MOST_SWEEPS (MOST_ROLLS) presses, each of an even share of the
  // places along the way (their lowest) if there are more.
  const int count = static_cast<int>(m_shifts.size());
  const int presses = std::min(count, rolled ? MOST_ROLLS : MOST_SWEEPS);
  const glm::vec2 forward = glm::normalize(glm::vec2(model[0]) + 1e-9f);
  PressSettings settings;
  settings.ridge = deformer.ridge;
  settings.ridgeWidth = std::max(0.15f, deformer.sinkDepth * 2.5f);
  const float ridgeMost = std::max(0.01f, deformer.sinkDepth * 0.4f);
  settings.motion = motion;
  settings.tread = rolled ? TREAD : 0.0f;
  Pressed pressed;

  for (int k = 0; k < presses; ++k)
  {
    // This press's share of the places: one, or the lowest of several.
    const int first = k * count / presses;
    const int end = (k + 1) * count / presses;
    const Underside* piece = &m_bottom;
    glm::ivec2 from = m_bottom.from - m_shifts[first];

    if (end - first > 1)
    {
      lowestOf(
          m_bottom,
          std::span<const glm::ivec2>(m_shifts).subspan(first, end - first),
          m_piece);
      piece = &m_piece;
      from = m_piece.from;
    }

    const float deepest = footprintOf(
        surface, *piece, from, over, deformer, forward, tread, pressed);
    pressed.lowest = std::min(pressed.lowest, deepest);
    // A wheel sunk deep (in mud) pushes its ridge up higher.
    settings.ridgeMost =
        rolled ? std::max(ridgeMost, -0.4f * deepest) : ridgeMost;
    SFS_PROFILE_SCOPE("deformation/map press");
    pressed.pressed += surface.map.press(m_footprint, settings);
  }

  return pressed;
}

void DeformationSystem::pressIfMoved(const Pressing& pressing, float farthest)
{
  const Entity& mesh = pressing.mesh;
  DeformerComponent* deformer =
      pressing.owner.getComponent<DeformerComponent>();
  const MeshHandle handle =
      mesh.getComponent<const MeshRendererComponent>()->mesh;
  SFS_PROFILE_COUNT("deformation/meshes looked at", 1);

  // Only once it's gone far enough since it last pressed (pressing again
  // where it stands changes nothing).
  const glm::mat4 model = hierarchy::worldMatrix(mesh);
  auto last = std::find_if(deformer->presses.begin(),
                           deformer->presses.end(),
                           [&](const DeformerPress& press)
                           { return press.mesh == mesh; });

  if (last == deformer->presses.end())
  {
    deformer->presses.push_back(
        DeformerPress{.mesh = mesh, .model = model, .seen = true});
    pressMesh(mesh,
              handle,
              model,
              pressing.owner,
              *deformer,
              glm::vec2(0.0f),
              false,
              SLIDE_STRIDE,
              farthest);
    return;
  }

  last->seen = true;
  const Aabb* bounds = m_meshes.posedBounds(handle, mesh.getId());
  const float radius =
      bounds && !bounds->empty()
          ? std::max(glm::length(bounds->min), glm::length(bounds->max))
          : 0.0f;
  const Moved moved = movedFrom(last->model, model, radius);
  const float texel = DEFORMATION_TEXEL;
  // Gone further than its turning can tell (a wheel turns round in under
  // 6.3 radii): as it went last time.
  const bool rolled =
      moved.along > radius ? last->rolled : rolling(moved, texel);
  // Rolling: its radius is how far it reaches below its middle (its axle).
  const float stride =
      rolled
          ? std::clamp(std::sqrt(8.0f * ROLL_ERROR *
                                 std::max(model[3].z -
                                              bounds->transformed(model).min.z,
                                          0.0f)),
                       texel,
                       ROLL_STRIDE_MOST)
          : SLIDE_STRIDE;

  if (moved.along < stride &&
      (rolled || (moved.rise < RISE_STRIDE && moved.turned < texel)))
    return;

  SFS_PROFILE_COUNT("deformation/meshes pressed", 1);
  const glm::vec2 motion(model[3] - last->model[3]);
  last->model = model;
  last->rolled = rolled;
  pressMesh(mesh,
            handle,
            model,
            pressing.owner,
            *deformer,
            motion,
            rolled,
            stride,
            farthest);
}

void DeformationSystem::pressingBelow(const Entity& entity, const Entity& owner)
{
  for (const Entity& child : hierarchy::childrenOf(entity))
  {
    if (child.hasComponent<DeformerComponent>())
      continue;

    m_pressing.push_back({.mesh = child, .owner = owner});
    pressingBelow(child, owner);
  }
}

void DeformationSystem::pressMesh(const Entity& mesh,
                                  MeshHandle handle,
                                  const glm::mat4& model,
                                  const Entity& owner,
                                  const DeformerComponent& deformer,
                                  glm::vec2 motion,
                                  bool rolled,
                                  float stride,
                                  float farthest)
{
  // A skinned mesh as an animator poses it (a foot down where it steps).
  const Aabb* bounds = m_meshes.posedBounds(handle, mesh.getId());

  if (!bounds || bounds->empty())
    return;

  const Aabb world = bounds->transformed(model);
  const std::shared_ptr<const TextureData> tread =
      deformer.tread.empty() ? nullptr : m_assets.imageTexture(deformer.tread);

  for (auto [ground, surface] : registry->query<DeformableSurfaceComponent>())
  {
    if (!surface.deformable || !surface.surface || surface.surface->empty() ||
        ground == mesh)
      continue;

    const GroundSurface& lay = *surface.surface;

    if (world.max.x < lay.low().x || world.max.y < lay.low().y ||
        world.min.x > lay.high().x || world.min.y > lay.high().y)
      continue;

    const std::optional<float> below =
        lookedAtBelow(lay, mesh, handle, model, world, rolled);

    if (!below || world.min.z > *below)
      continue;

    {
      SFS_PROFILE_SCOPE("deformation/underside");
      undersideOf(mesh, handle, model, *below, surface.map.texel());
    }

    if (m_bottom.empty())
      continue;

    placesAlong(motion, rolled, stride, farthest, surface.map.texel());

    // All it goes over, and the ground under that.
    const Underside* over = &m_bottom;

    if (m_shifts.size() > 1)
    {
      lowestOf(m_bottom, m_shifts, m_swept);
      over = &m_swept;
    }

    {
      SFS_PROFILE_SCOPE("deformation/ground under");
      groundUnder(surface, *over);
    }

    const Pressed pressed = pressAlong(
        surface, *over, deformer, model, motion, rolled, tread.get());

    if (surface.contacts)
      surface.contacts(DeformerContact{
          .deformer = owner,
          .mesh = mesh,
          .low = surface.map.centerOf(over->from),
          .high = surface.map.centerOf(over->from + over->size - 1),
          .motion = motion,
          .sinkDepth = deformer.sinkDepth,
          .pressed = pressed.pressed,
          .depth = -pressed.lowest,
          .softness =
              pressed.texels > 0 ? pressed.softness / pressed.texels : 0.0f});
  }
}

const UndersideMesh& DeformationSystem::readyMesh(MeshHandle handle)
{
  // Made ready once (again if the mesh is changed).
  const std::span<const glm::vec3> positions = m_meshes.positions(handle);
  const std::span<const uint32_t> indices = m_meshes.indices(handle);
  Ready& ready = m_ready[handle.id];

  if (!ready.mesh || ready.positions != positions.data() ||
      ready.vertices != positions.size() || ready.indices != indices.data() ||
      ready.corners != indices.size())
  {
    ready.mesh = std::make_unique<UndersideMesh>(positions, indices);
    ready.positions = positions.data();
    ready.vertices = positions.size();
    ready.indices = indices.data();
    ready.corners = indices.size();
  }

  return *ready.mesh;
}

bool DeformationSystem::rolling(const Moved& moved, float texel)
{
  // A wheel steered where it stands slides.
  return moved.along >= 0.5f * texel && moved.turned >= texel &&
         moved.turned > 0.5f * moved.along;
}

DeformableSurfaceComponent* DeformationSystem::surfaceOf(const Entity& ground)
{
  if (!ground.isValid())
    return nullptr;

  if (!ground.hasComponent<DeformableSurfaceComponent>())
    ground.addComponent<DeformableSurfaceComponent>();

  return ground.getComponent<DeformableSurfaceComponent>();
}

void DeformationSystem::undersideOf(const Entity& mesh,
                                    MeshHandle handle,
                                    const glm::mat4& model,
                                    float below,
                                    float texel)
{
  // Posed by an animator: as it's posed now.
  if (m_meshes.skinPose(handle, mesh.getId()))
  {
    underside(m_meshes.posedPositions(handle, mesh.getId()),
              m_meshes.indices(handle),
              model,
              below,
              texel,
              m_bottom);
    return;
  }

  underside(readyMesh(handle), model, below, texel, m_bottom);
}

} // namespace sfs
