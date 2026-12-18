#include "engine/runtime/navigation/distanceField.h"

#include "engine/core/util/threadSpares.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace sfs::nav
{

namespace
{

/** Squared cells standing for no solid cell along a row or column. */
constexpr float FAR = 1.0e12f;
/** Metres given a cell when no cell is solid. */
constexpr float NONE = 1.0e6f;

/**
 * Squared distances along one row: the lower envelope of the parabolas rooted
 * at its cells, each as high as that cell's squared distance down its column.
 * @param f each cell's squared distance down its column, FAR for none
 * @param d filled with each cell's squared distance to the nearest solid cell
 * @param n cells along the row
 * @param v scratch: the envelope's parabolas, by the cell each is rooted at
 * @param z scratch: where each of them takes over from the one before
 * @param site if given, filled with each cell's nearest cell along the row
 */
void alongRow(const float* f,
              float* d,
              int n,
              std::vector<int>& v,
              std::vector<double>& z,
              int* site)
{
  v.assign(static_cast<std::size_t>(n), 0);
  z.assign(static_cast<std::size_t>(n) + 1, 0.0);
  const auto F = [&](int q) { return static_cast<double>(f[q]); };
  int k = 0;
  v[0] = 0;
  z[0] = -1e30;
  z[1] = 1e30;

  for (int q = 1; q < n; ++q)
  {
    double s;

    for (;;)
    {
      const int p = v[static_cast<std::size_t>(k)];
      s = ((F(q) + double(q) * q) - (F(p) + double(p) * p)) / (2.0 * (q - p));

      if (s <= z[static_cast<std::size_t>(k)] && k > 0)
        --k;
      else
        break;
    }

    if (s <= z[0] && k == 0)
    {
      v[0] = q;
      z[0] = -1e30;
      z[1] = 1e30;
      continue;
    }

    ++k;
    v[static_cast<std::size_t>(k)] = q;
    z[static_cast<std::size_t>(k)] = s;
    z[static_cast<std::size_t>(k) + 1] = 1e30;
  }

  k = 0;

  for (int q = 0; q < n; ++q)
  {
    while (z[static_cast<std::size_t>(k) + 1] < q)
      ++k;

    const int p = v[static_cast<std::size_t>(k)];
    d[q] = static_cast<float>(
        std::min(double(FAR), double(q - p) * (q - p) + F(p)));

    if (site)
      site[q] = p;
  }
}

/**
 * Squared distances down each column to its nearest solid cell, FAR where
 * the column has none: a sweep down takes the solid cell above each cell, a
 * sweep up the one below where that's nearer. Of two as near, the one above
 * is kept, as the lower envelope keeps the parabola rooted first.
 * @param solid whether each cell is solid, row by row
 * @param w cells across
 * @param h cells down
 * @param f filled with the squared distances, row by row
 * @param rows if given, filled with each cell's nearest solid row in its
 *   column, -1 where the column has none
 */
void downColumns(const std::vector<uint8_t>& solid,
                 int w,
                 int h,
                 std::vector<float>& f,
                 std::vector<int>* rows)
{
  const auto squared = [](int cells)
  { return static_cast<float>(double(cells) * cells); };
  thread_local std::vector<int> solidAt;
  solidAt.assign(static_cast<std::size_t>(w), -1);

  for (int y = 0; y < h; ++y)
  {
    const std::size_t row = static_cast<std::size_t>(y) * w;

    for (int x = 0; x < w; ++x)
    {
      if (solid[row + x])
        solidAt[static_cast<std::size_t>(x)] = y;

      const int above = solidAt[static_cast<std::size_t>(x)];
      f[row + x] = above < 0 ? FAR : squared(y - above);

      if (rows)
        (*rows)[row + x] = above;
    }
  }

  std::fill(solidAt.begin(), solidAt.end(), -1);

  for (int y = h - 1; y >= 0; --y)
  {
    const std::size_t row = static_cast<std::size_t>(y) * w;

    for (int x = 0; x < w; ++x)
    {
      if (solid[row + x])
        solidAt[static_cast<std::size_t>(x)] = y;

      const int below = solidAt[static_cast<std::size_t>(x)];

      if (below < 0 || squared(below - y) >= f[row + x])
        continue;

      f[row + x] = squared(below - y);

      if (rows)
        (*rows)[row + x] = below;
    }
  }

  trimKept(solidAt);
}

} // namespace

void distanceField(const std::vector<uint8_t>& solid,
                   int w,
                   int h,
                   float cell,
                   std::vector<float>& out,
                   std::vector<int32_t>* nearest)
{
  const std::size_t n =
      static_cast<std::size_t>(w) * static_cast<std::size_t>(h);
  std::vector<float>& f = out;
  f.resize(n);
  // With `nearest`, the feature transform beside the distances: each cell's
  // nearest solid row in its column, then its nearest column along its row.
  thread_local std::vector<int> rows;
  rows.resize(nearest ? n : 0);
  downColumns(solid, w, h, f, nearest ? &rows : nullptr);

  thread_local std::vector<float> along;
  thread_local std::vector<int> v;
  thread_local std::vector<int> sites;
  thread_local std::vector<double> z;
  along.resize(static_cast<std::size_t>(w));
  sites.resize(nearest ? static_cast<std::size_t>(w) : 0);

  if (nearest)
    nearest->assign(n, -1);

  for (int y = 0; y < h; ++y)
  {
    float* row = &f[static_cast<std::size_t>(y) * w];
    std::copy(row, row + w, along.begin());
    alongRow(along.data(), row, w, v, z, nearest ? sites.data() : nullptr);

    if (!nearest)
      continue;

    for (int x = 0; x < w; ++x)
    {
      const std::size_t i = static_cast<std::size_t>(y) * w + x;
      const int column = sites[static_cast<std::size_t>(x)];

      if (row[x] < FAR)
        (*nearest)[i] =
            rows[static_cast<std::size_t>(y) * w + column] * w + column;
    }
  }

  for (std::size_t i = 0; i < n; ++i)
    f[i] = f[i] >= FAR ? NONE : std::sqrt(f[i]) * cell;

  trimKept(rows);
  trimKept(along);
  trimKept(v);
  trimKept(sites);
  trimKept(z);
}

} // namespace sfs::nav
