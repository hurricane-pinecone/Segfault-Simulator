#include "engine/core/rendering/lightClusters.h"

#include "engine/core/rendering/lighting.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_uint2.hpp>
#include <glm/glm/ext/vector_uint4.hpp>
#include <glm/glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace sfs
{

namespace
{
constexpr uint32_t SLICES = 24;
}

ClusterGrid
ClusterGrid::forViewport(glm::vec2 viewport, float nearPlane, float farPlane)
{
  // About 16 tiles across the shorter side, 16 to 64 pixels each: small
  // views (a preview, a small window) still split their lights up.
  ClusterGrid grid;
  grid.tilePixels = std::clamp(
      std::floor(std::min(viewport.x, viewport.y) / 16.0f), 16.0f, 64.0f);
  grid.size.x = std::max(
      1u, static_cast<uint32_t>(std::ceil(viewport.x / grid.tilePixels)));
  grid.size.y = std::max(
      1u, static_cast<uint32_t>(std::ceil(viewport.y / grid.tilePixels)));
  grid.size.z = SLICES;
  grid.nearPlane = std::max(nearPlane, 1e-3f);
  grid.farPlane = std::max(farPlane, grid.nearPlane * 1.01f);
  return grid;
}

uint32_t ClusterGrid::sliceOf(float depth) const
{
  // log(depth / near) / log(far / near) of the way through the slices.
  const float scale =
      static_cast<float>(size.z) / std::log(farPlane / nearPlane);
  const float slice =
      std::floor(std::log(std::max(depth, nearPlane) / nearPlane) * scale);
  return static_cast<uint32_t>(
      std::clamp(slice, 0.0f, static_cast<float>(size.z - 1)));
}

glm::uvec2 ClusterGrid::tileOf(glm::vec2 pixel) const
{
  const glm::vec2 tile = glm::floor(pixel / tilePixels);
  return {static_cast<uint32_t>(
              std::clamp(tile.x, 0.0f, static_cast<float>(size.x - 1))),
          static_cast<uint32_t>(
              std::clamp(tile.y, 0.0f, static_cast<float>(size.y - 1)))};
}

namespace
{

// Lists `count` spheres (sphereOf(i): xyz the middle, w the radius) in the
// clusters each might reach, appending their lists to out.indices and their
// ranges in each range's x and y (lights) or z and w (decals).
template <typename SphereOf>
void bin(const ClusterGrid& grid,
         const ClusterView& view,
         std::size_t count,
         SphereOf&& sphereOf,
         ClusterLights& out,
         uint32_t maxPerCluster,
         bool decals)
{
  out.tileScratch.resize(count);
  out.sliceScratch.resize(count);

  for (std::size_t i = 0; i < count; ++i)
  {
    out.sliceScratch[i] = {1u, 0u}; // in none until placed
    const glm::vec4 bounds = sphereOf(i);
    const glm::vec3 position(bounds);
    const float radius = bounds.w;
    const float depth = glm::dot(position - view.cameraPosition, view.forward);

    if (depth + radius < grid.nearPlane || depth - radius > grid.farPlane)
      continue;

    // On screen: the bounds of its box's corners; all of it if any corner is
    // behind the camera (its projection wraps).
    glm::vec2 low(0.0f), high(view.viewport);
    bool behind = false;
    glm::vec2 cornerLow(1e30f), cornerHigh(-1e30f);

    for (int corner = 0; corner < 8 && !behind; ++corner)
    {
      const glm::vec3 offset((corner & 1) ? radius : -radius,
                             (corner & 2) ? radius : -radius,
                             (corner & 4) ? radius : -radius);
      const glm::vec4 clip =
          view.viewProjection * glm::vec4(position + offset, 1.0f);

      if (clip.w <= 1e-4f)
      {
        behind = true;
        break;
      }

      const glm::vec2 ndc = glm::vec2(clip) / clip.w;
      const glm::vec2 pixel((ndc.x * 0.5f + 0.5f) * view.viewport.x,
                            (0.5f - ndc.y * 0.5f) * view.viewport.y);
      cornerLow = glm::min(cornerLow, pixel);
      cornerHigh = glm::max(cornerHigh, pixel);
    }

    if (!behind)
    {
      if (cornerHigh.x < 0.0f || cornerHigh.y < 0.0f ||
          cornerLow.x > view.viewport.x || cornerLow.y > view.viewport.y)
        continue; // off screen

      low = cornerLow;
      high = cornerHigh;
    }

    out.tileScratch[i] = glm::uvec4(grid.tileOf(low), grid.tileOf(high));
    out.sliceScratch[i] = {
        grid.sliceOf(depth - radius), grid.sliceOf(depth + radius)};
  }

  const auto forEachCluster = [&](std::size_t i, auto&& visit)
  {
    const glm::uvec4 tiles = out.tileScratch[i];
    const glm::uvec2 slices = out.sliceScratch[i];

    for (uint32_t slice = slices.x; slice <= slices.y; ++slice)
      for (uint32_t y = tiles.y; y <= tiles.w; ++y)
        for (uint32_t x = tiles.x; x <= tiles.z; ++x)
          visit(grid.index({x, y}, slice));
  };
  const auto first = [decals](glm::uvec4& range) -> uint32_t&
  { return decals ? range.z : range.x; };
  const auto listed = [decals](glm::uvec4& range) -> uint32_t&
  { return decals ? range.w : range.y; };

  // Count each cluster's, then lay the lists out one after another.
  for (std::size_t i = 0; i < count; ++i)
    forEachCluster(i, [&](uint32_t cluster) { ++listed(out.ranges[cluster]); });

  uint32_t offset = static_cast<uint32_t>(out.indices.size());
  uint32_t& overfull = decals ? out.decalsOverfull : out.overfull;
  out.roomScratch.resize(out.ranges.size());

  for (std::size_t c = 0; c < out.ranges.size(); ++c)
  {
    glm::uvec4& range = out.ranges[c];

    if (listed(range) > maxPerCluster)
    {
      listed(range) = maxPerCluster;
      ++overfull;
    }

    first(range) = offset;
    offset += listed(range);
    out.roomScratch[c] = listed(range);
    listed(range) = 0; // refilled below
  }

  out.indices.resize(offset, 0);

  for (std::size_t i = 0; i < count; ++i)
    forEachCluster(i,
                   [&](uint32_t cluster)
                   {
                     glm::uvec4& range = out.ranges[cluster];

                     if (listed(range) < out.roomScratch[cluster])
                       out.indices[first(range) + listed(range)++] =
                           static_cast<uint32_t>(i);
                   });
}

} // namespace

void assignDecals(const ClusterGrid& grid,
                  const ClusterView& view,
                  std::span<const glm::vec4> spheres,
                  ClusterLights& out,
                  uint32_t maxPerCluster)
{
  if (out.ranges.size() != grid.count())
  {
    out.ranges.assign(grid.count(), glm::uvec4(0));
    out.indices.clear();
    out.overfull = 0;
  }

  out.decalsOverfull = 0;
  bin(
      grid,
      view,
      spheres.size(),
      [&](std::size_t i) { return spheres[i]; },
      out,
      maxPerCluster,
      true);
}

void assignLights(const ClusterGrid& grid,
                  const ClusterView& view,
                  std::span<const PointLight> lights,
                  ClusterLights& out,
                  uint32_t maxPerCluster)
{
  out.ranges.assign(grid.count(), glm::uvec4(0));
  out.indices.clear();
  out.overfull = 0;
  out.decalsOverfull = 0;
  // Each light's bounding sphere (a spot's, round its cone).
  bin(
      grid,
      view,
      lights.size(),
      [&](std::size_t i) { return lightBounds(lights[i]); },
      out,
      maxPerCluster,
      false);
}

} // namespace sfs
