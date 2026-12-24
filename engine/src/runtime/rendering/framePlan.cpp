#include "engine/runtime/rendering/framePlan.h"

#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/ambientOcclusion.h"
#include "engine/core/rendering/colorGrading.h"
#include "engine/core/rendering/contactShadows.h"
#include "engine/core/rendering/deformation.h"
#include "engine/core/rendering/fog.h"
#include "engine/core/rendering/frustum.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/lightClusters.h"
#include "engine/core/rendering/lighting.h"
#include "engine/core/rendering/materialGraphCompiler.h" // IWYU pragma: keep (shared_ptr)
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/projectedDecal.h"
#include "engine/core/rendering/puddles.h"
#include "engine/core/rendering/rain.h"
#include "engine/core/rendering/sky.h"
#include "engine/core/rendering/sunShadow.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/sceneData/shaderGlobals.h"
#include "engine/core/sceneData/wind.h"
#include "engine/core/util/clamp.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/uiDraw.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_clip_space.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/scalar_constants.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
// How a grass field's grown, by distance (fractions of its draw distance):
// to where blades have 4 segments, then 2 (then 1); and, thinned the old way
// (grassLegacyThinning()), each lattice's reach.
constexpr std::array<float, 4> GRASS_REACH = {0.2f, 0.4f, 0.65f, 1.0f};
constexpr float GRASS_FINE_DETAIL = 0.12f;
constexpr float GRASS_MID_DETAIL = 0.35f;
// Past here (m), where a blade is a few pixels across (and past the nearest
// list's blades, and the reach of their shadows), the sun's shadow on it is
// found at its vertices, a blade at a time over the band past it (see
// meshGrass.wgsl).
constexpr float GRASS_VERTEX_SUN_FROM = 30.0f;
constexpr float GRASS_VERTEX_SUN_BAND = 10.0f;
// How many blades are kept by distance (see grassKeptShare()): all of them
// out to this many times the spacing of the finest lattice's cells (so
// denser grass thins out sooner, about where its blades crowd as much on
// screen), but no further than this share of the draw distance; past it,
// fewer by this power of the distance; and from this share of the draw
// distance, fewer still, to none at it.
constexpr float GRASS_FULL_CELLS = 770.0f;
constexpr float GRASS_MOST_FULL = 0.3f;
constexpr float GRASS_THINNING = 2.3f;
constexpr float GRASS_FADE_FROM = 0.6f;
// Over how much of its rank a blade grows in (meshGrassGrow.wgsl's
// kGrowIn): the most of a lattice's blades that can be part grown.
constexpr float GRASS_GROW_IN = 0.2f;
// Most blades a field grows a frame (its lists all together), and the most
// cells a side of a lattice.
constexpr double GRASS_MOST_BLADES = 4.0e6;
constexpr int GRASS_MOST_CELLS = 3072;
// The radius (half-size texels) below which depth of field draws no blur: a
// disc a full-size pixel across.
constexpr float FOCUS_LEAST_BLUR = 0.25f;

// How far apart a tuft's blades stand, for how wide they are (TUFT_STEP in
// grassBlade.wgsl), and the widest blades are drawn for their width (far off,
// where few are kept, and mown short: kMostWider and stubby() in
// meshGrassGrow.wgsl).
constexpr float GRASS_TUFT_STEP = 1.125f;
constexpr float GRASS_MOST_WIDER = 4.0f * 1.8f;

// How much wider a blade's shadow is than the blade: a little, so a field's
// shadows hold together at the shadow map's resolution rather than flicker.
constexpr float GRASS_SHADOW_WIDTH = 1.6f;
// How much of the sun's light crossing a field its blades take, for the area
// of blade it meets (meshGrass.wgsl's sunThroughBlades()): upright ones turned
// every way are hit by 2 / pi of theirs, and some light still gets past.
constexpr float GRASS_BLADE_SHADE = 0.24f;
// How much brighter a physical sky's moon's disk is than its light on a
// surface facing it.
constexpr float MOON_DISK_GLOW = 120.0f;

// A terrain's `index`th layer: one it doesn't have, as the first (or plain
// white).
const TerrainLayer& terrainLayer(const TerrainMaterial& terrain,
                                 std::size_t index)
{
  static const TerrainLayer PLAIN;

  if (index < terrain.layers.size())
    return terrain.layers[index];

  return terrain.layers.empty() ? PLAIN : terrain.layers.front();
}

// A projected decal as the lit pass reads it, and its box's bounding sphere.
std::pair<GpuDecal, glm::vec4> gpuDecal(const ProjectedDecal& decal)
{
  const glm::mat4 toBox = glm::inverse(decal.boxToWorld);
  GpuDecal gpu;

  for (int row = 0; row < 3; ++row)
    gpu.toBox[row] =
        glm::vec4(toBox[0][row], toBox[1][row], toBox[2][row], toBox[3][row]);

  gpu.rect = decal.rect;
  gpu.color = decal.color;
  gpu.params = glm::vec4(
      decal.roughness, decal.angleFade, decal.normalMap ? 1.0f : 0.0f, 0.0f);
  const float radius =
      0.5f * std::sqrt(glm::dot(glm::vec3(decal.boxToWorld[0]),
                                glm::vec3(decal.boxToWorld[0])) +
                       glm::dot(glm::vec3(decal.boxToWorld[1]),
                                glm::vec3(decal.boxToWorld[1])) +
                       glm::dot(glm::vec3(decal.boxToWorld[2]),
                                glm::vec3(decal.boxToWorld[2])));
  return {gpu, glm::vec4(glm::vec3(decal.boxToWorld[3]), radius)};
}

// The bearings (radians, in a ground's own XY, `toOwn` from the world) the
// view spans seen from above, from its corners' (the first no more than the
// second, and less than a half turn apart); nothing if it looks too steeply
// down or up for them to say, or spans too much.
std::optional<glm::vec2> viewBearings(const FrameParams& frame,
                                      const glm::mat4& toOwn)
{
  const glm::mat4 toWorld = glm::inverse(frame.viewProjection);
  const glm::mat3 turn(toOwn);
  const glm::vec3 ahead = turn * frame.cameraForward;

  if (glm::length(glm::vec2(ahead)) < 0.2f * glm::length(ahead))
    return std::nullopt;

  const float middle = std::atan2(ahead.y, ahead.x);
  glm::vec2 span(0.0f);

  for (int corner = 0; corner < 4; ++corner)
  {
    const glm::vec4 clip(
        corner & 1 ? 1.0f : -1.0f, corner & 2 ? 1.0f : -1.0f, 0.5f, 1.0f);
    const glm::vec4 point = toWorld * clip;
    const glm::vec3 ray =
        turn * (glm::vec3(point) / point.w - frame.cameraPosition);

    if (glm::length(glm::vec2(ray)) < 0.2f * glm::length(ray))
      return std::nullopt;

    float off = std::atan2(ray.y, ray.x) - middle;
    off = std::remainder(off, glm::two_pi<float>());
    span = glm::vec2(glm::min(span.x, off), glm::max(span.y, off));
  }

  // (A little more, for blades leaning in from either side.)
  span += glm::vec2(-0.1f, 0.1f);

  if (span.y - span.x >= glm::pi<float>())
    return std::nullopt;

  return span + middle;
}

// Appends each instance's bounding sphere, as `mesh` bounds it, placed in the
// world: xyz its centre, w its radius, below zero for each if the mesh has
// gone.
void placeSpheres(std::span<const MeshInstance> instances,
                  const PlannedMesh* mesh,
                  std::vector<glm::vec4>& out)
{
  for (const MeshInstance& instance : instances)
    out.push_back(mesh ? placedSphere(instance.model,
                                      mesh->boundsCenter,
                                      mesh->boundsRadius)
                       : glm::vec4(0.0f, 0.0f, 0.0f, -1.0f));
}

// Whether every point a caster (`sphere`: its centre, w its radius) shadows
// is shown by this cascade alone, never the next: its shadow falls straight
// away from the sun, so where the caster's inside the cascade, short of where
// it blends into the next, so is all of it. `taps` is how far round a point
// the next one looks.
bool holdsShadow(const SunCascade& cascade, const glm::vec4& sphere, float taps)
{
  const float radius = glm::max(cascade.radius, 1e-4f);
  const glm::vec4 center =
      cascade.viewProjection * glm::vec4(glm::vec3(sphere), 1.0f);
  const float across = 1.0f - CASCADE_BLEND - (sphere.w + taps) / radius;
  return std::abs(center.x) < across && std::abs(center.y) < across &&
         center.z * cascade.depthRange > sphere.w + taps;
}
} // namespace

void FramePlan::addGrass(const GrassBatch& batch)
{
  if (m_open && batch.grass.valid())
    m_grassDraws.push_back(batch);
}

void FramePlan::addMesh(const MeshBatch& batch,
                        uint32_t meshSlot,
                        const PlannedMesh& mesh,
                        bool hasBlend)
{
  if (!m_open)
    return;

  // The batch's materials, shared by its draws.
  const auto firstMaterial = static_cast<uint32_t>(m_drawMaterials.size());
  const std::size_t materialCount =
      glm::min(batch.materials.size(), mesh.sections);

  for (std::size_t i = 0; i < materialCount; ++i)
    m_drawMaterials.push_back(batch.materials[i].id);

  const Draw base{meshSlot,
                  0,
                  0,
                  firstMaterial,
                  static_cast<uint32_t>(materialCount),
                  false};

  const auto append = [&](const MeshInstance& instance)
  {
    m_instances.push_back(instance);
    return static_cast<uint32_t>(m_instances.size() - 1);
  };
  const auto seeThrough = [&](uint32_t index, bool allSections)
  {
    Draw draw = base;
    draw.firstInstance = index;
    draw.instanceCount = 1;
    draw.allSections = allSections;
    const glm::vec3 position(m_instances[index].model[3]);
    m_blendDraws.push_back(
        {draw, glm::distance(position, m_frame.cameraPosition)});
  };

  // Drawn together: every instance, back to front, in one see-through draw
  // (its sections all), placed among the scene's see-through things by its
  // middle.
  if (batch.together && !batch.instances.empty())
  {
    m_blendSort.clear();
    float total = 0.0f;

    for (uint32_t i = 0; i < batch.instances.size(); ++i)
    {
      const float distance = glm::distance(
          glm::vec3(batch.instances[i].model[3]), m_frame.cameraPosition);
      total += distance;
      m_blendSort.emplace_back(distance, i);
    }

    // Farthest first; level ones keep the order they came in.
    std::sort(m_blendSort.begin(),
              m_blendSort.end(),
              [](const auto& a, const auto& b) {
                return a.first != b.first ? a.first > b.first
                                          : a.second < b.second;
              });
    Draw together = base;
    together.firstInstance = static_cast<uint32_t>(m_instances.size());
    together.instanceCount = static_cast<uint32_t>(m_blendSort.size());
    together.allSections = true;
    m_instances.reserve(m_instances.size() + m_blendSort.size());

    for (const auto& [distance, i] : m_blendSort)
      m_instances.push_back(batch.instances[i]);

    m_blendDraws.push_back(
        {together, total / static_cast<float>(m_blendSort.size())});
  }

  // Faded instances (tint alpha below 1) draw see-through, after everything
  // opaque; the rest draw together, but their Blend sections join the
  // see-through ones.
  Draw opaque = base;
  opaque.firstInstance = static_cast<uint32_t>(m_instances.size());

  if (!batch.together)
  {
    std::vector<uint32_t> faded;

    for (const MeshInstance& instance : batch.instances)
      if (instance.tint.a < 1.0f)
        faded.push_back(append(instance));

    for (const MeshInstance& instance : batch.instances)
      if (instance.tint.a >= 1.0f)
      {
        const uint32_t index = append(instance);

        if (opaque.instanceCount == 0)
          opaque.firstInstance = index;

        ++opaque.instanceCount;

        if (hasBlend)
          seeThrough(index, false);
      }

    if (opaque.instanceCount > 0)
      m_litDraws.push_back(opaque);

    if (opaque.instanceCount > 0 && batch.shadowInstances.empty())
      m_unshadowedDraws.push_back(opaque);

    for (const uint32_t index : faded)
      seeThrough(index, true);
  }

  if (!batch.lightShadowInstances.empty())
  {
    m_casterBatches.push_back(
        {base, m_casters.size(), batch.lightShadowInstances.size()});
    m_casters.insert(m_casters.end(),
                     batch.lightShadowInstances.begin(),
                     batch.lightShadowInstances.end());
  }

  if (m_frame.shadows.enabled && !batch.shadowInstances.empty())
  {
    Draw shadow = base;
    shadow.firstInstance = static_cast<uint32_t>(m_instances.size());
    shadow.instanceCount = static_cast<uint32_t>(batch.shadowInstances.size());
    m_shadowDraws.push_back(shadow);
    m_instances.insert(m_instances.end(),
                       batch.shadowInstances.begin(),
                       batch.shadowInstances.end());
  }
}

void FramePlan::addUi(const UiDrawList& list)
{
  if (!m_open)
    return;

  for (const auto& part : list.parts)
    m_uiQuads.insert(m_uiQuads.end(), part->begin(), part->end());

  m_uiQuads.insert(m_uiQuads.end(), list.quads.begin(), list.quads.end());
}

bool FramePlan::airGridOn() const
{
  const FogSettings& fog = m_frame.fog;
  const bool fogged = fog.enabled && m_frame.fogDensity > 0.0f;
  const bool perspective = m_frame.projection[3][3] == 0.0f;
  return m_frame.sky.physical != nullptr && perspective &&
         fog.litReach > 0.0f &&
         (fogged || rainVeilDensity(m_frame.rain, m_frame.rainfall) > 0.0f);
}

AirVolumeUniforms FramePlan::airVolumeUniforms() const
{
  AirVolumeUniforms out;
  out.params =
      glm::vec4(0.5f, glm::max(m_frame.fog.lampGlow, 0.0f), 0.0f, 0.0f);
  return out;
}

void FramePlan::begin(const FrameParams& frame)
{
  m_frame = frame;
  m_pointLights.assign(frame.pointLights.begin(), frame.pointLights.end());
  m_frame.pointLights = m_pointLights;

  // The decals, as the lit pass reads them (a camera feed's plan the same
  // ones, which it bins for its own view).
  const std::size_t decals = glm::min(frame.decals.size(), kMaxProjectedDecals);
  m_gpuDecals.resize(decals);
  m_decalSpheres.resize(decals);

  for (std::size_t i = 0; i < decals; ++i)
    std::tie(m_gpuDecals[i], m_decalSpheres[i]) = gpuDecal(frame.decals[i]);

  m_instances.clear();
  m_drawMaterials.clear();
  m_litDraws.clear();
  m_blendDraws.clear();
  m_blendOrder.clear();
  m_shadowDraws.clear();
  m_unshadowedDraws.clear();

  for (std::vector<Draw>& draws : m_cascadeDraws)
    draws.clear();

  m_casterBatches.clear();
  m_casters.clear();
  m_shadowedLights.clear();
  m_grassDraws.clear();
  m_uiQuads.clear();
  m_open = true;
}

PostUniforms FramePlan::bloomUniforms(glm::ivec2 sourceSize) const
{
  const BloomSettings& bloom = m_frame.bloom;
  // Two thirds of each level's from the wider ones at a radius of 1, nearing
  // all of it as the radius grows.
  const float radius = glm::max(bloom.radius, 0.0f);
  const float spread = radius / (radius + 0.5f);
  return {glm::vec4(1.0f / glm::vec2(sourceSize), 0.0f, 0.0f),
          glm::vec4(spread, 0.0f, 0.0f, unitInterval(bloom.intensity))};
}

PostUniforms FramePlan::compositeUniforms(glm::ivec2 source,
                                          glm::ivec2 output) const
{
  const glm::ivec2 viewport = glm::max(source, glm::ivec2(1));
  const BloomSettings& bloom = m_frame.bloom;
  const ColorGrading& grading = m_frame.grading;
  PostUniforms out{};
  // (SFS_FIREFLIES=<least light>: marks the pixels far brighter than
  // those around them, and above that, magenta.)
  static const char* const kFireflies = std::getenv("SFS_FIREFLIES");
  out.texel =
      glm::vec4(1.0f / glm::vec2(glm::max(viewport, glm::ivec2(1))),
                kFireflies ? 1.0f : 0.0f,
                kFireflies ? glm::max(std::atof(kFireflies), 0.0) : 0.0);
  out.bloom = glm::vec4(
      0.0f, 0.0f, 0.0f, bloom.enabled ? unitInterval(bloom.intensity) : 0.0f);
  out.tone = glm::vec4(static_cast<float>(grading.toneMapper),
                       std::exp2(grading.exposure),
                       glm::max(grading.contrast, 0.0f),
                       glm::max(grading.saturation, 0.0f));
  out.grade = glm::vec4(grading.neutral() ? 0.0f : 1.0f,
                        glm::clamp(grading.vignette, 0.0f, 1.0f),
                        glm::clamp(grading.vignetteSoftness, 0.0f, 1.0f),
                        static_cast<float>(glm::max(viewport.x, 1)) /
                            static_cast<float>(glm::max(viewport.y, 1)));
  out.scale = glm::vec4(
      glm::vec2(glm::max(output, glm::ivec2(1))) / glm::vec2(viewport),
      0.0f,
      0.0f);
  const glm::mat3 balance =
      whiteBalanceMatrix(grading.temperature, grading.tint);

  for (int column = 0; column < 3; ++column)
    out.balance[column] = glm::vec4(balance[column], 0.0f);

  out.lift = glm::vec4(grading.lift, 0.0f);
  out.gamma = glm::vec4(1.0f / glm::max(grading.gamma, glm::vec3(0.01f)), 0.0f);
  out.gain = glm::vec4(grading.gain, 0.0f);
  return out;
}

bool FramePlan::contactShadowsOn() const
{
  const ContactShadowSettings& settings = m_frame.contactShadows;
  return settings.enabled && settings.strength > 0.0f &&
         settings.length > 0.0f && m_frame.sky.physical != nullptr;
}

ExposureUniforms FramePlan::exposureUniforms(glm::ivec2 viewport,
                                             float seconds) const
{
  const ColorGrading& grading = m_frame.grading;
  ExposureUniforms out{};
  out.params =
      glm::vec4(std::log2(0.18f) + grading.exposureTarget,
                glm::max(grading.exposureDarken, 0.0f),
                glm::max(grading.exposureBrighten, 0.0f),
                1.0f - std::exp(-glm::max(seconds, 0.0f) *
                                glm::max(grading.exposureSpeed, 0.0f)));

  // While lightning flashes it holds: the flash brightens the scene, and the
  // dark between strikes stays as dark as it was.
  if (m_frame.lightning.active)
    out.params.w = 0.0f;

  out.source = glm::vec4(glm::vec2(glm::max(viewport, glm::ivec2(1))),
                         grading.autoExposure ? 1.0f : 0.0f,
                         unitInterval(grading.exposureAdaptation));
  const float from = glm::clamp(grading.exposureIgnoreDark, 0.0f, 0.95f);
  const float to = 1.0f - unitInterval(grading.exposureIgnoreBright);
  // Always some of the view, however much of it isn't to count.
  out.meter = glm::vec4(from, glm::clamp(to, from + 0.05f, 1.0f), 0.0f, 0.0f);
  return out;
}

void FramePlan::finish(
    glm::ivec2 viewport,
    uint32_t shadowMapResolution,
    uint32_t pointShadowResolution,
    const std::function<const PlannedMesh*(uint32_t)>& meshes)
{
  m_open = false;

  // Farthest first, so nearer see-through things blend over farther ones.
  std::stable_sort(m_blendDraws.begin(),
                   m_blendDraws.end(),
                   [](const BlendDraw& a, const BlendDraw& b)
                   { return a.distance > b.distance; });
  m_blendOrder.clear();

  for (const BlendDraw& blend : m_blendDraws)
    m_blendOrder.push_back(blend.draw);

  // The lights casting shadows, up to the budget, each with the casters
  // within its reach (a caster's bounding sphere, placed, touching the
  // light's), copied into the frame's instances.
  const std::size_t count = glm::min(m_pointLights.size(), kMaxPointLights);
  const std::size_t budget = std::min<std::size_t>(
      m_frame.shadows.pointLights, kMaxShadowedPointLights);
  // (A lightning strike's first: it's what the scene's lit by while it
  // flashes.)
  const int strikeShadow = m_frame.lightning.shadowLight;
  const bool strikeShadowed =
      strikeShadow >= 0 && static_cast<std::size_t>(strikeShadow) < count &&
      budget > 0 &&
      m_pointLights[static_cast<std::size_t>(strikeShadow)].castsShadow;

  if (strikeShadowed)
    m_shadowedLights.push_back({static_cast<std::size_t>(strikeShadow), {}});

  for (std::size_t i = 0; i < count && m_shadowedLights.size() < budget; ++i)
    if (m_pointLights[i].castsShadow &&
        (!strikeShadowed || i != static_cast<std::size_t>(strikeShadow)))
      m_shadowedLights.push_back({i, {}});

  if (!m_shadowedLights.empty())
  {
    m_casterSpheres.clear();

    for (const CasterBatch& batch : m_casterBatches)
      placeSpheres(std::span<const MeshInstance>(m_casters).subspan(
                       batch.first, batch.count),
                   meshes(batch.base.meshSlot),
                   m_casterSpheres);

    for (ShadowedLight& shadowed : m_shadowedLights)
    {
      const PointLight& light = m_pointLights[shadowed.light];

      for (const CasterBatch& batch : m_casterBatches)
      {
        if (batch.count == 0 || m_casterSpheres[batch.first].w < 0.0f)
          continue;

        Draw draw = batch.base;
        draw.firstInstance = static_cast<uint32_t>(m_instances.size());

        for (std::size_t k = 0; k < batch.count; ++k)
        {
          const glm::vec4& sphere = m_casterSpheres[batch.first + k];

          // (A spot's: those in its cone.)
          if (!lightReaches(light, glm::vec3(sphere), sphere.w))
            continue;

          m_instances.push_back(m_casters[batch.first + k]);
          ++draw.instanceCount;
        }

        if (draw.instanceCount > 0)
          shadowed.draws.push_back(draw);
      }
    }
  }

  // Under cloud the sun's light comes from more of the sky around it: its
  // shadows soften (up to x3 overcast).
  const float softness =
      m_frame.shadows.softness *
      (1.0f + 2.0f * glm::clamp(m_frame.lighting.cloudCover, 0.0f, 1.0f));

  // Each sun shadow cascade's casters: those whose bounding sphere, placed,
  // reaches into its box (or beyond it toward the sun, within its depth), but
  // for those whose whole shadow a finer cascade shows.
  const SunCascades& cascades = m_frame.cascades;

  if (m_frame.shadows.enabled && cascades.count > 1)
  {
    m_casterSpheres.clear();

    for (const Draw& shadow : m_shadowDraws)
      placeSpheres(std::span<const MeshInstance>(m_instances)
                       .subspan(shadow.firstInstance, shadow.instanceCount),
                   meshes(shadow.meshSlot),
                   m_casterSpheres);

    for (uint32_t c = 0; c < cascades.count && c < kMaxShadowCascades; ++c)
    {
      const SunCascade& cascade = cascades.cascades[c];
      const float toClip = 1.0f / glm::max(cascade.radius, 1e-4f);
      const float toDepth = 1.0f / glm::max(cascade.depthRange, 1e-4f);
      // As far out as this one's taps look round a point: the filter's, a
      // texel of its own, and the nudge off the surface.
      const float taps = (softness + 3.0f) * 2.0f * cascade.radius /
                         static_cast<float>(glm::max(shadowMapResolution, 1u));
      const auto shownFiner = [&](const glm::vec4& world)
      {
        for (uint32_t finer = 0; finer < c; ++finer)
          if (holdsShadow(cascades.cascades[finer], world, taps))
            return true;

        return false;
      };
      std::size_t sphere = 0;

      for (const Draw& shadow : m_shadowDraws)
      {
        const std::size_t first = sphere;
        sphere += shadow.instanceCount;

        if (shadow.instanceCount == 0 || m_casterSpheres[first].w < 0.0f)
          continue;

        Draw draw = shadow;
        draw.firstInstance = static_cast<uint32_t>(m_instances.size());
        draw.instanceCount = 0;

        for (uint32_t k = 0; k < shadow.instanceCount; ++k)
        {
          const glm::vec4& world = m_casterSpheres[first + k];
          const glm::vec4 center =
              cascade.viewProjection * glm::vec4(glm::vec3(world), 1.0f);
          const float radius = world.w;
          const float across = 1.0f + radius * toClip;
          const float deep = radius * toDepth;

          if (std::abs(center.x) > across || std::abs(center.y) > across ||
              center.z < -deep || center.z > 1.0f + deep || shownFiner(world))
            continue;

          // push_back copes with an element of the vector itself.
          m_instances.push_back(m_instances[shadow.firstInstance + k]);
          ++draw.instanceCount;
        }

        if (draw.instanceCount > 0)
          m_cascadeDraws[c].push_back(draw);
      }
    }
  }

  // Each shadowed light's cube faces.
  m_faces.clear();

  for (const ShadowedLight& shadowed : m_shadowedLights)
  {
    const PointLight& light = m_pointLights[shadowed.light];
    const float reach = glm::max(light.radius, 1e-3f);
    const float near = glm::clamp(light.shadowNear, 0.01f, reach * 0.5f);
    const glm::mat4 projection =
        glm::perspectiveRH_ZO(glm::half_pi<float>(), 1.0f, near, reach);

    for (int face = 0; face < 6; ++face)
      m_faces.push_back({projection * cubeFaceView(face, light.position),
                         glm::vec4(light.position, 1.0f / reach)});
  }

  // The frame's uniforms.
  const SceneLighting& lighting = m_frame.lighting;
  const ShadowSettings& shadows = m_frame.shadows;
  const float resolution =
      static_cast<float>(glm::max(shadowMapResolution, 1u));
  const float sunLength = glm::length(lighting.sun.direction);
  const glm::vec3 toSun = sunLength > 1.0e-4f
                              ? lighting.sun.direction / sunLength
                              : glm::vec3(0.0f, 0.0f, 1.0f);
  m_uniforms = {};
  m_uniforms.viewProjection = m_frame.viewProjection;
  m_uniforms.lightViewProjection = m_frame.lightViewProjection;
  m_uniforms.cameraPosition = glm::vec4(m_frame.cameraPosition, 1.0f);
  m_uniforms.sunDirection = glm::vec4(toSun, lighting.sun.diffuseStrength);
  m_uniforms.sunColor = glm::vec4(lighting.sun.color, lighting.ambient);
  m_uniforms.shadow = glm::vec4(shadows.enabled ? 1.0f : 0.0f,
                                shadows.depthBias,
                                softness / resolution,
                                2.0f * shadows.distance / resolution);
  m_uniforms.sky = glm::vec4(lighting.skyColor, 1.0f);
  m_uniforms.time = glm::vec4(m_frame.time, 0.0f, 0.0f, 0.0f);
  m_uniforms.cameraForward = glm::vec4(m_frame.cameraForward, 0.0f);
  m_uniforms.cameraTarget =
      glm::vec4(m_frame.cameraTarget, glm::max(m_frame.lineOfSight, 0.0f));
  const float windAngle = glm::radians(m_frame.wind.direction);
  m_uniforms.wind = glm::vec4(std::cos(windAngle),
                              std::sin(windAngle),
                              glm::max(m_frame.sway, 0.0f),
                              glm::max(m_frame.wind.gustiness, 0.0f));
  // The air: height fog, and a physical sky's clear air.
  const FogSettings& fog = m_frame.fog;
  m_uniforms.fog =
      glm::vec4(fog.enabled ? glm::max(m_frame.fogDensity, 0.0f) : 0.0f,
                glm::max(fog.heightFalloff, 0.0f),
                fog.baseHeight,
                glm::max(fog.startDistance, 0.0f));
  m_uniforms.fogLight = glm::vec4(glm::clamp(fog.maxOpacity, 0.0f, 1.0f),
                                  glm::clamp(fog.anisotropy, -0.95f, 0.95f),
                                  0.0f,
                                  m_frame.farPlane);
  m_uniforms.air =
      glm::vec4(glm::vec3(0.0f), airGridOn() ? fog.litReach : 0.0f);

  if (const PhysicalSky* physical = m_frame.sky.physical.get())
  {
    constexpr float PER_METRE = 0.001f; // (the sky's are per km)
    const glm::vec3 taken =
        (physical->rayleighScattering() + physical->mieExtinction()) *
        (PER_METRE * glm::max(physical->settings().airScale, 0.0f));
    m_uniforms.air = glm::vec4(taken, m_uniforms.air.w);
  }

  // Ambient occlusion and contact shadows: their map counts where it's
  // within a twentieth of a pixel's depth (else, e.g. grass blades, which it
  // doesn't hold, go without).
  if (screenOcclusionOn())
    m_uniforms.ambientOcclusion =
        glm::vec4(1.0f, 0.05f, contactShadowsOn() ? 1.0f : 0.0f, 0.0f);

  // A visual style's balance of sun and ambient light; and, tone mapped,
  // light may go past white (the curve rolls it off), else it stops there.
  const LightBalance& balance = m_frame.lightBalance;
  m_uniforms.sunBalance = glm::vec4(
      glm::max(balance.sun, glm::vec3(0.0f)), balance.neutral() ? 0.0f : 1.0f);
  m_uniforms.ambientBalance =
      glm::vec4(glm::max(balance.ambient, glm::vec3(0.0f)),
                m_frame.grading.toneMapper == ToneMapper::None ? 1.0f : 64.0f);
  m_uniforms.inverseViewProjection = glm::inverse(m_frame.viewProjection);

  // The cascades: each a tile of the shadow atlas (2 side by side, 3 or 4 in
  // a square), its texel's world size, its depth bias (the scene's, kept the
  // same in world units relative to its size as the one map's), and its
  // filter's spread across the atlas.
  m_uniforms.cascadeInfo = glm::vec4(1.0f, 0.0f, 1.0f, 0.0f);

  if (cascades.count > 1)
  {
    const uint32_t count = glm::min(cascades.count, kMaxShadowCascades);
    const glm::vec2 atlas(shadowAtlasSize(count, shadowMapResolution));
    const glm::vec2 tile = glm::vec2(resolution) / atlas;

    for (uint32_t c = 0; c < count; ++c)
    {
      const SunCascade& cascade = cascades.cascades[c];
      m_uniforms.cascades[c] = cascade.viewProjection;
      m_uniforms.cascadeRects[c] = glm::vec4(
          glm::vec2(static_cast<float>(c % 2), static_cast<float>(c / 2)) *
              tile,
          tile);
      const float texel = 2.0f * cascade.radius / resolution;
      const float bias = shadows.depthBias * 4.0f * cascade.radius /
                         glm::max(cascade.depthRange, 1e-4f);
      m_uniforms.cascadeParams[c] =
          glm::vec4(texel, bias, glm::vec2(softness) / atlas);
    }

    // Blend over the outer tenth of each; the last fades out over the final
    // fifth of the distance it reaches.
    const SunCascade& last = cascades.cascades[count - 1];
    m_uniforms.cascadeInfo =
        glm::vec4(static_cast<float>(count),
                  CASCADE_BLEND,
                  last.splitNear + (last.splitFar - last.splitNear) * 0.8f,
                  last.splitFar);
  }

  // A physical sky: its sun, its diffuse light, its reflections (once the
  // backend has rendered them: skyMode.y), the disk.
  const FrameSky& sky = m_frame.sky;

  if (sky.physical)
  {
    const SkySettings& settings = sky.physical->settings();
    // (Clouds hide the stars.)
    m_uniforms.skyMode = glm::vec4(
        1.0f, 0.0f, 0.0f, settings.nightBrightness * (1.0f - sky.cloudCover));
    // (The sun's light is faded as it rises clear of the horizon; its disk
    // isn't.)
    m_uniforms.skyLight =
        glm::vec4(unitInterval(sky.lampContrast),
                  sky.moonLit ? 1.0f : PhysicalSky::clearOfHorizon(sky.toSun),
                  settings.lampLight,
                  0.0f);
    m_uniforms.sunLight =
        glm::vec4(sky.sunLight,
                  PhysicalSky::kSunRadius * glm::max(settings.sunSize, 0.0f));
    m_uniforms.skyScale = glm::vec4(glm::max(sky.scale, glm::vec3(0.0f)),
                                    settings.sunSize > 0.0f ? 40.0f : 0.0f);

    for (std::size_t i = 0; i < 9; ++i)
      m_uniforms.skyIrradiance[i] =
          glm::vec4(sky.irradiance.coefficients[i], 0.0f);

    // The moon's disk, bigger than the sun's (as it looks), its light the
    // sky's own through the air, behind whatever clouds.
    const float moonRadius =
        2.5f * PhysicalSky::kSunRadius * glm::max(settings.sunSize, 0.0f);
    m_uniforms.moon =
        glm::vec4(sky.toMoon, sky.toMoon.z > -0.02f ? moonRadius : 0.0f);
    m_uniforms.moonSun = glm::vec4(sky.toSun, sky.moonPhase);
    m_uniforms.moonLight =
        glm::vec4(sky.physical->moonLight(sky.toMoon, 1.0f) *
                      (MOON_DISK_GLOW * (1.0f - sky.cloudCover)),
                  sky.moonLit ? 1.0f : 0.0f);
  }
  else
    m_uniforms.skyScale = glm::vec4(1.0f);

  // The rain and the clouds; the wind and how far it's carried them; the
  // global shader parameters; and a physical sky's clouds, where there are
  // any.
  const float rainfall = m_frame.rainfall;
  const float wetness = m_frame.globals[kShaderGlobalWetness].x;
  m_uniforms.rainClouds = glm::vec4(
      rainfall, 0.0f, 0.0f, glm::clamp(lighting.cloudCover, 0.0f, 1.0f));
  m_uniforms.windDrift =
      glm::vec4(windVelocity(m_frame.wind), m_frame.cloudDrift);
  m_uniforms.globals = m_frame.globals;

  if (sky.physical && sky.cloudCover > 0.0f)
  {
    m_uniforms.cloudLight = glm::vec4(sky.cloudLight, sky.cloudDarkness);
    m_uniforms.cloudBase =
        glm::vec4(sky.cloudBase, 1.0f / clearSky(sky.cloudCover));
  }

  // Rain: its overhead map (where the sky is open), the streaks and splashes
  // falling, how they look, and its veil.
  const RainSettings& rain = m_frame.rain;
  m_rainMap = rainMapFor(m_frame.cameraPosition, m_frame.cameraForward);
  m_uniforms.rainView = m_rainMap.viewProjection;
  m_uniforms.rainMap = glm::vec4(
      m_rainMap.center, m_rainMap.halfSize, rainMapOn() ? 1.0f : 0.0f);
  m_uniforms.rainDepth =
      glm::vec4(m_rainMap.top,
                m_rainMap.depthRange,
                static_cast<float>(rainStreaks(rain, rainfall)),
                static_cast<float>(rainSplashes(rain, rainfall)));
  m_uniforms.rainStreaks =
      glm::vec4(glm::max(rain.length, 0.0f),
                glm::max(rain.width, 0.0f) * 0.001f,
                glm::max(rain.brightness, 0.0f),
                rain.enabled ? glm::max(rain.ripples, 0.0f) : 0.0f);
  m_uniforms.rainVeil = glm::vec4(rainVeilDensity(rain, rainfall),
                                  static_cast<float>(viewport.x),
                                  static_cast<float>(viewport.y),
                                  0.0f);
  m_uniforms.rainDrift = glm::vec4(m_frame.rainDrift, m_frame.rainWind);

  // Drips off edges: they're found on the overhead map, so none without it.
  if (rainMapOn())
  {
    const RainDrips drips = rainDrips(rain, rainfall, wetness);
    m_uniforms.rainDrips = glm::vec4(
        static_cast<float>(drips.count), drips.rate, drips.trickle, drips.line);
  }

  // Lightning, under a physical sky.
  const FrameLightning& lightning = m_frame.lightning;

  if (sky.physical && lightning.active)
  {
    m_uniforms.lightningLow =
        glm::vec4(lightning.low,
                  strikeShadowed ? static_cast<float>(strikeShadow) : -1.0f);
    m_uniforms.lightningHigh =
        glm::vec4(lightning.high, lightning.channel ? 1.0f : 0.0f);
    m_uniforms.lightningLight =
        glm::vec4(lightning.channelLight, glm::max(lightning.glowRadius, 1.0f));
    m_uniforms.lightningGlow = glm::vec4(lightning.cloudGlow, 1.0f);
  }
  else
    m_uniforms.lightningLow.w = -1.0f;

  // The lights (nearest the camera's target first, as the render system
  // keeps them), and the clusters each reaches.
  m_grid = ClusterGrid::forViewport(
      glm::vec2(viewport), m_frame.nearPlane, m_frame.farPlane);
  m_uniforms.clusterSize =
      glm::uvec4(m_grid.size, static_cast<uint32_t>(count));
  m_uniforms.clusterDepth =
      glm::vec4(m_grid.nearPlane,
                m_grid.farPlane,
                static_cast<float>(m_grid.size.z) /
                    std::log(m_grid.farPlane / m_grid.nearPlane),
                m_grid.tilePixels);

  const std::span<const PointLight> lights(m_pointLights.data(), count);
  // (A lightning strike's shadow light lights nothing itself: it's kept out
  // of the clusters. It's always the last.)
  const std::size_t clustered =
      strikeShadow >= 0 && static_cast<std::size_t>(strikeShadow) + 1 == count
          ? count - 1
          : count;
  ClusterView view;
  view.viewProjection = m_frame.viewProjection;
  view.viewport = glm::vec2(viewport);
  view.cameraPosition = m_frame.cameraPosition;
  view.forward = m_frame.cameraForward;
  assignLights(m_grid, view, lights.first(clustered), m_clusters);
  assignDecals(m_grid, view, m_decalSpheres, m_clusters);

  const float texel =
      1.0f / static_cast<float>(glm::max(pointShadowResolution, 1u));
  m_gpuLights.resize(count);

  for (std::size_t i = 0; i < count; ++i)
  {
    // A spot: its axis and how its cone fades out (shadow.w, 0 for a point
    // light, 1 / the cosines' span).
    const PointLight& light = lights[i];
    const float fade =
        light.spot()
            ? 1.0f / glm::max(light.spotCosInner - light.spotCosOuter, 1e-4f)
            : 0.0f;
    m_gpuLights[i] = {glm::vec4(light.position, light.radius),
                      glm::vec4(light.color, light.intensity),
                      glm::vec4(-1.0f, texel, light.sourceRadius, fade),
                      glm::vec4(light.spotDirection, light.spotCosOuter)};
  }

  for (std::size_t i = 0; i < m_shadowedLights.size(); ++i)
    m_gpuLights[m_shadowedLights[i].light].shadow.x = static_cast<float>(i);

  // The UI quads as instances, in batches sharing their textures: a glyph
  // texture and an image's (an atlas page), bound side by side. A batch goes
  // on until a quad needs another texture where one's bound; boxes and
  // chevrons read neither, so they never break one.
  m_uiInstances.clear();
  m_uiBatches.clear();

  for (const UiQuad& quad : m_uiQuads)
  {
    const bool glyph = quad.kind == UiQuad::Glyph;
    const bool image = quad.kind == UiQuad::Image || quad.kind == UiQuad::Mask;

    if (m_uiBatches.empty())
      m_uiBatches.push_back(
          {nullptr, nullptr, static_cast<uint32_t>(m_uiInstances.size()), 0});

    if (glyph || image)
    {
      const UiTexture*& bound =
          glyph ? m_uiBatches.back().glyphs : m_uiBatches.back().image;

      if (bound && bound != quad.texture)
      {
        UiBatch next = m_uiBatches.back();
        next.first = static_cast<uint32_t>(m_uiInstances.size());
        next.count = 0;
        (glyph ? next.glyphs : next.image) = quad.texture;
        m_uiBatches.push_back(next);
      }
      else
        bound = quad.texture;
    }

    ++m_uiBatches.back().count;
    m_uiInstances.push_back({quad.rect,
                             quad.uv,
                             quad.color,
                             quad.borderColor,
                             glm::vec4(quad.radius,
                                       quad.softness,
                                       quad.border,
                                       static_cast<float>(quad.kind) +
                                           (quad.nearest ? 8.0f : 0.0f)),
                             quad.clip});
  }

  m_uiQuads.clear();
}

std::optional<FocusUniforms> FramePlan::focusUniforms(glm::ivec2 viewport) const
{
  const DepthOfFieldSettings& settings = m_frame.depthOfField;
  const glm::mat4& projection = m_frame.projection;

  // A parallel projection has no lens to blur through.
  if (!settings.enabled || projection[2][3] == 0.0f)
    return std::nullopt;

  // A thin lens in front of a sensor: its focal length from how
  // much it sees, its opening from its f-number. Focused at s, a point d away
  // spreads over a disc of opening x focal length / (s - focal length) x
  // |d - s| / d on the sensor. (Metres: a world unit is one.)
  const float sensorHeight = glm::max(settings.sensorHeight, 0.1f) * 0.001f;
  const float focalLength = 0.5f * sensorHeight * glm::abs(projection[1][1]);
  const float opening = focalLength / glm::max(settings.fStop, 0.01f);
  const float focus = glm::max(m_frame.focusDistance, 2.0f * focalLength);
  const glm::ivec2 half = glm::max(viewport / 2, glm::ivec2(1));
  const float farRadius = 0.5f * opening * focalLength / (focus - focalLength) /
                          sensorHeight * static_cast<float>(half.y);
  const float tile = static_cast<float>(focusTileSize(viewport));
  // Half the widest disc's width, in half-size texels.
  const float most =
      0.5f * glm::max(settings.maxBlur, 0.0f) * static_cast<float>(half.y);
  return FocusUniforms{
      glm::vec4(
          projection[2][2], projection[3][2], std::ceil(most / tile), 0.0f),
      glm::vec4(focus, farRadius, most, tile),
      glm::vec4(1.0f / glm::vec2(half), FOCUS_LEAST_BLUR, 0.0f)};
}

OcclusionUniforms FramePlan::occlusionUniforms(glm::ivec2 size,
                                               glm::ivec2 blurStep) const
{
  const AmbientOcclusionSettings& settings = m_frame.ambientOcclusion;
  const glm::vec2 texels(glm::max(size.x, 1), glm::max(size.y, 1));
  // A perspective projection's w grows with depth; an orthographic one's
  // doesn't.
  const bool perspective = m_frame.projection[2][3] != 0.0f;
  OcclusionUniforms out{};
  out.inverseViewProjection = glm::inverse(m_frame.viewProjection);
  out.camera = glm::vec4(m_frame.cameraPosition, perspective ? 1.0f : 0.0f);
  out.forward = glm::vec4(m_frame.cameraForward, 0.0f);
  // Half the pass's height spans 1 / projection[1][1] world units at depth 1
  // (orthographic: at any depth).
  out.params = glm::vec4(
      glm::max(settings.radius, 0.01f),
      glm::max(settings.intensity, 0.0f),
      static_cast<float>(glm::clamp(
          settings.samples, kMinOcclusionSamples, kMaxOcclusionSamples)),
      0.5f * texels.y * std::abs(m_frame.projection[1][1]));
  out.size = glm::vec4(texels, 1.0f / texels);
  // Fading out from 60% of the far plane (or 120 m) to 90% of it (180 m), so
  // far-off detail (which depth holds less finely) doesn't speckle.
  const float reach = glm::min(m_frame.farPlane, 200.0f);
  out.blur = glm::vec4(glm::vec2(blurStep), reach * 0.6f, reach * 0.9f);

  // Contact shadows toward the frame's light (the moon's, when it's in the
  // sun's place), gone by half that reach (100 m at most): past it a texel's
  // too coarse for them, and the shadow maps hold what they would.
  out.viewProjection = m_frame.viewProjection;
  out.light = glm::vec4(
      glm::vec3(m_uniforms.sunDirection), settings.enabled ? 1.0f : 0.0f);

  if (contactShadowsOn())
  {
    const ContactShadowSettings& contact = m_frame.contactShadows;
    out.contact = glm::vec4(glm::max(contact.length, 0.01f),
                            glm::max(contact.thickness, 0.01f),
                            glm::clamp(contact.strength, 0.0f, 1.0f),
                            reach * 0.5f);
  }

  return out;
}

bool FramePlan::rainMapOn() const
{
  return m_frame.shadows.enabled &&
         (m_frame.rainfall > 0.0f ||
          m_frame.globals[kShaderGlobalWetness].x > 0.0f ||
          m_frame.globals[kShaderGlobalPuddles].x > 0.0f);
}

SkyUniforms FramePlan::skyUniforms() const
{
  SkyUniforms out{};
  const FrameSky& sky = m_frame.sky;

  if (!sky.physical)
    return out;

  const PhysicalSky& model = *sky.physical;
  out.toSun = glm::vec4(sky.toSun, model.solarIrradiance().x);
  out.rayleigh =
      glm::vec4(model.rayleighScattering(), PhysicalSky::kRayleighHeight);
  out.mie = glm::vec4(model.mieScattering(),
                      model.mieExtinction(),
                      PhysicalSky::kMieHeight,
                      PhysicalSky::kMieG);
  out.ozone = glm::vec4(model.ozoneAbsorption(), 0.0f);
  out.ground = glm::vec4(sky.groundLight, 0.0f);
  out.night =
      glm::vec4(model.nightGlow(glm::vec3(0.0f, 0.0f, 1.0f), sky.night), 0.0f);
  out.planet = glm::vec4(PhysicalSky::kGroundRadius,
                         PhysicalSky::kTopRadius,
                         PhysicalSky::kViewerAltitude,
                         0.0f);
  // The clouds as they are where the camera is (its place in their pattern).
  const glm::vec2 origin =
      glm::vec2(m_frame.cameraPosition) * 0.001f + m_frame.cloudDrift;
  out.clouds = glm::vec4(origin, sky.cloudCover, sky.cloudDarkness);
  out.cloudLight = glm::vec4(sky.cloudLight, PhysicalSky::kCloudAltitude);
  out.cloudBase = glm::vec4(sky.cloudBase, 0.0f);
  const float lightLength = glm::length(m_frame.lighting.sun.direction);
  out.cloudToLight = glm::vec4(
      lightLength > 1e-6f ? m_frame.lighting.sun.direction / lightLength
                          : glm::vec3(0.0f, 0.0f, 1.0f),
      0.0f);
  return out;
}

MaterialUniforms standardMaterialUniforms(const MeshMaterial& material)
{
  return {material.baseColor,
          glm::vec4(material.normalScale,
                    material.metallic,
                    material.roughness,
                    material.alphaCutoff),
          glm::vec4(material.tiling, material.offset),
          glm::uvec4(static_cast<uint32_t>(material.alphaMode),
                     material.unlit ? 1u : 0u,
                     std::bit_cast<uint32_t>(material.fadeNearCamera),
                     0)};
}

FoliageUniforms foliageMaterialUniforms(const MeshMaterial& material)
{
  const FoliageSettings& foliage = material.foliage;
  return {standardMaterialUniforms(material),
          glm::vec4(glm::max(foliage.translucency, 0.0f),
                    foliage.bend,
                    foliage.sway,
                    foliage.flutter)};
}

namespace
{

// Each of a deformation's windows' valid part, the finest first: its corner and
// its size (world).
std::array<glm::vec4, GroundMarks::LEVELS>
windowsOf(const TerrainDeformation& deformation)
{
  std::array<glm::vec4, GroundMarks::LEVELS> windows;

  for (std::size_t level = 0; level < windows.size(); ++level)
  {
    const float texel =
        deformation.texel * static_cast<float>(GroundMarks::SCALES[level]);
    windows[level] =
        glm::vec4(glm::vec2(deformation.windows[level]) * texel,
                  glm::vec2(texel * static_cast<float>(deformation.size)));
  }

  return windows;
}

} // namespace

void grassDeformation(GrassUniforms& draw,
                      const TerrainDeformation& deformation)
{
  draw.deform = glm::vec4(1.0f,
                          deformation.texel,
                          static_cast<float>(deformation.size),
                          deformation.patchShown);
  draw.deformWindows = windowsOf(deformation);
  draw.deformPatch = glm::vec4(deformation.patchCenter,
                               deformation.patchHalf,
                               glm::max(deformation.patchBand, 1e-3f));
}

TerrainUniforms terrainMaterialUniforms(const TerrainMaterial& terrain,
                                        const TerrainPuddles* puddles,
                                        const TerrainDeformation* deformation,
                                        bool patch)
{
  TerrainUniforms out{};
  const float sharpness = glm::clamp(terrain.triplanarSharpness, 0.0f, 1.0f);
  const std::size_t count =
      glm::min(terrain.layers.size(), std::size_t{kMaxTerrainLayers});

  for (std::size_t i = 0; i < kMaxTerrainLayers; ++i)
  {
    const TerrainLayer& layer = terrainLayer(terrain, i);
    out.layers[i] = glm::vec4(glm::max(layer.tint, glm::vec3(0.0f)),
                              1.0f / glm::max(layer.tileSize, 0.01f));
    out.detail[i] = glm::vec4(glm::clamp(layer.roughness, 0.0f, 1.0f),
                              layer.normalScale,
                              glm::clamp(layer.meadow, 0.0f, 1.0f),
                              // Its side projections' blend: the normal's
                              // weights raised to this (0: from above only).
                              layer.triplanar ? 1.0f + 3.0f * sharpness : 0.0f);
  }

  out.params = glm::vec4(static_cast<float>(std::max<std::size_t>(count, 1)),
                         glm::clamp(terrain.blendSharpness, 0.0f, 1.0f),
                         terrain.antiTiling ? 1.0f : 0.0f,
                         glm::clamp(terrain.variation, 0.0f, 1.0f));

  for (std::size_t i = 0; i < kMaxTerrainLayers; ++i)
  {
    const TerrainLayer& layer = terrainLayer(terrain, i);
    out.puddleLayers[i / 4][static_cast<int>(i % 4)] =
        glm::clamp(layer.puddles, 0.0f, 1.0f);
  }

  const bool mapped =
      terrain.puddles && puddles && !puddles->empty() && puddles->texel > 0.0f;

  if (mapped)
    out.puddleMap = glm::vec4(puddles->origin, 1.0f / puddles->extent());

  out.puddleParams = glm::vec4(mapped ? 1.0f : 0.0f, kPuddleDepthRange, 0, 0);

  if (terrain.deformable && deformation && !deformation->empty())
  {
    out.deformMap = glm::vec4(patch ? 2.0f : 1.0f,
                              deformation->texel,
                              deformation->patchShown,
                              glm::min(deformation->deepest, 0.0f));
    out.deformWindows = windowsOf(*deformation);
    out.deformPatch = glm::vec4(deformation->patchCenter,
                                deformation->patchHalf,
                                glm::max(deformation->patchBand, 1e-3f));
    out.deformGround = glm::vec4(deformation->groundOrigin,
                                 glm::max(deformation->groundTexel, 1e-3f),
                                 0.0f);
  }

  return out;
}

std::vector<glm::vec4> graphMaterialParameters(const MeshMaterial& material)
{
  const std::size_t count =
      material.shader ? material.shader->parameterCount() : 0;
  std::vector<glm::vec4> parameters(
      std::max<std::size_t>(count, 1), glm::vec4(0.0f));
  std::copy_n(material.shaderParameters.begin(),
              glm::min(material.shaderParameters.size(), parameters.size()),
              parameters.begin());
  return parameters;
}

MeshMaterial brokenMaterial()
{
  MeshMaterial broken;
  broken.baseColor = {1.0f, 0.0f, 1.0f, 1.0f};
  return broken;
}

glm::mat4 cubeFaceView(int face, const glm::vec3& light)
{
  // Rows: view x, y and z (looking down -z) from the offset from the light.
  // A face's texel (s, t) looks along its axis with s across it and t down it
  // as the spec's face table has them, so drawing it with this view puts each
  // direction's surface where sampling in that direction reads.
  static const glm::vec3 kRows[6][3] = {
      {{0, 0, -1}, {0, 1, 0}, {-1, 0, 0}}, // +X: s = -z, t = -y
      {{0, 0, 1}, {0, 1, 0}, {1, 0, 0}},   // -X: s = +z, t = -y
      {{1, 0, 0}, {0, 0, -1}, {0, -1, 0}}, // +Y: s = +x, t = +z
      {{1, 0, 0}, {0, 0, 1}, {0, 1, 0}},   // -Y: s = +x, t = -z
      {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}},  // +Z: s = +x, t = -y
      {{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}},  // -Z: s = -x, t = -y
  };
  glm::mat4 view(1.0f);

  for (int row = 0; row < 3; ++row)
  {
    for (int column = 0; column < 3; ++column)
      view[column][row] = kRows[face][row][column];

    view[3][row] = -glm::dot(kRows[face][row], light);
  }

  return view;
}

float grassKeptShare(const GrassGrowUniforms& uniforms, float distance)
{
  const glm::vec4& thinning = uniforms.thinning;
  const float full = glm::min(
      std::pow(thinning.x / glm::max(distance, 1e-3f), thinning.y), 1.0f);
  const float far = uniforms.camera.w;
  const float t = glm::clamp(
      (distance - thinning.z) / glm::max(far - thinning.z, 1e-3f), 0.0f, 1.0f);
  return full * (1.0f - t * t * (3.0f - 2.0f * t));
}

bool grassLegacyThinning()
{
  static const bool legacy = std::getenv("SFS_GRASS_LEGACY_THINNING");
  return legacy;
}

float grassShadowReach(const GrassBatch& batch, const FrameParams& frame)
{
  if (!batch.castsShadows || !frame.shadows.enabled)
    return 0.0f;

  const float reach =
      frame.cascades.count > 1
          ? glm::min(frame.cascades
                         .cascades[glm::min(frame.cascades.count,
                                            kGrassShadowCascades) -
                                   1]
                         .splitFar,
                     kGrassShadowMostReach)
          : kGrassShadowOneMapReach;
  return glm::clamp(reach, 0.0f, glm::max(batch.drawDistance, 0.0f));
}

void grassFarGround(GrassUniforms& uniforms, const TerrainMaterial* terrain)
{
  uniforms.far.x = uniforms.far.y = 0.0f;
  uniforms.farMeadow = glm::vec4(0.0f);

  if (!terrain || terrain->layers.empty())
    return;

  const auto meadow = [&](std::size_t layer)
  {
    // (A channel with no layer of its own: the first's, as the terrain
    // draws it.)
    return glm::clamp(
        terrain->layers[layer < terrain->layers.size() ? layer : 0].meadow,
        0.0f,
        1.0f);
  };
  uniforms.far.x = meadow(0);
  uniforms.far.y = 1.0f;

  for (int channel = 0; channel < 4; ++channel)
    uniforms.farMeadow[channel] = meadow(std::size_t(channel) + 1);
}

void grassVigourUniforms(const GrassVigourSettings& settings,
                         glm::vec4 rect,
                         glm::vec4& vigour,
                         glm::vec4& vigourRect,
                         glm::vec4& vigourDetail)
{
  if (!settings.on)
  {
    vigour = glm::vec4(0.0f, 1.0f, 1.0f, 1.0f);
    vigourRect = glm::vec4(0.0f);
    vigourDetail = glm::vec4(0.0f, 8.0f, 0.0f, 0.5f);
    return;
  }

  vigour = glm::vec4(settings.scale,
                     settings.bias,
                     glm::clamp(settings.lengthLeast, 0.0f, 1.0f),
                     glm::clamp(settings.densityLeast, 0.0f, 1.0f));
  vigourRect = rect;
  vigourDetail = glm::vec4(settings.detail,
                           glm::max(settings.detailSize, 1e-3f),
                           settings.drivesData0 ? 1.0f : 0.0f,
                           settings.outside);
}

std::optional<GrassPlan> planGrass(const GrassBatch& batch,
                                   const GrassFieldState& field,
                                   const FrameParams& frame)
{
  const GrassShape& shape = batch.shape;

  if (!(shape.density > 0.0f) || !(shape.height > 0.0f))
    return std::nullopt;

  const glm::mat4& model = batch.model;
  const glm::vec3 acrossX(model[0]), acrossY(model[1]);
  // World area per square unit of its own XY, and the least a unit across it
  // is in the world.
  const float area = glm::max(glm::length(glm::cross(acrossX, acrossY)), 1e-8f);
  const float least =
      glm::max(glm::min(glm::length(acrossX), glm::length(acrossY)), 1e-6f);
  const float density = glm::min(shape.density, 20000.0f);
  // What's grown is a tuft, if its blades are on them: as many fewer.
  const float perTuft =
      static_cast<float>(glm::clamp(shape.bladesPerTuft, 1, 8));
  const float grownDensity = density / perTuft;
  const float cell = 1.0f / std::sqrt(grownDensity * area);
  const float distance = glm::max(batch.drawDistance, 1.0f);
  const glm::mat4 normalMatrix(glm::transpose(glm::inverse(glm::mat3(model))));
  const glm::vec4 maps =
      field.mapsGrid.empty()
          ? glm::vec4(0.0f)
          : glm::vec4(field.mapsGrid.min,
                      1.0f / (field.mapsGrid.max - field.mapsGrid.min));

  const float shadowReach = grassShadowReach(batch, frame);

  GrassPlan plan;
  // How it's drawn (its ground, even with no blades in reach), and its
  // blades' shadows.
  plan.draw = {
      field.trampleBounds,
      glm::vec4(glm::clamp(batch.stiffness, 0.0f, 1.0f),
                distance,
                perTuft,
                shape.height),
      maps,
      glm::vec4(glm::clamp(batch.selfShadow, 0.0f, 1.0f),
                shadowReach,
                GRASS_SHADOW_WIDTH,
                0.0f),
      model,
      normalMatrix,
      glm::inverse(model),
      glm::vec4(
          std::max({GRASS_VERTEX_SUN_FROM,
                    distance * GRASS_FINE_DETAIL,
                    shadowReach}),
          GRASS_VERTEX_SUN_BAND,
          shadowReach > 0.0f ? density * shape.width * GRASS_BLADE_SHADE : 0.0f,
          glm::clamp(shape.heightShading, 0.0f, 1.0f))};
  // Short grass's turf under it (meshGrass.wgsl; for a before and after,
  // SFS_GRASS_NO_TURF=1: none).
  static const bool noTurf = std::getenv("SFS_GRASS_NO_TURF") != nullptr;
  plan.draw.far.w = noTurf ? 0.0f : 1.0f;
  grassVigourUniforms(batch.vigour,
                      field.vigourRect,
                      plan.draw.vigour,
                      plan.draw.vigourRect,
                      plan.draw.vigourDetail);

  GrassGrowUniforms& uniforms = plan.grow;
  uniforms.model = model;
  uniforms.normalMatrix = normalMatrix;
  uniforms.planes = Frustum::fromViewProjection(frame.viewProjection).planes();
  const glm::vec3 grassCamera = frame.cameraPosition + frame.grassCameraOffset;
  uniforms.camera = glm::vec4(grassCamera, distance);
  uniforms.viewProjection = frame.viewProjection;
  uniforms.eye = glm::vec4(frame.cameraPosition, 1.0f);
  // How far a blade's shadow falls from it, for its height (none: the sun
  // so low they'd fall too far to tell, see meshGrassGrow.wgsl's
  // hiddenTile()).
  const float sunLength = glm::length(frame.lighting.sun.direction);
  const float sunUp =
      sunLength > 1e-4f ? frame.lighting.sun.direction.z / sunLength : 0.0f;
  uniforms.forward =
      glm::vec4(frame.cameraForward,
                sunUp > kGrassLowestCulledSun
                    ? std::sqrt(glm::max(1.0f - sunUp * sunUp, 0.0f)) / sunUp
                    : -1.0f);
  const GrassGrid& ground = field.groundGrid;
  uniforms.ground = glm::vec4(ground.min, ground.texelSize());
  uniforms.groundSize = glm::ivec4(ground.size, 0, 0);
  uniforms.maps = maps;
  uniforms.vigour = plan.draw.vigour;
  uniforms.vigourRect = plan.draw.vigourRect;
  uniforms.vigourDetail = plan.draw.vigourDetail;
  uniforms.shape =
      glm::vec4(shape.height, shape.heightVariation, shape.width, cell);
  uniforms.detail = glm::vec4(distance * GRASS_FINE_DETAIL,
                              distance * GRASS_MID_DETAIL,
                              shadowReach,
                              0.0f);

  uniforms.patches = glm::vec4(glm::clamp(shape.heightPatches, 0.0f, 1.0f),
                               glm::max(shape.heightPatchSize, 0.01f),
                               0.0f,
                               0.0f);

  if (perTuft > 1.0f)
  {
    // Its blades and a step's room at each side.
    const float half = (perTuft * 0.5f + 1.0f) * GRASS_TUFT_STEP;
    uniforms.tufts =
        glm::vec4(perTuft, half, half * shape.width * GRASS_MOST_WIDER, 0.0f);
  }

  const bool legacy = grassLegacyThinning();
  uniforms.thinning = glm::vec4(glm::min(GRASS_FULL_CELLS / std::sqrt(density),
                                         GRASS_MOST_FULL * distance),
                                GRASS_THINNING,
                                GRASS_FADE_FROM * distance,
                                legacy ? 0.0f : 1.0f);
  // The ground takes over as the blades thin.
  plan.draw.far.z = uniforms.thinning.x;

  // Each lattice's cells within its reach of the camera, on the ground (from
  // its own origin: see meshGrassGrow.wgsl).
  // Only those in the view's bearings (seen from above), when it says.
  const glm::mat4 toOwn = glm::inverse(model);
  const glm::vec2 camera(toOwn * glm::vec4(grassCamera, 1.0f));
  const glm::vec2 eye(toOwn * glm::vec4(frame.cameraPosition, 1.0f));
  const std::optional<glm::vec2> bearings = viewBearings(frame, toOwn);
  glm::ivec2 most(0);

  for (int k = 0; k < 4; ++k)
  {
    // As far as any of its blades are kept: a lattice's blades rank below
    // a quarter of the next finer's (see meshGrassGrow.wgsl), and the
    // coarsest's all the way down.
    const float lowest = std::pow(0.25f, static_cast<float>(k + 1));
    float reach = distance;

    if (legacy)
      reach = distance * GRASS_REACH[k];
    else if (k < 3)
      reach = glm::min(
          uniforms.thinning.x *
              std::pow((1.0f + GRASS_GROW_IN) / lowest, 1.0f / GRASS_THINNING),
          distance);

    uniforms.reach[k] = reach;
    const float size = cell * static_cast<float>(1 << k);
    const float own = reach / least;
    glm::vec2 low = camera - own, high = camera + own;

    if (bearings)
    {
      // The box round the sector from the eye, out to the reach (from the
      // camera grass grows from: the eye's, but when checking), with room
      // for a cell and a blade's lean.
      const float out = own + glm::length(camera - eye);
      glm::vec2 near = eye, far = eye;
      const auto take = [&](float bearing)
      {
        const glm::vec2 at =
            eye + out * glm::vec2(std::cos(bearing), std::sin(bearing));
        near = glm::min(near, at);
        far = glm::max(far, at);
      };
      take(bearings->x);
      take(bearings->y);

      for (int quarter = -4; quarter <= 4; ++quarter)
      {
        const float bearing = quarter * glm::half_pi<float>();

        if (bearing > bearings->x && bearing < bearings->y)
          take(bearing);
      }

      const float room = size * 2.0f + 1.5f / least;
      low = glm::max(low, near - room);
      high = glm::min(high, far + room);
    }

    low = glm::max(low, ground.min);
    high = glm::min(high, ground.max);
    glm::ivec2 first(glm::floor(low / size));
    glm::ivec2 count =
        glm::max(glm::ivec2(glm::ceil(high / size)) - first, glm::ivec2(0));

    // Too many: those nearest the camera.
    for (int axis = 0; axis < 2; ++axis)
      if (count[axis] > GRASS_MOST_CELLS)
      {
        first[axis] = static_cast<int>(std::floor(camera[axis] / size)) -
                      GRASS_MOST_CELLS / 2;
        count[axis] = GRASS_MOST_CELLS;
      }

    uniforms.lattices[k] = glm::ivec4(first, count);
    most = glm::max(most, count);
  }

  plan.capacity = field.capacity;
  plan.shadowCapacity = field.shadowCapacity;

  if (most.x <= 0 || most.y <= 0)
    return plan;

  // Room for each list: about how many blades grow within its distances (all
  // round), but no more than the whole field has.
  const auto within = [&](float radius)
  {
    double count = 0.0;

    if (legacy)
      for (int k = 0; k < 4; ++k)
      {
        const double reach = glm::min(radius, uniforms.reach[k]);
        count += grownDensity * (k < 3 ? 0.75 : 1.0) / double(1 << (2 * k)) *
                 glm::pi<double>() * reach * reach;
      }
    else
    {
      // Those kept in each ring (with those growing in).
      constexpr int RINGS = 128;
      const double step = glm::min(radius, distance) / RINGS;

      for (int ring = 0; ring < RINGS; ++ring)
      {
        const double middle = (ring + 0.5) * step;
        const double kept =
            glm::min(grassKeptShare(uniforms, static_cast<float>(middle)) *
                         (1.0 + GRASS_GROW_IN),
                     1.0);
        count += grownDensity * kept * 2.0 * glm::pi<double>() * middle * step;
      }
    }

    return count;
  };
  const double whole = double(field.groundArea) * area * grownDensity;
  const std::array<double, 4> bands = {0.0,
                                       within(uniforms.detail.x),
                                       within(uniforms.detail.y),
                                       within(distance)};
  std::array<double, 3> needed{};
  double total = 0.0;

  for (int list = 0; list < 3; ++list)
  {
    needed[list] =
        glm::min(bands[list + 1] - bands[list], whole) * 1.15 + 256.0;
    total += needed[list];
  }

  const double fit = glm::min(1.0, GRASS_MOST_BLADES / total);
  bool grow = false;

  for (int list = 0; list < 3; ++list)
  {
    needed[list] *= fit;
    grow = grow || needed[list] > field.capacity[list];
  }

  // The shadow casters: those within its reach, whichever list they're in.
  const double casting =
      shadowReach > 0.0f
          ? glm::min(within(shadowReach), whole) * fit * 1.15 + 256.0
          : 0.0;

  if (grow)
    // Room to spare, so it isn't made again as the camera moves a little; a
    // multiple of 8 blades a list, for the lists' bindings' offsets.
    for (int list = 0; list < 3; ++list)
    {
      const double room =
          glm::max(needed[list] * 1.25, double(field.capacity[list]));
      plan.capacity[list] = static_cast<uint32_t>(
          (static_cast<uint64_t>(glm::min(room, GRASS_MOST_BLADES)) + 7) / 8 *
          8);
    }

  // Theirs likewise (a multiple of 64, as it's cheap).
  if (casting > field.shadowCapacity)
    plan.shadowCapacity = static_cast<uint32_t>(
        (static_cast<uint64_t>(glm::min(casting * 1.25, GRASS_MOST_BLADES)) +
         63) /
        64 * 64);

  uniforms.capacity = glm::uvec4(plan.capacity[0],
                                 plan.capacity[1],
                                 plan.capacity[2],
                                 plan.shadowCapacity);
  plan.workgroups = glm::uvec3(static_cast<uint32_t>(most.x + 7) / 8,
                               static_cast<uint32_t>(most.y + 7) / 8,
                               4);
  plan.grows = true;
  return plan;
}

} // namespace sfs
