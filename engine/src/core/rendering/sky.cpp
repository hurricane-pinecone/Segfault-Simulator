#include "engine/core/rendering/sky.h"

#include "engine/core/rendering/lighting.h"

#include <glm/glm/common.hpp>
#include <glm/glm/exponential.hpp>
#include <glm/glm/ext/scalar_constants.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

constexpr float PI = glm::pi<float>();

// Earth's air (per kilometre at sea level; Hillaire 2020's).
constexpr glm::vec3 RAYLEIGH{5.802e-3f, 13.558e-3f, 33.1e-3f};
constexpr float MIE_SCATTERING = 3.996e-3f; // at turbidity 2
constexpr float MIE_EXTINCTION = 4.440e-3f;
constexpr glm::vec3 OZONE{0.650e-3f, 1.881e-3f, 0.085e-3f};
// The table's highest altitude.
constexpr float TABLE_TOP =
    PhysicalSky::kTopRadius - PhysicalSky::kGroundRadius;
// The sun's light at the top of the air, as a surface facing it receives it
// (what sunLight() is before the air takes its share): about 1 at noon, so a
// sunlit mid-grey lands near mid-grey with no exposure.
constexpr float SUN_LIGHT = 1.05f;
// The night sky's glow (rgb) at the zenith.
constexpr float RAYLEIGH_HEIGHT = PhysicalSky::kRayleighHeight;
constexpr float MIE_HEIGHT = PhysicalSky::kMieHeight;
constexpr float MIE_G = PhysicalSky::kMieG;
constexpr float SUN_RADIUS = PhysicalSky::kSunRadius;
constexpr glm::vec3 NIGHT_GLOW{0.0018f, 0.0030f, 0.0075f};
// A full moon's light on a surface facing it, above the air: more than the
// real moon's (a millionth of the sun's), but only enough that, exposed for
// the night, a moonlit landscape is a little lighter and bluer than a moonless
// one.
constexpr glm::vec3 MOON_LIGHT{0.0045f, 0.0058f, 0.0090f};
// How much a full moon high in a clear sky brightens the night glow: hardly
// (the night sky stays black).
constexpr float MOON_SKY_GLOW = 0.1f;

float ozoneDensity(float altitude)
{
  return glm::max(0.0f, 1.0f - std::abs(altitude - 25.0f) / 15.0f);
}

// Distance from radius `r` along `cosZenith` to the top of the air.
float distanceToTop(float r, float cosZenith)
{
  const float top = PhysicalSky::kTopRadius;
  const float disc = r * r * (cosZenith * cosZenith - 1.0f) + top * top;
  return glm::max(0.0f, -r * cosZenith + std::sqrt(glm::max(disc, 0.0f)));
}

// Distance to the ground along `cosZenith`, or a negative number if the ray
// misses it.
float distanceToGround(float r, float cosZenith)
{
  const float ground = PhysicalSky::kGroundRadius;
  const float disc = r * r * (cosZenith * cosZenith - 1.0f) + ground * ground;

  if (cosZenith >= 0.0f || disc < 0.0f)
    return -1.0f;

  return glm::max(0.0f, -r * cosZenith - std::sqrt(disc));
}

float rayleighPhase(float cosAngle)
{
  return 3.0f / (16.0f * PI) * (1.0f + cosAngle * cosAngle);
}

// Cornette-Shanks.
float miePhase(float cosAngle)
{
  const float g = MIE_G;
  const float g2 = g * g;
  const float denominator =
      std::pow(glm::max(1.0f + g2 - 2.0f * g * cosAngle, 1e-4f), 1.5f);
  return 3.0f / (8.0f * PI) * (1.0f - g2) * (1.0f + cosAngle * cosAngle) /
         ((2.0f + g2) * denominator);
}

// The real spherical harmonics' first nine, for a unit direction.
std::array<float, 9> shBasis(const glm::vec3& d)
{
  return {0.282095f,
          0.488603f * d.y,
          0.488603f * d.z,
          0.488603f * d.x,
          1.092548f * d.x * d.y,
          1.092548f * d.y * d.z,
          0.315392f * (3.0f * d.z * d.z - 1.0f),
          1.092548f * d.x * d.z,
          0.546274f * (d.x * d.x - d.y * d.y)};
}

// Where `position` (0..1 along it) falls between a table's `size` texels: the
// one before it, and how far on toward the next.
std::pair<int, float> between(float position, int size)
{
  const float at = glm::clamp(position * static_cast<float>(size - 1),
                              0.0f,
                              static_cast<float>(size - 1));
  const int before = glm::min(static_cast<int>(at), size - 2);
  return {before, at - static_cast<float>(before)};
}

// Both of the sky's tables are laid out alike: a column per cosine of the
// zenith angle and a row per altitude, each closer together toward the horizon
// and the ground. Where a value falls along each, 0..1, and back.
float columnOf(float cosZenith)
{
  const float c = glm::clamp(cosZenith, -1.0f, 1.0f);
  return 0.5f * (std::copysign(std::sqrt(std::abs(c)), c) + 1.0f);
}

float rowOf(float altitude)
{
  return std::sqrt(glm::clamp(altitude / TABLE_TOP, 0.0f, 1.0f));
}

float cosZenithAt(int column, int columns)
{
  const float s =
      2.0f * static_cast<float>(column) / static_cast<float>(columns - 1) -
      1.0f;
  return s * std::abs(s);
}

float altitudeAt(int row, int rows)
{
  const float v = static_cast<float>(row) / static_cast<float>(rows - 1);
  return v * v * TABLE_TOP;
}

glm::vec3 readTable(const std::vector<glm::vec4>& table,
                    int columns,
                    int rows,
                    float altitude,
                    float cosZenith)
{
  const auto [x, fx] = between(columnOf(cosZenith), columns);
  const auto [y, fy] = between(rowOf(altitude), rows);
  const std::size_t at = std::size_t(y) * columns + x;
  return glm::vec3(
      glm::mix(glm::mix(table[at], table[at + 1], fx),
               glm::mix(table[at + columns], table[at + columns + 1], fx),
               fy));
}

// The clear sky between clouds, paler the cloudier it is (haze and thin
// cloud whiten it): skyCommon.wgsl's cloudySky.
glm::vec3 cloudySky(const glm::vec3& sky, float cover)
{
  const float grey = 0.2126f * sky.r + 0.7152f * sky.g + 0.0722f * sky.b;
  return glm::mix(sky, glm::vec3(grey), 0.6f * cover);
}

} // namespace

SkySettings SkySettings::fromJson(const nlohmann::json& json,
                                  const SkySettings& defaults)
{
  SkySettings out = defaults;

  if (!json.is_object())
    return out;

  if (const auto it = json.find("model"); it != json.end() && it->is_string())
    out.model = skyModelFromName(it->get<std::string>()).value_or(out.model);

  const auto read = [&](const char* key, float& value)
  {
    if (const auto it = json.find(key); it != json.end() && it->is_number())
      value = it->get<float>();
  };
  read("turbidity", out.turbidity);
  read("groundAlbedo", out.groundAlbedo);
  read("sunSize", out.sunSize);
  read("intensity", out.intensity);
  read("nightBrightness", out.nightBrightness);
  read("lampLight", out.lampLight);
  read("airScale", out.airScale);
  return out;
}

SkySettings SkySettings::fromJson(const nlohmann::json& json)
{
  return fromJson(json, SkySettings());
}

nlohmann::json SkySettings::toJson() const
{
  return {{"model", skyModelName(model)},
          {"turbidity", turbidity},
          {"groundAlbedo", groundAlbedo},
          {"sunSize", sunSize},
          {"intensity", intensity},
          {"nightBrightness", nightBrightness},
          {"lampLight", lampLight},
          {"airScale", airScale}};
}

glm::vec3 SkyIrradiance::at(const glm::vec3& normal) const
{
  const std::array<float, 9> basis = shBasis(normal);
  glm::vec3 sum(0.0f);

  for (std::size_t i = 0; i < basis.size(); ++i)
    sum += coefficients[i] * basis[i];

  return glm::max(sum, glm::vec3(0.0f));
}

PhysicalSky::PhysicalSky(const SkySettings& settings) : m_settings(settings)
{
  m_settings.turbidity = glm::clamp(m_settings.turbidity, 0.5f, 20.0f);
  m_settings.groundAlbedo = glm::clamp(m_settings.groundAlbedo, 0.0f, 1.0f);
  m_settings.intensity = glm::max(m_settings.intensity, 0.0f);
  m_settings.nightBrightness = glm::max(m_settings.nightBrightness, 0.0f);
  m_settings.lampLight = glm::max(m_settings.lampLight, 0.001f);

  m_transmittance.resize(std::size_t(kTransmittanceAngles) *
                         kTransmittanceHeights);

  for (int y = 0; y < kTransmittanceHeights; ++y)
  {
    const float altitude = altitudeAt(y, kTransmittanceHeights);

    for (int x = 0; x < kTransmittanceAngles; ++x)
    {
      const glm::vec3 depth =
          opticalDepth(altitude, cosZenithAt(x, kTransmittanceAngles));
      m_transmittance[std::size_t(y) * kTransmittanceAngles + x] =
          glm::vec4(glm::exp(-depth), 1.0f);
    }
  }

  buildMultipleScattering();
}

float PhysicalSky::clearOfHorizon(const glm::vec3& toSun)
{
  // From its disk's first showing to kHorizonHaze up; so shadows fade in
  // as it rises, rather than snapping on (a day/night cycle can lift it
  // through its own width in a fraction of a second).
  const float length = glm::length(toSun);

  if (length < 1e-6f)
    return 0.0f;

  const float elevation = std::asin(glm::clamp(toSun.z / length, -1.0f, 1.0f));
  return glm::smoothstep(-SUN_RADIUS, kHorizonHaze, elevation);
}

glm::vec3 PhysicalSky::cloudSunLight(const glm::vec3& toSun) const
{
  // Through the air from the layer's height; hidden by the ground's edge as
  // it sets for the clouds too (about a degree and a quarter below the
  // ground's horizon).
  const glm::vec3 sun = glm::normalize(toSun);
  return glm::vec3(SUN_LIGHT * m_settings.intensity) *
         transmittance(kCloudAltitude, sun.z) *
         glm::smoothstep(-0.03f, 0.0f, sun.z);
}

glm::vec3 PhysicalSky::groundRadiance(const glm::vec3& toSun,
                                      float night,
                                      const SkyClouds& clouds) const
{
  // The sun's light on the ground (what of it the clouds let through, on
  // average) and the sky's: where it's clouded, the clouds' undersides.
  const glm::vec3 sun = glm::normalize(toSun);
  const glm::vec3 above = skyLightAbove(sun, night);
  glm::vec3 sky = above;

  if (clouds.cover > 0.0f)
  {
    const glm::vec3 light = cloudSunLight(sun);
    const glm::vec3 base = cloudBase(light, sun, above, clouds) +
                           light * (0.5f * cloudSides(clouds.cover, sun.z));
    sky = glm::mix(above, base, glm::clamp(clouds.cover, 0.0f, 1.0f));
  }

  const glm::vec3 direct =
      sunLight(sun) * (glm::max(sun.z, 0.0f) * clearSky(clouds.cover));
  return m_settings.groundAlbedo * (direct + sky);
}

float PhysicalSky::mieExtinction() const
{
  return MIE_EXTINCTION * m_settings.turbidity * 0.5f;
}

float PhysicalSky::mieScattering() const
{
  return MIE_SCATTERING * m_settings.turbidity * 0.5f;
}

glm::vec3 PhysicalSky::moonLight(const glm::vec3& toMoon, float share) const
{
  const glm::vec3 moon = glm::normalize(toMoon);
  return MOON_LIGHT * (m_settings.intensity * glm::max(share, 0.0f)) *
         transmittance(kViewerAltitude, glm::max(moon.z, 0.0f));
}

glm::vec3 PhysicalSky::multipleScattering(float altitude, float cosZenith) const
{
  return readTable(
      m_multiple, kMultipleAngles, kMultipleHeights, altitude, cosZenith);
}

glm::vec3 PhysicalSky::nightGlow(const glm::vec3& direction, float night) const
{
  // Brighter toward the horizon (airglow), a little.
  const float up = glm::clamp(direction.z, -1.0f, 1.0f);
  const float horizon = 1.0f - std::abs(up);
  return NIGHT_GLOW * (1.0f + 1.5f * horizon * horizon * horizon) *
         (m_settings.nightBrightness * m_settings.intensity * night);
}

float PhysicalSky::nightScale(float moonShare)
{
  return 1.0f + MOON_SKY_GLOW * glm::max(moonShare, 0.0f);
}

glm::vec3 PhysicalSky::ozoneAbsorption() const { return OZONE; }

glm::vec3 PhysicalSky::radiance(const glm::vec3& direction,
                                const glm::vec3& toSun,
                                float night) const
{
  return skyRadiance(direction, toSun, groundRadiance(toSun, night), night);
}

glm::vec3 PhysicalSky::rayleighScattering() const { return RAYLEIGH; }

glm::vec3 PhysicalSky::skyLightAbove(const glm::vec3& toSun, float night) const
{
  // Its upper half, cosine-weighted (/ pi).
  const glm::vec3 sun = glm::normalize(toSun);
  constexpr int RINGS = 4;
  constexpr int SEGMENTS = 8;
  glm::vec3 sky(0.0f);

  for (int i = 0; i < RINGS; ++i)
  {
    const float theta = (static_cast<float>(i) + 0.5f) / RINGS * PI * 0.5f;
    const float weight = std::cos(theta) * std::sin(theta) *
                         (PI * 0.5f / RINGS) * (2.0f * PI / SEGMENTS);

    for (int j = 0; j < SEGMENTS; ++j)
    {
      const float phi = (static_cast<float>(j) + 0.5f) / SEGMENTS * 2.0f * PI;
      const glm::vec3 dir(std::sin(theta) * std::cos(phi),
                          std::sin(theta) * std::sin(phi),
                          std::cos(theta));
      sky += skyRadiance(dir, sun, glm::vec3(0.0f), night) * weight;
    }
  }

  return sky / PI;
}

glm::vec3 PhysicalSky::solarIrradiance() const
{
  return glm::vec3(SUN_LIGHT * PI * m_settings.intensity);
}

glm::vec3 PhysicalSky::sunLight(const glm::vec3& toSun) const
{
  const float length = glm::length(toSun);

  if (length < 1e-6f)
    return glm::vec3(0.0f);

  const glm::vec3 sun = toSun / length;
  return glm::vec3(SUN_LIGHT * m_settings.intensity) *
         transmittance(kViewerAltitude, glm::max(sun.z, 0.0f)) *
         clearOfHorizon(sun);
}

glm::vec3 PhysicalSky::transmittance(float altitude, float cosZenith) const
{
  return readTable(m_transmittance,
                   kTransmittanceAngles,
                   kTransmittanceHeights,
                   altitude,
                   cosZenith);
}

glm::vec2 PhysicalSky::transmittanceUv(float altitude, float cosZenith)
{
  // Onto texel centres.
  return {(columnOf(cosZenith) * (kTransmittanceAngles - 1) + 0.5f) /
              kTransmittanceAngles,
          (rowOf(altitude) * (kTransmittanceHeights - 1) + 0.5f) /
              kTransmittanceHeights};
}

void PhysicalSky::buildMultipleScattering()
{
  m_multiple.resize(std::size_t(kMultipleAngles) * kMultipleHeights);

  for (int y = 0; y < kMultipleHeights; ++y)
    for (int x = 0; x < kMultipleAngles; ++x)
      m_multiple[std::size_t(y) * kMultipleAngles + x] =
          glm::vec4(multipleScatteringAt(altitudeAt(y, kMultipleHeights),
                                         cosZenithAt(x, kMultipleAngles)),
                    1.0f);
}

glm::vec3 PhysicalSky::multipleScatteringAt(float altitude,
                                            float cosZenith) const
{
  // Hillaire 2020: `twice`, the light scattered once toward this point from
  // all around (and off the ground); and `again`, how much of any even light
  // the air around sends back here, so each further scattering is that share
  // of the one before: a geometric series.
  constexpr int RINGS = 8;
  constexpr int SEGMENTS = 4; // half way round: the other half's the same
  constexpr int STEPS = 20;
  constexpr float SHARE = 1.0f / (RINGS * SEGMENTS);
  constexpr float EVEN_PHASE = 1.0f / (4.0f * PI);
  const float r0 =
      kGroundRadius + glm::clamp(altitude, 0.0f, TABLE_TOP - 0.01f);
  const glm::vec3 sun(
      std::sqrt(glm::max(1.0f - cosZenith * cosZenith, 0.0f)), 0.0f, cosZenith);
  const float mieScatter = mieScattering();
  const float mieExtinct = mieExtinction();
  glm::vec3 twice(0.0f);
  glm::vec3 again(0.0f);

  for (int i = 0; i < RINGS; ++i)
  {
    const float up = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / RINGS;
    const float across = std::sqrt(1.0f - up * up);
    const float toGround = distanceToGround(r0, up);
    const bool hitsGround = toGround >= 0.0f;
    const float end = hitsGround ? toGround : distanceToTop(r0, up);
    const float dt = end / STEPS;

    for (int j = 0; j < SEGMENTS; ++j)
    {
      const float phi = (static_cast<float>(j) + 0.5f) / SEGMENTS * PI;
      const glm::vec3 direction(
          across * std::cos(phi), across * std::sin(phi), up);
      glm::vec3 depth(0.0f);

      for (int k = 0; k < STEPS; ++k)
      {
        const glm::vec3 position =
            glm::vec3(0.0f, 0.0f, r0) +
            direction * ((static_cast<float>(k) + 0.5f) * dt);
        const float r = glm::length(position);
        const float h = glm::max(r - kGroundRadius, 0.0f);
        const float densityR = std::exp(-h / RAYLEIGH_HEIGHT);
        const float densityM = std::exp(-h / MIE_HEIGHT);
        const glm::vec3 scatter =
            RAYLEIGH * densityR + glm::vec3(mieScatter * densityM);
        const glm::vec3 extinction = RAYLEIGH * densityR +
                                     glm::vec3(mieExtinct * densityM) +
                                     OZONE * ozoneDensity(h);
        const glm::vec3 reaching =
            glm::exp(-(depth + extinction * (0.5f * dt))) * scatter * dt;
        depth += extinction * dt;
        again += reaching * SHARE;
        twice += reaching * transmittance(h, glm::dot(position / r, sun)) *
                 (EVEN_PHASE * SHARE);
      }

      if (!hitsGround)
        continue;

      const glm::vec3 position =
          glm::vec3(0.0f, 0.0f, r0) + direction * toGround;
      const float height = glm::dot(glm::normalize(position), sun);
      twice += glm::exp(-depth) * transmittance(0.0f, height) *
               (glm::max(height, 0.0f) * m_settings.groundAlbedo / PI * SHARE);
    }
  }

  return twice / (1.0f - again);
}

glm::vec3 PhysicalSky::opticalDepth(float altitude, float cosZenith) const
{
  const float r = kGroundRadius + altitude;

  if (distanceToGround(r, cosZenith) >= 0.0f)
    return glm::vec3(1e4f); // the ground's in the way

  const float length = distanceToTop(r, cosZenith);
  constexpr int STEPS = 40;
  const float step = length / STEPS;
  float rayleigh = 0.0f;
  float mie = 0.0f;
  float ozone = 0.0f;

  for (int i = 0; i < STEPS; ++i)
  {
    const float t = (static_cast<float>(i) + 0.5f) * step;
    const float h =
        std::sqrt(r * r + t * t + 2.0f * r * cosZenith * t) - kGroundRadius;
    rayleigh += std::exp(-h / RAYLEIGH_HEIGHT);
    mie += std::exp(-h / MIE_HEIGHT);
    ozone += ozoneDensity(h);
  }

  return (RAYLEIGH * rayleigh + glm::vec3(mieExtinction() * mie) +
          OZONE * ozone) *
         step;
}

glm::vec3 PhysicalSky::skyRadiance(const glm::vec3& direction,
                                   const glm::vec3& toSun,
                                   const glm::vec3& ground,
                                   float night) const
{
  const glm::vec3 dir = glm::normalize(direction);
  const glm::vec3 sun = glm::normalize(toSun);
  const float r0 = kGroundRadius + kViewerAltitude;
  const float mu = dir.z;
  const float toGround = distanceToGround(r0, mu);
  const bool hitsGround = toGround >= 0.0f;
  const float end = hitsGround ? toGround : distanceToTop(r0, mu);

  const float nu = glm::dot(dir, sun);
  const float phaseR = rayleighPhase(nu);
  const float phaseM = miePhase(nu);
  const float mieScatter = mieScattering();
  const float mieExtinct = mieExtinction();

  glm::vec3 depth(0.0f); // optical depth from the viewer
  glm::vec3 light(0.0f);
  float previous = 0.0f;

  for (int i = 0; i < kViewSamples; ++i)
  {
    // Denser near the viewer, where the air is.
    const float f = static_cast<float>(i + 1) / kViewSamples;
    const float next = end * f * f;
    const float dt = next - previous;
    const float t = 0.5f * (previous + next);
    previous = next;

    const glm::vec3 position = glm::vec3(0.0f, 0.0f, r0) + dir * t;
    const float r = glm::length(position);
    const float h = glm::max(r - kGroundRadius, 0.0f);
    const float sunCos = glm::dot(position / r, sun);
    const float densityR = std::exp(-h / RAYLEIGH_HEIGHT);
    const float densityM = std::exp(-h / MIE_HEIGHT);
    const glm::vec3 extinction = RAYLEIGH * densityR +
                                 glm::vec3(mieExtinct * densityM) +
                                 OZONE * ozoneDensity(h);

    const glm::vec3 throughView = glm::exp(-(depth + extinction * (0.5f * dt)));
    depth += extinction * dt;
    const glm::vec3 throughSun = transmittance(h, sunCos);
    const glm::vec3 scatterR = RAYLEIGH * densityR;
    const glm::vec3 scatterM(mieScatter * densityM);
    const glm::vec3 single = scatterR * phaseR + scatterM * phaseM;
    const glm::vec3 multiple =
        (scatterR + scatterM) * multipleScattering(h, sunCos);
    light += throughView * (throughSun * single + multiple) * dt;
  }

  light *= solarIrradiance();

  if (hitsGround)
    light += glm::exp(-depth) * ground;

  return light + nightGlow(dir, night);
}

const char* skyModelName(SkyModel model)
{
  return model == SkyModel::Physical ? "physical" : "flat";
}

std::optional<SkyModel> skyModelFromName(std::string_view name)
{
  if (name == "flat")
    return SkyModel::Flat;

  if (name == "physical")
    return SkyModel::Physical;

  return std::nullopt;
}

namespace
{

// The cloud layer's optical thickness: thin fair-weather cloud to a thick
// deck, thicker again for rain cloud (skyCommon.wgsl's cloudThickness).
float cloudThickness(const SkyClouds& clouds)
{
  const float cover = glm::clamp(clouds.cover, 0.0f, 1.0f);
  const float darkness = glm::clamp(clouds.darkness, 0.0f, 1.0f);
  return (2.0f + 7.0f * cover) * (1.0f + 2.0f * darkness);
}

} // namespace

float PhysicalSky::apparentCover(float up, float cover)
{
  // Toward the horizon, the line of sight crosses more of the layer.
  const float c = glm::clamp(cover, 0.0f, 1.0f);
  const float across = 1.0f - glm::clamp(up, 0.0f, 1.0f);
  return 1.0f - std::pow(1.0f - c, 1.0f + 2.0f * across * across * across);
}

glm::vec3 PhysicalSky::cloudBase(const glm::vec3& light,
                                 const glm::vec3& toLight,
                                 const glm::vec3& skyAbove,
                                 const SkyClouds& clouds)
{
  // The share of the light on their tops that diffuses through (a two-stream
  // estimate for cloud's strongly forward scattering).
  const float through = 1.0f / (1.0f + 0.25f * cloudThickness(clouds));
  const float up = glm::length(toLight) > 1e-6f
                       ? glm::max(glm::normalize(toLight).z, 0.0f)
                       : 0.0f;
  return (light * up + skyAbove) * through;
}

float PhysicalSky::cloudSides(float cover, float lightUp)
{
  const float low = 1.0f - glm::smoothstep(0.0f, 0.35f, lightUp);
  return (1.0f - 0.8f * glm::clamp(cover, 0.0f, 1.0f)) * (0.25f + 0.5f * low);
}

SkyIrradiance PhysicalSky::irradiance(const glm::vec3& toSun,
                                      float night,
                                      const SkyClouds& clouds) const
{
  const glm::vec3 sun = glm::normalize(toSun);
  const glm::vec3 ground = groundRadiance(sun, night, clouds);
  // Clouds, on average: their undersides over as much of each direction as
  // they cover, the sky between them paler.
  const float cover = glm::clamp(clouds.cover, 0.0f, 1.0f);
  glm::vec3 cloud(0.0f);

  if (cover > 0.0f)
  {
    const glm::vec3 light = cloudSunLight(sun);
    cloud = cloudBase(light, sun, skyLightAbove(sun, night), clouds) +
            light * (0.5f * cloudSides(cover, sun.z));
  }

  // The light from all around, projected onto the harmonics.
  constexpr int RINGS = 10;
  constexpr int SEGMENTS = 16;
  std::array<glm::vec3, 9> light{};

  for (int i = 0; i < RINGS; ++i)
  {
    const float theta = (static_cast<float>(i) + 0.5f) / RINGS * PI;
    const float weight =
        std::sin(theta) * (PI / RINGS) * (2.0f * PI / SEGMENTS);

    for (int j = 0; j < SEGMENTS; ++j)
    {
      const float phi = (static_cast<float>(j) + 0.5f) / SEGMENTS * 2.0f * PI;
      const glm::vec3 dir(std::sin(theta) * std::cos(phi),
                          std::sin(theta) * std::sin(phi),
                          std::cos(theta));
      glm::vec3 radiance = skyRadiance(dir, sun, ground, night);

      if (cover > 0.0f && dir.z > 0.0f)
        radiance = glm::mix(
            cloudySky(radiance, cover), cloud, apparentCover(dir.z, cover));

      const std::array<float, 9> basis = shBasis(dir);

      for (std::size_t k = 0; k < basis.size(); ++k)
        light[k] += radiance * (basis[k] * weight);
    }
  }

  // Convolved with the cosine lobe, / pi (Ramamoorthi & Hanrahan).
  constexpr std::array<float, 9> BAND = {1.0f,
                                         2.0f / 3.0f,
                                         2.0f / 3.0f,
                                         2.0f / 3.0f,
                                         0.25f,
                                         0.25f,
                                         0.25f,
                                         0.25f,
                                         0.25f};
  SkyIrradiance out;

  for (std::size_t k = 0; k < BAND.size(); ++k)
    out.coefficients[k] = light[k] * BAND[k];

  // Under a closed deck by day, the light the ground reflects (the sun's
  // through the cloud, and the sky's) is reflected back down by the cloud
  // base (as much as the cloud doesn't let through), and again: a share of
  // that series (the deck's lit unevenly) comes down as more diffuse light,
  // so an overcast day isn't as gloomy as its clouds look. Not by night:
  // cloudy nights stay dark.
  const float closed = glm::smoothstep(0.8f, 0.88f, cover);
  const float day = glm::smoothstep(-0.05f, 0.1f, sun.z);

  if (closed * day > 0.0f)
  {
    auto luminance = [](const glm::vec3& c)
    { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; };
    const float reflected =
        1.0f - 1.0f / (1.0f + 0.25f * cloudThickness(clouds));
    const float bounced = 0.6f * m_settings.groundAlbedo * reflected;
    const float sky = luminance(out.at(glm::vec3(0.0f, 0.0f, 1.0f)));
    const float direct =
        luminance(sunLight(sun)) * glm::max(sun.z, 0.0f) * clearSky(cover);
    const float extra = (sky + direct) * bounced / (1.0f - bounced);
    const float scale = 1.0f + closed * day * extra / glm::max(sky, 1e-6f);

    for (glm::vec3& coefficient : out.coefficients)
      coefficient *= scale;
  }

  return out;
}

float PhysicalSky::lampContrast(const glm::vec3& groundLight) const
{
  const float light = 0.2126f * groundLight.r + 0.7152f * groundLight.g +
                      0.0722f * groundLight.b;
  return m_settings.lampLight / glm::max(light, m_settings.lampLight);
}

float PhysicalSky::lampShadow(float intensity, float contrast)
{
  return glm::smoothstep(
      kLampShadowFrom, kLampShadowFull, intensity * contrast);
}

std::vector<glm::vec2> brdfTable(int size)
{
  size = glm::max(size, 2);
  constexpr uint32_t SAMPLES = 256;
  std::vector<glm::vec2> out(std::size_t(size) * size);

  for (int y = 0; y < size; ++y)
  {
    const float roughness =
        glm::max((static_cast<float>(y) + 0.5f) / size, 0.02f);
    const float a = roughness * roughness;
    const float k = a * 0.5f; // Schlick-GGX for image-based light

    for (int x = 0; x < size; ++x)
    {
      const float ndotv =
          glm::max((static_cast<float>(x) + 0.5f) / size, 1e-3f);
      const glm::vec3 view(std::sqrt(1.0f - ndotv * ndotv), 0.0f, ndotv);
      float scale = 0.0f;
      float bias = 0.0f;

      for (uint32_t i = 0; i < SAMPLES; ++i)
      {
        // Hammersley, then GGX's distribution of half vectors.
        uint32_t bits = i;
        bits = (bits << 16u) | (bits >> 16u);
        bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
        bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
        bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
        bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
        const float u = static_cast<float>(i) / SAMPLES;
        const float v = static_cast<float>(bits) * 2.3283064365386963e-10f;
        const float phi = 2.0f * PI * u;
        const float cosTheta =
            std::sqrt((1.0f - v) / (1.0f + (a * a - 1.0f) * v));
        const float sinTheta = std::sqrt(1.0f - cosTheta * cosTheta);
        const glm::vec3 half(
            sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta);
        const glm::vec3 light = 2.0f * glm::dot(view, half) * half - view;
        const float ndotl = light.z;

        if (ndotl <= 0.0f)
          continue;

        const float ndoth = glm::max(half.z, 0.0f);
        const float vdoth = glm::max(glm::dot(view, half), 0.0f);
        const float g = (ndotl / (ndotl * (1.0f - k) + k)) *
                        (ndotv / (ndotv * (1.0f - k) + k));
        const float visibility = g * vdoth / glm::max(ndoth * ndotv, 1e-6f);
        const float fresnel = std::pow(1.0f - vdoth, 5.0f);
        scale += (1.0f - fresnel) * visibility;
        bias += fresnel * visibility;
      }

      out[std::size_t(y) * size + x] =
          glm::vec2(scale, bias) / static_cast<float>(SAMPLES);
    }
  }

  return out;
}

glm::vec2
driftClouds(const glm::vec2& drift, const glm::vec2& wind, float seconds)
{
  glm::vec2 out = drift;

  if (std::isfinite(wind.x) && std::isfinite(wind.y) && std::isfinite(seconds))
    out += wind * (0.001f * seconds);

  for (int axis = 0; axis < 2; ++axis)
  {
    out[axis] = std::fmod(out[axis], kCloudPeriod);

    if (out[axis] < 0.0f)
      out[axis] += kCloudPeriod;

    if (!std::isfinite(out[axis]) || out[axis] >= kCloudPeriod)
      out[axis] = 0.0f;
  }

  return out;
}

} // namespace sfs
