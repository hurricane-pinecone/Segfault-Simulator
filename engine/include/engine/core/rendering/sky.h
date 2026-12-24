#pragma once

#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <optional>
#include <string_view>
#include <vector>

namespace sfs
{

/**
 * What the sky is.
 *
 * - Flat: the scene's sky colour (AmbientLighting::skyColor) behind
 *   everything, and the engine's classic lighting: the directional light's
 *   colour and intensity, and the ambient level, as the scene sets them. The
 *   default.
 * - Physical: an atmosphere lit by the sun (PhysicalSky): blue by day, warm
 *   at sunrise and sunset, dark blue at night, with the sun's disk. The sun's
 *   colour and strength come from how much of its light gets through the air
 *   (red at sunset, none at night), and everything is lit by the sky around
 *   it (image-based lighting: its diffuse light and reflections), the way a
 *   physically based renderer lights an outdoor scene. Only the sun's
 *   direction is taken from the scene; its ambient level only fades point
 *   lights in, as ever.
 */
enum class SkyModel
{
  Flat,
  Physical,
};

/** "flat" or "physical". */
const char* skyModelName(SkyModel model);
std::optional<SkyModel> skyModelFromName(std::string_view name);

/**
 * The sky (see SkyModel). Only `model` matters to a flat sky; the rest are a
 * physical sky's.
 *
 * @param turbidity     how hazy the air is: 1 very clear, 2 a clear day, 4-6
 *                      hazy, 10 thick haze (paler sky, softer sun, a wider
 *                      glow around it)
 * @param groundAlbedo  how much light the ground reflects (0..1): what's
 *                      below the horizon in reflections, and the light it
 *                      bounces up
 * @param sunSize       the sun's disk, x the real sun's size (0: none drawn;
 *                      the light is the same)
 * @param intensity     how bright the sun and sky are, x
 * @param nightBrightness the night sky's glow (moon- and starlight, airglow),
 *                      x; 0 a black night
 * @param lampLight     how bright a lamp (a point light, or emission) of
 *                      intensity 1 is against the noon sun, which gives a
 *                      surface facing it about 1: an eighth, so lamps set to
 *                      look right by night pale in daylight
 * @param airScale      how much clear air each metre counts as, for how blue
 *                      and pale it turns far things: 1 as it would be, where
 *                      only hills kilometres off change; a small world made to
 *                      look big wants more
 *
 * Its light is as dim at dusk and by night as it would be: what a camera or
 * eyes make up for is the exposure's (ColorGrading::autoExposure).
 */
struct SkySettings
{
  /** Missing keys keep `defaults`' values. */
  static SkySettings fromJson(const nlohmann::json& json,
                              const SkySettings& defaults);
  static SkySettings fromJson(const nlohmann::json& json);

  bool operator==(const SkySettings&) const = default;

  bool physical() const { return model == SkyModel::Physical; }

  nlohmann::json toJson() const;

  SkyModel model = SkyModel::Flat;
  float turbidity = 2.0f;
  float groundAlbedo = 0.3f;
  float sunSize = 1.0f;
  float intensity = 1.0f;
  float nightBrightness = 1.0f;
  float lampLight = 0.125f;
  float airScale = 1.0f;
};

/**
 * A physical sky's cloud layer, as far as its light goes: how much of the sky
 * it covers (Clouds::cover) and how heavy it is (Clouds::darkness), each
 * 0..1.
 */
struct SkyClouds
{
  bool operator==(const SkyClouds&) const = default;

  float cover = 0.0f;
  float darkness = 0.0f;
};

/**
 * Diffuse light from all around, as 9 spherical-harmonic coefficients (rgb):
 * at(normal) is the light a surface facing `normal` receives, already
 * convolved with the cosine lobe and divided by pi (so albedo x at(n) is its
 * diffuse colour). Evaluated by the lit shader the same way.
 */
struct SkyIrradiance
{
  glm::vec3 at(const glm::vec3& normal) const;

  bool operator==(const SkyIrradiance&) const = default;

  std::array<glm::vec3, 9> coefficients{};
};

/**
 * A physical sky: Earth's atmosphere (Rayleigh, Mie and ozone) lit by the
 * sun, its light scattered once and, by Hillaire 2020's method, any number of
 * times more. Evaluated on the CPU (for the sun's colour and the sky's diffuse
 * light) and, the same way, on the GPU (sky.wgsl: the background and the
 * reflections), from the two tables built here: how much light the air lets
 * through, and how much of what it scatters is scattered again.
 *
 * Light is in the units the lit shader shades in: sunLight() is what a
 * surface facing the sun receives (x albedo: its colour), about 1 at noon (so
 * a sunlit mid-grey shows as mid-grey through a tone mapper, with no
 * exposure); the sky's radiance is in the same units (about 0.1 for a blue
 * zenith, 0.5 at the horizon).
 * Directions are world space, Z up.
 */
class PhysicalSky
{
public:
  explicit PhysicalSky(const SkySettings& settings = SkySettings());

  /**
   * How much of the sky toward a direction `up` (its z) the clouds cover,
   * on average: `cover` overhead, more toward the horizon (looking through
   * more of the layer).
   */
  static float apparentCover(float up, float cover);

  /**
   * How much of the sun's light the horizon lets through, 0..1: none until
   * its disk shows, all from kHorizonHaze up. (Its disk shows whole.)
   */
  static float clearOfHorizon(const glm::vec3& toSun);

  /**
   * What the clouds' undersides look like from below (the light they give
   * off, as the sky's radiance), lit through: the light on their tops (`light`
   * from `toLight`: the sun's, cloudSunLight(), or the moon's; and
   * `skyAbove`, skyLightAbove()), the share of it that diffuses through them
   * (less, the thicker and darker they are). The lit shader's clouds work
   * them out the same way (skyCommon.wgsl's cloudsToward).
   */
  static glm::vec3 cloudBase(const glm::vec3& light,
                             const glm::vec3& toLight,
                             const glm::vec3& skyAbove,
                             const SkyClouds& clouds);

  /**
   * How much of the light (x the light, where it reaches) broken clouds'
   * sides catch toward the viewer: most when they're scattered and the light
   * is low (a sunset's lit undersides), little from a full deck.
   */
  static float cloudSides(float cover, float lightUp);

  /**
   * The sun's light on the cloud layer (kCloudAltitude up, a surface facing
   * it): through less air than the ground's, so it reddens later and lights
   * the clouds' undersides a little after it has set for the ground.
   */
  glm::vec3 cloudSunLight(const glm::vec3& toSun) const;

  /**
   * The light the ground reflects (what's below the horizon): its albedo x
   * the sun's and the sky's light on it, under `clouds`.
   */
  glm::vec3 groundRadiance(const glm::vec3& toSun,
                           float night = 1.0f,
                           const SkyClouds& clouds = {}) const;

  /**
   * The sky's (and the ground's) diffuse light, all around, under `clouds`
   * (their average: cloudBase() over apparentCover() of each direction).
   */
  SkyIrradiance irradiance(const glm::vec3& toSun,
                           float night = 1.0f,
                           const SkyClouds& clouds = {}) const;

  /**
   * How a lamp of intensity 1 compares with the light around it: lampLight
   * against `groundLight`, what the sun, the moon and the sky give a surface
   * facing up. About an eighth at noon, where daylight drowns all but strong
   * lamps out; 1 (the most) by night.
   */
  float lampContrast(const glm::vec3& groundLight) const;

  /**
   * How much of a point light of `intensity` its shadow shows (0..1) where
   * lamps have `contrast` (lampContrast()): none (it needn't be drawn) when
   * daylight drowns the light out, faded in (kLampShadowFrom to
   * kLampShadowFull) as it stands out. (meshLit.wgsl's pointShadow() fades it
   * as this does.)
   */
  static float lampShadow(float intensity, float contrast);

  float mieExtinction() const;

  float mieScattering() const;

  /**
   * What a surface facing the moon receives from it, at the viewer: a full
   * moon's light (bluish, under a percent of the sun's) x `share` (see
   * moonlight() in lighting.h), through the air.
   */
  glm::vec3 moonLight(const glm::vec3& toMoon, float share) const;

  /**
   * The light scattered more than once that reaches `altitude` (km) from all
   * around, the sun `cosZenith` from straight up: x what the air there
   * scatters, and the sun's irradiance, is what it adds to the sky. From the
   * table, interpolated.
   */
  glm::vec3 multipleScattering(float altitude, float cosZenith) const;

  /**
   * The multiple scattering table, rgba (a unused), row per altitude:
   * kMultipleAngles x kMultipleHeights texels, spaced as the transmittance
   * table's are.
   */
  const std::vector<glm::vec4>& multipleScatteringTable() const
  {
    return m_multiple;
  }

  /**
   * The night sky's glow from `direction` (what's left without the sun), x
   * `night`.
   */
  glm::vec3 nightGlow(const glm::vec3& direction, float night = 1.0f) const;

  /**
   * How much brighter than a moonless night's the night glow is under the
   * moon lighting the scene with `moonShare` (moonlight()).
   */
  static float nightScale(float moonShare);

  glm::vec3 ozoneAbsorption() const;

  /**
   * The sky's light from `direction` (no sun disk), seen from the viewer.
   * `night` scales its night glow (moonlight brightens it: see nightScale()).
   */
  glm::vec3 radiance(const glm::vec3& direction,
                     const glm::vec3& toSun,
                     float night = 1.0f) const;

  /** Per-kilometre coefficients at sea level (rgb). */
  glm::vec3 rayleighScattering() const;

  const SkySettings& settings() const { return m_settings; }

  /**
   * The sky's light on an upward-facing surface, clear of clouds (its upper
   * half, cosine-weighted, / pi: x albedo is its colour).
   */
  glm::vec3 skyLightAbove(const glm::vec3& toSun, float night = 1.0f) const;

  /** The sun's light at the top of the atmosphere (x pi: irradiance). */
  glm::vec3 solarIrradiance() const;

  /**
   * What a surface facing the sun receives from it (no sky), at the viewer:
   * its light through the air, faded in as it rises clear of the horizon
   * (clearOfHorizon()); none once it has set.
   */
  glm::vec3 sunLight(const glm::vec3& toSun) const;

  /**
   * How much light gets through the air from `altitude` (km) along a
   * direction `cosZenith` from straight up, to space (0 if the ground's in
   * the way). From the table, interpolated.
   */
  glm::vec3 transmittance(float altitude, float cosZenith) const;

  /**
   * The transmittance table, rgba (a unused), row per altitude:
   * kTransmittanceAngles x kTransmittanceHeights texels (see
   * transmittanceUv() for where a lookup lands).
   */
  const std::vector<glm::vec4>& transmittanceTable() const
  {
    return m_transmittance;
  }

  /** Where (altitude, cosZenith) lands in the table, 0..1 each. */
  static glm::vec2 transmittanceUv(float altitude, float cosZenith);

  // The planet and the air (kilometres).
  static constexpr float kGroundRadius = 6360.0f;
  static constexpr float kTopRadius = 6460.0f;
  static constexpr float kViewerAltitude = 0.1f; // where everything's seen
  static constexpr float kRayleighHeight = 8.0f; // scale heights
  static constexpr float kMieHeight = 1.2f;
  static constexpr float kMieG = 0.8f; // how forward Mie scattering is
  // The sun's angular radius, radians.
  static constexpr float kSunRadius = 0.004654f;
  // How high the sun climbs (radians: 5 degrees) before nothing near the
  // horizon (low haze, hills, trees) holds its light back.
  static constexpr float kHorizonHaze = 0.0873f;
  // A point light's strength against the light around it (x lampContrast())
  // below which its shadow doesn't show (none is drawn), and above which it
  // shows whole.
  static constexpr float kLampShadowFrom = 0.2f;
  static constexpr float kLampShadowFull = 0.4f;
  // The transmittance table: altitude x the cosine of the zenith angle.
  static constexpr int kTransmittanceHeights = 32;
  static constexpr int kTransmittanceAngles = 128;
  // The multiple scattering table, the same way: it changes slowly.
  static constexpr int kMultipleHeights = 16;
  static constexpr int kMultipleAngles = 32;
  // Samples along a view ray (the GPU takes as many).
  static constexpr int kViewSamples = 24;
  // The cloud layer's height above the ground (km).
  static constexpr float kCloudAltitude = 1.5f;

private:
  void buildMultipleScattering();
  glm::vec3 multipleScatteringAt(float altitude, float cosZenith) const;
  glm::vec3 opticalDepth(float altitude, float cosZenith) const;
  glm::vec3 skyRadiance(const glm::vec3& direction,
                        const glm::vec3& toSun,
                        const glm::vec3& ground,
                        float night) const;

  std::vector<glm::vec4> m_multiple;
  SkySettings m_settings;
  std::vector<glm::vec4> m_transmittance;
};

/**
 * How far the cloud layer's pattern repeats, km (its noise tiles that wide):
 * how far they've drifted is kept within it, so it never loses precision.
 */
inline constexpr float kCloudPeriod = 192.0f;

/**
 * Where the clouds have drifted to (km, in the world's XY; within
 * kCloudPeriod) from `drift`, after `seconds` more on a `wind` of metres a
 * second (the scene's Wind: windVelocity()).
 */
glm::vec2
driftClouds(const glm::vec2& drift, const glm::vec2& wind, float seconds);

/**
 * The split-sum BRDF table image-based lighting needs (Karis 2013): for a
 * surface's n.v (x, 0..1) and roughness (y, 0..1), the scale (r) and bias (g)
 * on its reflectance face-on (f0) that integrate GGX specular over the
 * environment: reflected = prefiltered x (f0 x r + g). `size` x `size`
 * texels, row per roughness; worked out on the CPU (importance-sampled).
 */
std::vector<glm::vec2> brdfTable(int size);

} // namespace sfs
