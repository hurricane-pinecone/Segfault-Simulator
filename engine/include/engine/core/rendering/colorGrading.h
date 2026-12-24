#pragma once

#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <nlohmann/json.hpp>

#include <optional>
#include <string_view>

namespace sfs
{

/**
 * How the final picture's light is turned into what a screen can show
 * (0..1), in the last pass (after bloom).
 *
 * - None: clamped at white, as the engine always did (lit surfaces never go
 *   above 1, so only glows lose anything). Lighting stays clamped at 1 too.
 * - Aces: the film industry's look (Stephen Hill's fit of the ACES RRT/ODT):
 *   punchy contrast, highlights rolled off, a little warmth.
 * - AgX: Troy Sobotka's filmic curve (as Blender 4 uses): bright colours
 *   desaturate toward white the way film and eyes see them; mid-grey stays.
 * - Neutral: Khronos PBR Neutral: colours as close as can be to the
 *   materials' own, only the brightest compressed.
 *
 * With any but None, lighting is no longer clamped at 1 (the curve rolls
 * highlights off instead), so a bright sun can be brighter than white.
 */
enum class ToneMapper
{
  None,
  Aces,
  AgX,
  Neutral,
};

/** "none", "aces", "agx" or "neutral". */
const char* toneMapperName(ToneMapper mapper);
/** The mapper a toneMapperName() means; nothing for any other name. */
std::optional<ToneMapper> toneMapperFromName(std::string_view name);

/**
 * The last pass's colour grading: tone mapping, exposure, white balance and
 * the colourist's controls. Applied in this order to the scene's light (bloom
 * added): exposure, white balance, contrast and saturation (on the light,
 * before tone mapping), the tone mapper, then lift / gamma / gain and the
 * vignette (on what the screen shows). With a tone mapper, the picture is
 * dithered too, so smooth skies don't band. The defaults change nothing.
 *
 * @param toneMapper  see ToneMapper
 * @param exposure    in stops (EV): +1 doubles the light, -1 halves it
 * @param temperature white balance: -1 cooler (bluer) .. +1 warmer (more
 *                    orange)
 * @param tint        white balance: -1 greener .. +1 more magenta
 * @param contrast    around mid-grey (1: as is; above, punchier)
 * @param saturation  0 grey, 1 as is, above more colourful
 * @param lift        added to the shadows (per channel; 0 as is)
 * @param gamma       bends the midtones (per channel; 1 as is, above
 *                    brighter)
 * @param gain        multiplies the highlights (per channel; 1 as is)
 * @param vignette    how much the corners darken (0: not at all)
 * @param vignetteSoftness how far in from the corners it starts (0: only the
 *                    corners, sharply; 1: from the middle, gently)
 * @param autoExposure whether the exposure follows what's on screen, as eyes
 *                    (or a camera) do: brightening a dim view and darkening a
 *                    bright one toward `exposureTarget`, by at most
 *                    `exposureBrighten` / `exposureDarken` stops, easing there
 *                    at about `exposureSpeed` stops a second. Under a
 *                    physical sky it's what makes dusk and night, far dimmer
 *                    than day, light enough to see by
 * @param exposureTarget the average brightness it aims for, in stops from
 *                    mid-grey (0.18)
 * @param exposureAdaptation how much of a dim view's darkness it makes up for:
 *                    1 all of it, a grey day as bright as a sunny one; less
 *                    and dim days look dim, 0 it never brightens
 * @param exposureDarken the most it darkens a bright view, in stops
 * @param exposureBrighten the most it brightens a dim one, in stops: what
 *                    keeps nights dark
 * @param exposureIgnoreDark how much of the view, its darkest, doesn't count
 *                    (0..1), so a black corner doesn't sway it
 * @param exposureIgnoreBright how much, its brightest, doesn't (0..1): the
 *                    sun's disk, a lamp
 * @param exposureSpeed how fast it follows, about stops a second
 */
struct ColorGrading
{
  /** Missing keys keep `defaults`' values (or the defaults). */
  static ColorGrading fromJson(const nlohmann::json& json,
                               const ColorGrading& defaults);
  static ColorGrading fromJson(const nlohmann::json& json);

  /** Whether it changes nothing: the picture exactly as with no grading. */
  bool neutral() const;

  bool operator==(const ColorGrading&) const = default;

  nlohmann::json toJson() const;

  ToneMapper toneMapper = ToneMapper::None;
  float exposure = 0.0f;
  float temperature = 0.0f;
  float tint = 0.0f;
  float contrast = 1.0f;
  float saturation = 1.0f;
  glm::vec3 lift{0.0f};
  glm::vec3 gamma{1.0f};
  glm::vec3 gain{1.0f};
  float vignette = 0.0f;
  float vignetteSoftness = 0.5f;
  bool autoExposure = false;
  float exposureTarget = 0.0f;
  float exposureAdaptation = 0.8f;
  float exposureDarken = 2.0f;
  float exposureBrighten = 3.0f;
  float exposureIgnoreDark = 0.1f;
  float exposureIgnoreBright = 0.1f;
  float exposureSpeed = 1.5f;
};

/**
 * The white balance as a matrix on linear RGB: the light's colour shifted by
 * `temperature` and `tint` (see ColorGrading), as a camera's white balance
 * does it (in LMS cone space, from the D65 white point). Identity at 0, 0.
 */
glm::mat3 whiteBalanceMatrix(float temperature, float tint);

/**
 * How a visual style re-balances a scene's light (on top of what the scene,
 * or its day/night cycle, sets): the sun's share of each surface's light and
 * the ambient (sky) share, each scaled per channel. Neutral: as the scene has
 * it.
 */
struct LightBalance
{
  bool neutral() const { return *this == LightBalance{}; }
  bool operator==(const LightBalance&) const = default;

  glm::vec3 sun{1.0f};
  glm::vec3 ambient{1.0f};
};

} // namespace sfs
