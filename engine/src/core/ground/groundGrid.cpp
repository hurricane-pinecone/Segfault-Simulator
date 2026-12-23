#include "engine/core/ground/groundGrid.h"

#include "engine/core/ground/groundLaws.h"
#include "engine/core/ground/groundMaterial.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/geometric.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace sfs
{

namespace
{

// Metres in one go past which something was moved there, not driven.
constexpr float JUMP = 5.0f;
// Places along and across a patch that it's looked at.
constexpr int ALONG = 5;
constexpr int ACROSS = 3;

glm::vec2 leftOf(glm::vec2 forward) { return {-forward.y, forward.x}; }

// A cell's material; null when the ground lists none there.
const GroundMaterial*
materialOf(std::span<const GroundMaterial* const> materials, uint8_t index)
{
  return index < materials.size() ? materials[index] : nullptr;
}

} // namespace

std::optional<glm::ivec2> GroundGrid::cellAt(glm::vec2 point) const
{
  const glm::ivec2 cell(glm::floor((point - m_origin) / m_cell));

  if (cell.x < 0 || cell.y < 0 || cell.x >= m_size.x || cell.y >= m_size.y)
    return std::nullopt;

  return cell;
}

void GroundGrid::make(glm::vec2 origin, float cell, glm::ivec2 size)
{
  m_origin = origin;
  m_cell = glm::max(cell, 0.01f);
  m_size = glm::max(size, glm::ivec2(0));
  m_tiles = (m_size + TILE - 1) / TILE;
  const std::size_t cells =
      static_cast<std::size_t>(m_size.x) * static_cast<std::size_t>(m_size.y);
  m_density.assign(cells, GroundState().density);
  m_material.assign(cells, 0);
  m_rut.assign(cells, 0.0f);
  m_wetness.assign(cells, 0.0f);
  m_revisions.assign(
      static_cast<std::size_t>(m_tiles.x) * static_cast<std::size_t>(m_tiles.y),
      1);
}

void GroundGrid::press(std::span<const GroundMaterial* const> materials,
                       const GroundPatch& patch,
                       float pressure)
{
  // One smaller than a cell presses the cell it's in, by its share of it.
  const float share = patch.length * patch.width / (m_cell * m_cell);

  if (share < 1.0f)
  {
    if (const std::optional<glm::ivec2> cell = cellAt(patch.centre))
      pressCell(materials, indexOf(*cell), pressure, share);

    return;
  }

  bool pressed = false;
  forEachIn({.centre = patch.centre,
             .along = patch.forward,
             .half = 0.5f * glm::vec2(patch.length, patch.width)},
            [&](std::size_t index)
            {
              pressCell(materials, index, pressure);
              pressed = true;
            });

  if (pressed)
    return;

  if (const std::optional<glm::ivec2> cell = cellAt(patch.centre))
    pressCell(materials, indexOf(*cell), pressure);
}

std::optional<GroundPatch>
GroundGrid::roll(std::span<const GroundMaterial* const> materials,
                 GroundTrack& track,
                 const GroundPatch& patch,
                 float pressure)
{
  const glm::vec2 way = track.from ? patch.centre - *track.from : glm::vec2(0);
  const float moved = glm::length(way);

  if (!track.from || moved > JUMP)
  {
    track.from = patch.centre;
    return std::nullopt;
  }

  // Half a cell at a time, so slow and fast press the same strips.
  if (empty() || moved < 0.5f * m_cell)
    return std::nullopt;

  // How far the patch reaches along the way it goes, and across it.
  const glm::vec2 along = way / moved;
  const float facing = std::abs(glm::dot(along, patch.forward));
  const float sideways = std::abs(glm::dot(along, leftOf(patch.forward)));
  const float behind = 0.5f * (facing * patch.length + sideways * patch.width);
  const float across = 0.5f * (facing * patch.width + sideways * patch.length);

  bool pressed = false;
  // The ground its back edge has passed. At least a cell wide, so a narrow
  // tyre's track has no gaps.
  const glm::vec2 centre = 0.5f * (*track.from + patch.centre) - along * behind;
  forEachIn({.centre = centre,
             .along = along,
             .half = {0.5f * moved, glm::max(across, 0.5f * m_cell)}},
            [&](std::size_t index)
            {
              pressCell(materials, index, pressure);
              pressed = true;
            });
  track.from = patch.centre;

  if (!pressed)
    return std::nullopt;

  return GroundPatch{.centre = centre,
                     .forward = along,
                     .length = moved,
                     .width = 2.0f * across};
}

GroundContact
GroundGrid::under(std::span<const GroundMaterial* const> materials,
                  const GroundPatch& patch,
                  float pressure) const
{
  GroundContact contact;
  const glm::vec2 along =
      patch.forward * (patch.length / static_cast<float>(ALONG));
  const glm::vec2 across =
      leftOf(patch.forward) * (patch.width / static_cast<float>(ACROSS));
  const GroundMaterial* lastMaterial = nullptr;
  float softest = 0.0f;
  float least = 0.0f;
  float most = 0.0f;
  int found = 0;

  for (int x = 0; x < ALONG; ++x)
    for (int y = 0; y < ACROSS; ++y)
    {
      const std::optional<glm::ivec2> cell =
          cellAt(patch.centre + along * static_cast<float>(x - ALONG / 2) +
                 across * static_cast<float>(y - ACROSS / 2));

      if (!cell)
        continue;

      const std::size_t index = indexOf(*cell);
      const GroundMaterial* material = materialOf(materials, m_material[index]);

      if (!material)
        continue;

      if (material != lastMaterial)
      {
        lastMaterial = material;
        softest = ground::softestSink(*material, pressure);
      }

      const GroundState state = stateAt(index);
      contact.mud += ground::mud(*material, state);
      contact.rest += ground::restDepth(*material, state, softest);
      contact.rut += state.rut;
      contact.softness += ground::softness(*material, state);
      contact.wetness += state.wetness;
      least = found == 0 ? state.rut : glm::min(least, state.rut);
      most = found == 0 ? state.rut : glm::max(most, state.rut);
      ++found;
    }

  if (found == 0)
    return {};

  const float share = 1.0f / static_cast<float>(found);
  contact.mud *= share;
  contact.rest *= share;
  contact.rut *= share;
  contact.softness *= share;
  contact.wetness *= share;
  contact.roughness = most - least;
  return contact;
}

template <typename Fn>
void GroundGrid::forEachIn(const Strip& strip, Fn&& fn) const
{
  const glm::vec2 left = leftOf(strip.along);
  const glm::vec2 reach =
      glm::abs(strip.along) * strip.half.x + glm::abs(left) * strip.half.y;
  const glm::ivec2 low = glm::max(
      glm::ivec2(glm::floor((strip.centre - reach - m_origin) / m_cell)),
      glm::ivec2(0));
  const glm::ivec2 high = glm::min(
      glm::ivec2(glm::floor((strip.centre + reach - m_origin) / m_cell)),
      m_size - 1);

  for (int y = low.y; y <= high.y; ++y)
    for (int x = low.x; x <= high.x; ++x)
    {
      const glm::vec2 to = centreOf({x, y}) - strip.centre;
      const float along = glm::dot(to, strip.along);
      const float across = glm::dot(to, left);

      // Its far end and one side belong to the strip beyond.
      if (along >= -strip.half.x && along < strip.half.x &&
          across >= -strip.half.y && across < strip.half.y)
        fn(indexOf({x, y}));
    }
}

void GroundGrid::pressCell(std::span<const GroundMaterial* const> materials,
                           std::size_t index,
                           float pressure,
                           float share)
{
  const GroundMaterial* material = materialOf(materials, m_material[index]);

  if (!material)
    return;

  const GroundState state = stateAt(index);
  const float softest = ground::softestSink(*material, pressure);
  setRut(
      index,
      glm::mix(state.rut, ground::restDepth(*material, state, softest), share));
  setDensity(
      index,
      glm::mix(
          state.density, ground::packed(*material, state, softest), share));
}

} // namespace sfs
