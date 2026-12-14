#pragma once

#include <glm/glm/ext/vector_float3.hpp>

#include <array>

namespace sfs
{

/** One key of a Curve: its value at a time. */
struct [[sfs::reflect]] CurveStop
{
  /** When, over the life it's for: 0 at its start, 1 at its end. */
  [[sfs::range(0, 1)]] float t = 0.0f;
  /** Its value then. */
  float value = 0.0f;
};

/** One key of a Gradient: its colour at a time. */
struct [[sfs::reflect]] GradientStop
{
  /** When, over the life it's for: 0 at its start, 1 at its end. */
  [[sfs::range(0, 1)]] float t = 0.0f;
  /** Its colour then, linear RGB. */
  [[sfs::color]] glm::vec3 color{1.0f, 1.0f, 1.0f};
};

/**
 * A small keyframed curve over a normalised time t in [0, 1]: plain data of
 * fixed capacity, MaxStops keys, so it's read where it lies with no
 * allocation. The first `count` stops count, sorted by t; sampling holds the
 * first and last stops' values outside them.
 */
struct [[sfs::reflect]] Curve
{
  Curve& add(float t, float value)
  {
    if (count < MaxStops)
      stops[count++] = {t, value};

    return *this;
  }

  static Curve constant(float v)
  {
    Curve c;
    c.stops[0] = {0.0f, v};
    c.count = 1;
    return c;
  }

  static Curve linear(float start, float end)
  {
    Curve c;
    c.stops[0] = {0.0f, start};
    c.stops[1] = {1.0f, end};
    c.count = 2;
    return c;
  }

  float sample(float t) const
  {
    if (count <= 0)
      return 0.0f;

    if (count == 1 || t <= stops[0].t)
      return stops[0].value;

    if (t >= stops[count - 1].t)
      return stops[count - 1].value;

    for (int i = 1; i < count; ++i)
    {
      if (t <= stops[i].t)
      {
        const float span = stops[i].t - stops[i - 1].t;
        const float f = span > 1e-6f ? (t - stops[i - 1].t) / span : 0.0f;
        return stops[i - 1].value + (stops[i].value - stops[i - 1].value) * f;
      }
    }

    return stops[count - 1].value;
  }

  static constexpr int MaxStops = 8;
  /** Its keys: the first `count`, sorted by t. */
  std::array<CurveStop, MaxStops> stops{};
  /** How many of `stops` it has, 1 to MaxStops. */
  [[sfs::range(0, 8)]] int count = 0;
};

/**
 * A keyframed RGB gradient over a normalised time t in [0, 1], of the same
 * fixed shape as a Curve.
 */
struct [[sfs::reflect]] Gradient
{
  Gradient& add(float t, glm::vec3 color)
  {
    if (count < MaxStops)
      stops[count++] = {t, color};

    return *this;
  }

  static Gradient constant(glm::vec3 color)
  {
    Gradient g;
    g.stops[0] = {0.0f, color};
    g.count = 1;
    return g;
  }

  glm::vec3 sample(float t) const
  {
    if (count <= 0)
      return glm::vec3{1.0f};

    if (count == 1 || t <= stops[0].t)
      return stops[0].color;

    if (t >= stops[count - 1].t)
      return stops[count - 1].color;

    for (int i = 1; i < count; ++i)
    {
      if (t <= stops[i].t)
      {
        const float span = stops[i].t - stops[i - 1].t;
        const float f = span > 1e-6f ? (t - stops[i - 1].t) / span : 0.0f;
        return stops[i - 1].color + (stops[i].color - stops[i - 1].color) * f;
      }
    }

    return stops[count - 1].color;
  }

  static Gradient twoStop(glm::vec3 start, glm::vec3 end)
  {
    Gradient g;
    g.stops[0] = {0.0f, start};
    g.stops[1] = {1.0f, end};
    g.count = 2;
    return g;
  }

  static constexpr int MaxStops = 8;
  /** Its keys: the first `count`, sorted by t. */
  std::array<GradientStop, MaxStops> stops{};
  /** How many of `stops` it has, 1 to MaxStops. */
  [[sfs::range(0, 8)]] int count = 0;
};

} // namespace sfs
