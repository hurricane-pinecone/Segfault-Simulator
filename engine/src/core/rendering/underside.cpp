#include "engine/core/rendering/underside.h"

#include "engine/core/util/profiling.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/ext/vector_int3.hpp>
#include <glm/glm/ext/vector_uint3.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/matrix.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

constexpr float NONE = std::numeric_limits<float>::quiet_NaN();
// An underside's samples across a texel (each way).
constexpr int SAMPLES = 4;
// Triangles in a group of an UndersideMesh, about.
constexpr float GROUP_TRIANGLES = 48.0f;
// A triangle at most this many samples across has each looked at: finding
// where its rows start and end (rowRun()) costs more.
constexpr int NARROW = 8;
// How far outside a triangle's edge (its weight there) a sample still counts.
constexpr float EDGE_SLACK = -1e-4f;

// What finding an underside works in, kept between calls (one for each
// thread) so it doesn't allocate each time.
struct UndersideScratch
{
  std::vector<float> columns; // a triangle's columns' parts of its weights
  std::vector<glm::vec3> low; // the triangles reaching below, three corners
  std::vector<glm::vec3> placed;
  std::vector<float> samples;
};

// None yet: higher than anything (so each is just the lower of the two).
constexpr float NOTHING = std::numeric_limits<float>::infinity();

// A grid of samples, `half` apart (a quarter texel), `size` of them from
// `origin` (a sample's index): what lowestOf() lays its triangles on.
struct SampleGrid
{
  float* samples = nullptr;
  glm::ivec2 origin{0};
  glm::ivec2 size{0};
  float half = 0.0f;
};

// A triangle's edges as layTriangle() weighs samples by them (barycentric):
// an edge's weight at a sample is (across.x * (sample.y - corner.y) -
// across.y * (sample.x - corner.x)) / area.
struct Edges
{
  glm::vec2 across[3];
  glm::vec2 corner[3];
  // 1 / the triangle's area.
  float inverse = 0.0f;
  // Where along a row each edge's weight is the slack (-1e-4), to look only
  // between: w(x) = (r - across.y * (cx - corner.x)) / area, cx = (x + 0.5) *
  // half, is it at x = (r + 1e-4 * area) / (across.y * half) + corner.x /
  // half - 0.5, more before it if across.y / area > 0 (else after).
  float perRow[3];
  float offset[3];
  bool before[3];
};

UndersideScratch& undersideScratch()
{
  thread_local UndersideScratch scratch;
  return scratch;
}

// floor() to an int without the library call (a value well inside an int's
// range).
int floorToInt(float value)
{
  const int i = static_cast<int>(value);
  return static_cast<float>(i) > value ? i - 1 : i;
}

// ceil() to an int without the library call.
int ceilToInt(float value)
{
  const int i = static_cast<int>(value);
  return static_cast<float>(i) < value ? i + 1 : i;
}

// The edges of a triangle (placed, its corners `p`, its signed area `area`)
// over a grid of samples `half` apart.
Edges edgesOf(const glm::vec3* p, float area, float half)
{
  Edges edges;
  edges.inverse = 1.0f / area;
  edges.across[0] = glm::vec2(p[2]) - glm::vec2(p[1]);
  edges.across[1] = glm::vec2(p[0]) - glm::vec2(p[2]);
  edges.across[2] = glm::vec2(p[1]) - glm::vec2(p[0]);
  edges.corner[0] = glm::vec2(p[1]);
  edges.corner[1] = glm::vec2(p[2]);
  edges.corner[2] = glm::vec2(p[0]);

  for (int e = 0; e < 3; ++e)
  {
    const glm::vec2 across = edges.across[e];
    edges.perRow[e] =
        std::abs(across.y) > 1e-12f ? 1.0f / (across.y * half) : 0.0f;
    edges.offset[e] = edges.corner[e].x / half - 0.5f;
    edges.before[e] = across.y * edges.inverse > 0.0f;
  }

  return edges;
}

// Each corner of a triangle (placed, `p`) below `below` laid on the grid: its
// sample lowered to its height (so thin parts, a blade's edge seen from
// below, still show).
void layCorners(const glm::vec3* p, float below, const SampleGrid& grid)
{
  const float half = grid.half;

  for (int k = 0; k < 3; ++k)
  {
    if (p[k].z >= below)
      continue;

    const glm::ivec2 at =
        glm::ivec2(floorToInt(p[k].x / half), floorToInt(p[k].y / half)) -
        grid.origin;

    if (at.x < 0 || at.y < 0 || at.x >= grid.size.x || at.y >= grid.size.y)
      continue;

    float& bottom = grid.samples[std::size_t(at.y) * grid.size.x + at.x];
    bottom = glm::min(bottom, p[k].z);
  }
}

// The samples of a row inside a triangle, a run (each edge's weight only
// shrinks or only grows along a row): from `from` to `to` at most, each
// edge's part of its weight in the row `rows` and in each column `column`,
// `slack` 1e-4 of its area. Its first and last (none when x > y).
glm::ivec2 rowRun(const Edges& edges,
                  const float (&rows)[3],
                  const float* const (&column)[3],
                  int from,
                  int to,
                  float slack)
{
  // A sample further either way than where its weight is the slack, for
  // rounding.
  for (int e = 0; e < 3 && from <= to; ++e)
  {
    if (edges.perRow[e] == 0.0f)
    {
      if (rows[e] * edges.inverse < EDGE_SLACK)
        to = from - 1;

      continue;
    }

    const int at =
        floorToInt((rows[e] + slack) * edges.perRow[e] + edges.offset[e]);

    if (edges.before[e])
      to = glm::min(to, at + 1);
    else
      from = glm::max(from, at - 1);
  }

  // Its ends found edge by edge, so only those between are looked at.
  for (int e = 0; e < 3 && from <= to; ++e)
  {
    const float* c = column[e];

    if (edges.before[e])
      while (to >= from && (rows[e] - c[to]) * edges.inverse < EDGE_SLACK)
        --to;
    else
      while (from <= to && (rows[e] - c[from]) * edges.inverse < EDGE_SLACK)
        ++from;
  }

  return {from, to};
}

// layTriangle() for a triangle at most NARROW samples across: every sample of
// the rectangle `first` to `last` looked at.
void layNarrow(const glm::vec3* p,
               float area,
               glm::ivec2 first,
               glm::ivec2 last,
               const SampleGrid& grid)
{
  const float inverse = 1.0f / area;
  const glm::vec2 corner[3] = {
      glm::vec2(p[1]), glm::vec2(p[2]), glm::vec2(p[0])};
  const glm::vec2 across[3] = {
      corner[1] - corner[0], corner[2] - corner[1], corner[0] - corner[2]};
  const int width = last.x - first.x + 1;
  float column[3][NARROW];

  for (int x = 0; x < width; ++x)
  {
    const float cx = (static_cast<float>(first.x + x) + 0.5f) * grid.half;

    for (int e = 0; e < 3; ++e)
      column[e][x] = across[e].y * (cx - corner[e].x);
  }

  for (int y = first.y; y <= last.y; ++y)
  {
    const float cy = (static_cast<float>(y) + 0.5f) * grid.half;
    const float rows[3] = {across[0].x * (cy - corner[0].y),
                           across[1].x * (cy - corner[1].y),
                           across[2].x * (cy - corner[2].y)};
    float* row = grid.samples + std::size_t(y - grid.origin.y) * grid.size.x +
                 (first.x - grid.origin.x);

    for (int x = 0; x < width; ++x)
    {
      const float w0 = (rows[0] - column[0][x]) * inverse;
      const float w1 = (rows[1] - column[1][x]) * inverse;
      const float w2 = (rows[2] - column[2][x]) * inverse;

      if (w0 >= EDGE_SLACK && w1 >= EDGE_SLACK && w2 >= EDGE_SLACK)
        row[x] = glm::min(row[x], w0 * p[0].z + w1 * p[1].z + w2 * p[2].z);
    }
  }
}

// One triangle (placed, its corners `p`) laid on the grid: each sample it's
// over lowered to its height there, and each corner below `below` lowered to
// its own.
void layTriangle(const glm::vec3* p,
                 float below,
                 const SampleGrid& grid,
                 std::vector<float>& columns)
{
  layCorners(p, below, grid);
  const float half = grid.half;
  const float area = (p[1].x - p[0].x) * (p[2].y - p[0].y) -
                     (p[1].y - p[0].y) * (p[2].x - p[0].x);

  if (std::abs(area) < 1e-10f)
    return;

  const glm::vec2 a =
      glm::min(glm::vec2(p[0]), glm::min(glm::vec2(p[1]), glm::vec2(p[2])));
  const glm::vec2 b =
      glm::max(glm::vec2(p[0]), glm::max(glm::vec2(p[1]), glm::vec2(p[2])));
  const glm::ivec2 first = glm::max(
      glm::ivec2(floorToInt(a.x / half - 0.5f), floorToInt(a.y / half - 0.5f)),
      grid.origin);
  const glm::ivec2 last = glm::min(
      glm::ivec2(ceilToInt(b.x / half - 0.5f), ceilToInt(b.y / half - 0.5f)),
      grid.origin + grid.size - 1);

  if (last.x < first.x || last.y < first.y)
    return;

  if (last.x - first.x < NARROW)
  {
    layNarrow(p, area, first, last, grid);
    return;
  }

  const Edges edges = edgesOf(p, area, half);

  // Each column's part of each edge's weight, (across.y * (cx - corner.x)),
  // the same in every row.
  const int width = last.x - first.x + 1;
  columns.resize(std::size_t(width) * 3);
  const float* const column[3] = {columns.data() - first.x,
                                  columns.data() + width - first.x,
                                  columns.data() + 2 * width - first.x};

  for (int x = first.x; x <= last.x; ++x)
  {
    const float cx = (static_cast<float>(x) + 0.5f) * half;

    for (int e = 0; e < 3; ++e)
      columns[std::size_t(e) * width + x - first.x] =
          edges.across[e].y * (cx - edges.corner[e].x);
  }

  const float slack = 1e-4f * area;

  for (int y = first.y; y <= last.y; ++y)
  {
    const float cy = (static_cast<float>(y) + 0.5f) * half;
    const float rows[3] = {edges.across[0].x * (cy - edges.corner[0].y),
                           edges.across[1].x * (cy - edges.corner[1].y),
                           edges.across[2].x * (cy - edges.corner[2].y)};
    float* row = grid.samples + std::size_t(y - grid.origin.y) * grid.size.x -
                 grid.origin.x;
    const glm::ivec2 run = rowRun(edges, rows, column, first.x, last.x, slack);

    for (int x = run.x; x <= run.y; ++x)
    {
      const float w0 = (rows[0] - column[0][x]) * edges.inverse;
      const float w1 = (rows[1] - column[1][x]) * edges.inverse;
      const float w2 = (rows[2] - column[2][x]) * edges.inverse;
      row[x] = glm::min(row[x], w0 * p[0].z + w1 * p[1].z + w2 * p[2].z);
    }
  }
}

// Each texel's bottom (its samples' average, where it has any) and coverage
// (the share of its samples there are), from the grid lowestOf() laid.
void averageSamples(const SampleGrid& grid, Underside& out)
{
  out.bottom.assign(std::size_t(out.size.x) * out.size.y, NONE);
  out.coverage.assign(out.bottom.size(), 0.0f);

  for (int y = 0; y < out.size.y; ++y)
    for (int x = 0; x < out.size.x; ++x)
    {
      float sum = 0.0f;
      int covered = 0;

      for (int dy = 0; dy < SAMPLES; ++dy)
      {
        const float* block = grid.samples +
                             std::size_t(SAMPLES * y + dy) * grid.size.x +
                             SAMPLES * x;

        for (int dx = 0; dx < SAMPLES; ++dx)
        {
          if (block[dx] == NOTHING)
            continue;

          sum += block[dx];
          ++covered;
        }
      }

      if (covered == 0)
        continue;

      const std::size_t i = std::size_t(y) * out.size.x + x;
      out.bottom[i] = sum / static_cast<float>(covered);
      out.coverage[i] =
          static_cast<float>(covered) / static_cast<float>(SAMPLES * SAMPLES);
    }
}

// The underside of the triangles in scratch.low (placed; three corners each,
// each reaching below `below`), into `out`.
void lowestOf(float below,
              float texel,
              UndersideScratch& scratch,
              Underside& out)
{
  out.from = glm::ivec2(0);
  out.size = glm::ivec2(0);
  out.bottom.clear();
  out.coverage.clear();

  if (scratch.low.empty())
    return;

  // The texels they're over.
  glm::vec2 from(std::numeric_limits<float>::max());
  glm::vec2 to(std::numeric_limits<float>::lowest());

  for (const glm::vec3& corner : scratch.low)
  {
    from = glm::min(from, glm::vec2(corner));
    to = glm::max(to, glm::vec2(corner));
  }

  out.from = glm::ivec2(glm::floor(from / texel));
  out.size = glm::ivec2(glm::floor(to / texel)) - out.from + 1;
  // Laid at four times the resolution (sixteen samples a texel), then each
  // texel's averaged.
  SampleGrid grid;
  grid.half = texel / static_cast<float>(SAMPLES);
  grid.size = out.size * SAMPLES;
  grid.origin = out.from * SAMPLES;
  scratch.samples.assign(std::size_t(grid.size.x) * grid.size.y, NOTHING);
  grid.samples = scratch.samples.data();
  SFS_PROFILE_COUNT("deformation/underside triangles", scratch.low.size() / 3);

  for (std::size_t t = 0; t + 2 < scratch.low.size(); t += 3)
    layTriangle(&scratch.low[t], below, grid, scratch.columns);

  averageSamples(grid, out);
}

// The triangles' corners (`triangles` index `indices`), vertices in the
// same place made one (a mesh splits them at hard edges).
std::vector<glm::uvec3> weldedCorners(std::span<const glm::vec3> positions,
                                      std::span<const uint32_t> indices,
                                      std::span<const uint32_t> triangles)
{
  std::unordered_map<uint64_t, uint32_t> welded;
  const auto weld = [&](uint32_t vertex)
  {
    const glm::vec3& p = positions[vertex];
    uint32_t bits[3];
    std::memcpy(bits, &p, sizeof(bits));
    const uint64_t key = (uint64_t(bits[0]) * 0x9E3779B97F4A7C15ull) ^
                         (uint64_t(bits[1]) * 0xC2B2AE3D27D4EB4Full) ^ bits[2];
    return welded.emplace(key, static_cast<uint32_t>(welded.size()))
        .first->second;
  };
  std::vector<glm::uvec3> corners(triangles.size());

  for (std::size_t t = 0; t < triangles.size(); ++t)
    corners[t] = {weld(indices[triangles[t]]),
                  weld(indices[triangles[t] + 1]),
                  weld(indices[triangles[t] + 2])};

  return corners;
}

// Which way each triangle faces outwards, where it's part of a closed solid
// (each edge shared with one other triangle, the other way round): 1
// anticlockwise seen from outside, -1 clockwise, 0 not on one. Seen from
// below, such a solid's lowest point over anywhere is on a triangle facing
// down, so those facing up needn't be looked at.
std::vector<int8_t> outwardsOf(std::span<const glm::vec3> positions,
                               std::span<const uint32_t> indices,
                               std::span<const uint32_t> triangles)
{
  const std::vector<glm::uvec3> corners =
      weldedCorners(positions, indices, triangles);

  // Each edge, each way round: how many triangles have it, and one of them.
  struct Edge
  {
    int count = 0;
    uint32_t triangle = 0;
  };
  std::unordered_map<uint64_t, Edge> edges;
  const auto edgeKey = [](uint32_t a, uint32_t b)
  { return (uint64_t(a) << 32) | b; };

  for (uint32_t t = 0; t < corners.size(); ++t)
    for (int k = 0; k < 3; ++k)
    {
      Edge& edge = edges[edgeKey(corners[t][k], corners[t][(k + 1) % 3])];
      ++edge.count;
      edge.triangle = t;
    }

  // The solids: triangles joined through their edges (not where they only
  // touch at a corner). A solid's closed if each of its edges is had once
  // each way round.
  std::vector<uint32_t> joined(corners.size());

  for (uint32_t t = 0; t < joined.size(); ++t)
    joined[t] = t;

  const auto rootOf = [&](uint32_t t)
  {
    while (joined[t] != t)
      t = joined[t] = joined[joined[t]];

    return t;
  };
  std::vector<uint8_t> open(corners.size(), 0);

  for (uint32_t t = 0; t < corners.size(); ++t)
    for (int k = 0; k < 3; ++k)
    {
      const uint32_t a = corners[t][k], b = corners[t][(k + 1) % 3];
      const auto back = edges.find(edgeKey(b, a));

      if (edges[edgeKey(a, b)].count != 1 || back == edges.end() ||
          back->second.count != 1)
        open[t] = 1;

      if (back != edges.end())
        joined[rootOf(t)] = rootOf(back->second.triangle);
    }

  std::vector<uint8_t> solidOpen(corners.size(), 0);
  std::vector<float> volume(corners.size(), 0.0f); // signed, x6

  for (uint32_t t = 0; t < corners.size(); ++t)
  {
    const uint32_t solid = rootOf(t);
    solidOpen[solid] |= open[t];
    const glm::vec3& a = positions[indices[triangles[t]]];
    const glm::vec3& b = positions[indices[triangles[t] + 1]];
    const glm::vec3& d = positions[indices[triangles[t] + 2]];
    volume[solid] += glm::dot(a, glm::cross(b, d));
  }

  std::vector<int8_t> outwards(triangles.size(), 0);

  for (uint32_t t = 0; t < corners.size(); ++t)
  {
    const uint32_t solid = rootOf(t);

    if (!solidOpen[solid] && volume[solid] != 0.0f)
      outwards[t] = volume[solid] > 0.0f ? 1 : -1;
  }

  return outwards;
}

// The triangles (their places in `triangles`) by the cell of a grid over
// `low` to `high` their middles are in, cells holding a few dozen each: each
// cell's a group. Sorted by cell, as (its cell, the triangle).
std::vector<std::pair<int, uint32_t>>
byCell(std::span<const glm::vec3> positions,
       std::span<const uint32_t> indices,
       std::span<const uint32_t> triangles,
       glm::vec3 low,
       glm::vec3 high)
{
  const glm::vec3 extent = glm::max(high - low, glm::vec3(1e-4f));
  const float groups =
      glm::max(1.0f, static_cast<float>(triangles.size()) / GROUP_TRIANGLES);
  const float cell =
      glm::max(std::cbrt(extent.x * extent.y * extent.z / groups),
               std::max({extent.x, extent.y, extent.z}) / 64.0f);
  const glm::ivec3 grid =
      glm::max(glm::ivec3(glm::ceil(extent / cell)), glm::ivec3(1));
  std::vector<std::pair<int, uint32_t>> sorted;
  sorted.reserve(triangles.size());

  for (uint32_t n = 0; n < triangles.size(); ++n)
  {
    const uint32_t t = triangles[n];
    const glm::vec3 middle =
        (positions[indices[t]] + positions[indices[t + 1]] +
         positions[indices[t + 2]]) /
        3.0f;
    const glm::ivec3 at =
        glm::clamp(glm::ivec3((middle - low) / cell), glm::ivec3(0), grid - 1);
    sorted.push_back({(at.z * grid.y + at.y) * grid.x + at.x, n});
  }

  std::sort(sorted.begin(), sorted.end());

  return sorted;
}

} // namespace

UndersideMesh::UndersideMesh(std::span<const glm::vec3> positions,
                             std::span<const uint32_t> indices)
{
  // Its triangles bucketed by where their middles are, each bucket a group
  // with its own copy of the vertices it uses.
  std::vector<uint32_t> triangles;
  glm::vec3 low(std::numeric_limits<float>::max());
  glm::vec3 high(std::numeric_limits<float>::lowest());

  for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
  {
    if (indices[t] >= positions.size() || indices[t + 1] >= positions.size() ||
        indices[t + 2] >= positions.size())
      continue;

    triangles.push_back(static_cast<uint32_t>(t));

    for (int k = 0; k < 3; ++k)
    {
      low = glm::min(low, positions[indices[t + k]]);
      high = glm::max(high, positions[indices[t + k]]);
    }
  }

  if (triangles.empty())
    return;

  const std::vector<int8_t> outwards =
      outwardsOf(positions, indices, triangles);
  const std::vector<std::pair<int, uint32_t>> sorted =
      byCell(positions, indices, triangles, low, high);
  std::unordered_map<uint32_t, uint32_t> local; // a mesh vertex's in a group

  for (std::size_t s = 0; s < sorted.size();)
  {
    Group group;
    group.firstVertex = static_cast<uint32_t>(m_vertices.size());
    group.firstIndex = static_cast<uint32_t>(m_indices.size());
    local.clear();

    for (const int cellAt = sorted[s].first;
         s < sorted.size() && sorted[s].first == cellAt;
         ++s)
    {
      m_outwards.push_back(outwards[sorted[s].second]);

      for (int k = 0; k < 3; ++k)
      {
        const uint32_t vertex = indices[triangles[sorted[s].second] + k];
        const auto [it, added] = local.emplace(
            vertex,
            static_cast<uint32_t>(m_vertices.size()) - group.firstVertex);

        if (added)
          m_vertices.push_back(positions[vertex]);

        m_indices.push_back(it->second);
      }
    }

    group.vertices =
        static_cast<uint32_t>(m_vertices.size()) - group.firstVertex;
    group.indices = static_cast<uint32_t>(m_indices.size()) - group.firstIndex;
    glm::vec3 a = m_vertices[group.firstVertex];
    glm::vec3 b = a;

    for (uint32_t v = 0; v < group.vertices; ++v)
    {
      a = glm::min(a, m_vertices[group.firstVertex + v]);
      b = glm::max(b, m_vertices[group.firstVertex + v]);
    }

    group.center = (a + b) * 0.5f;

    for (uint32_t v = 0; v < group.vertices; ++v)
      group.radius = glm::max(
          group.radius,
          glm::distance(group.center, m_vertices[group.firstVertex + v]));

    m_groups.push_back(group);
  }
}

Underside underside(std::span<const glm::vec3> positions,
                    std::span<const uint32_t> indices,
                    const glm::mat4& model,
                    float below,
                    float texel)
{
  Underside out;
  underside(positions, indices, model, below, texel, out);
  return out;
}

void underside(std::span<const glm::vec3> positions,
               std::span<const uint32_t> indices,
               const glm::mat4& model,
               float below,
               float texel,
               Underside& out)
{
  UndersideScratch& scratch = undersideScratch();
  scratch.low.clear();

  if (positions.empty() || texel <= 0.0f)
  {
    lowestOf(below, texel, scratch, out);
    return;
  }

  scratch.placed.resize(positions.size());

  for (std::size_t i = 0; i < positions.size(); ++i)
    scratch.placed[i] = glm::vec3(model * glm::vec4(positions[i], 1.0f));

  const std::vector<glm::vec3>& world = scratch.placed;

  // The triangles reaching below.
  for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
  {
    const uint32_t a = indices[t], b = indices[t + 1], c = indices[t + 2];

    if (a >= world.size() || b >= world.size() || c >= world.size())
      continue;

    if (std::min({world[a].z, world[b].z, world[c].z}) >= below)
      continue;

    scratch.low.insert(scratch.low.end(), {world[a], world[b], world[c]});
  }

  lowestOf(below, texel, scratch, out);
}

Underside underside(const UndersideMesh& mesh,
                    const glm::mat4& model,
                    float below,
                    float texel)
{
  Underside out;
  underside(mesh, model, below, texel, out);
  return out;
}

void underside(const UndersideMesh& mesh,
               const glm::mat4& model,
               float below,
               float texel,
               Underside& out)
{
  UndersideScratch& scratch = undersideScratch();
  scratch.low.clear();

  if (mesh.empty() || texel <= 0.0f)
  {
    lowestOf(below, texel, scratch, out);
    return;
  }

  // How high a group's lowest point could be below its middle, placed: its
  // radius by how far the placement stretches anything up or down.
  const float stretch =
      glm::length(glm::vec3(model[0][2], model[1][2], model[2][2]));
  // Placed mirrored, its triangles go round the other way.
  const float turn = glm::determinant(glm::mat3(model)) < 0.0f ? -1.0f : 1.0f;

  for (const UndersideMesh::Group& group : mesh.m_groups)
  {
    const float middle = model[0][2] * group.center.x +
                         model[1][2] * group.center.y +
                         model[2][2] * group.center.z + model[3][2];

    if (middle - group.radius * stretch >= below + 1e-4f)
      continue; // all of it above

    scratch.placed.resize(group.vertices);

    for (uint32_t v = 0; v < group.vertices; ++v)
      scratch.placed[v] = glm::vec3(
          model * glm::vec4(mesh.m_vertices[group.firstVertex + v], 1.0f));

    const glm::vec3* placed = scratch.placed.data();
    const uint32_t* corner = mesh.m_indices.data() + group.firstIndex;

    for (uint32_t i = 0; i + 2 < group.indices; i += 3)
    {
      const glm::vec3& a = placed[corner[i]];
      const glm::vec3& b = placed[corner[i + 1]];
      const glm::vec3& c = placed[corner[i + 2]];

      if (std::min({a.z, b.z, c.z}) >= below)
        continue;

      // Facing up (clearly: not a wall), on a solid: one facing down is
      // under it.
      if (const int8_t outwards = mesh.m_outwards[(group.firstIndex + i) / 3])
      {
        const glm::vec3 normal = glm::cross(b - a, c - a);

        if (normal.z * static_cast<float>(outwards) * turn >
            0.05f * glm::length(normal))
          continue;
      }

      scratch.low.insert(scratch.low.end(), {a, b, c});
    }
  }

  lowestOf(below, texel, scratch, out);
}

float lowestPoint(const UndersideMesh& mesh, const glm::mat4& model)
{
  const float stretch =
      glm::length(glm::vec3(model[0][2], model[1][2], model[2][2]));
  float lowest = std::numeric_limits<float>::infinity();

  for (const UndersideMesh::Group& group : mesh.m_groups)
  {
    const float middle = model[0][2] * group.center.x +
                         model[1][2] * group.center.y +
                         model[2][2] * group.center.z + model[3][2];

    if (middle - group.radius * stretch >= lowest)
      continue; // none of it lower

    for (uint32_t v = 0; v < group.vertices; ++v)
    {
      const glm::vec3& p = mesh.m_vertices[group.firstVertex + v];
      lowest = glm::min(lowest,
                        model[0][2] * p.x + model[1][2] * p.y +
                            model[2][2] * p.z + model[3][2]);
    }
  }

  return lowest;
}

Underside merged(const Underside& a, const Underside& b)
{
  if (a.empty())
    return b;

  if (b.empty())
    return a;

  Underside out;
  out.from = glm::min(a.from, b.from);
  out.size = glm::max(a.from + a.size, b.from + b.size) - out.from;
  out.bottom.assign(std::size_t(out.size.x) * out.size.y, NONE);
  out.coverage.assign(out.bottom.size(), 0.0f);

  for (const Underside* part : {&a, &b})
    for (int y = 0; y < part->size.y; ++y)
      for (int x = 0; x < part->size.x; ++x)
      {
        const std::size_t from = std::size_t(y) * part->size.x + x;
        const float z = part->bottom[from];

        if (std::isnan(z))
          continue;

        const glm::ivec2 at = part->from + glm::ivec2(x, y) - out.from;
        const std::size_t to = std::size_t(at.y) * out.size.x + at.x;

        if (std::isnan(out.bottom[to]) || z < out.bottom[to])
          out.bottom[to] = z;

        if (from < part->coverage.size())
          out.coverage[to] = glm::max(out.coverage[to], part->coverage[from]);
      }

  return out;
}

} // namespace sfs
