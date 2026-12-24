#pragma once

#include <glm/glm/ext/vector_float3.hpp>
#include <nlohmann/json.hpp>

namespace sfs
{

/**
 * Height fog: air that's thicker low down, as mist lies in a valley of a
 * morning. How thick it is there is the scene's Fog, which weather may change;
 * it falls off exponentially with height above `baseHeight`. Under a physical
 * sky it's lit as the air would be: by the sky all around, and by the sun and
 * lamps where their light reaches it, so shafts stand between shadows and lamps
 * glow (within `litReach`; past that it's lit as if nothing were in the way).
 * Falling rain's veil (RainSettings::veil) is lit the same. Under a flat sky
 * it's the sky colour.
 *
 * @param enabled       whether there's fog at all
 * @param heightFalloff how quickly it thins going up, per metre (0: as thick
 *                      at every height; 0.2: a fifth as thick 8 m up)
 * @param baseHeight    the height (world Z) it's Fog::density thick at
 * @param startDistance how far from the camera it starts (nothing nearer is
 *                      fogged)
 * @param maxOpacity    the most it hides anything, however far (1: all)
 * @param anisotropy    how far forward it scatters light (Henyey-Greenstein's
 *                      g): 0 evenly all round; the nearer 1, the brighter
 *                      toward the sun and the dimmer away from it
 * @param lampGlow      how much lamps light it, x (1 as they would; 0 not)
 * @param litReach      how far from the camera shadows and lamps show in it,
 *                      m: the farther, the coarser they are
 */
struct FogSettings
{
  /** Missing keys keep `defaults`' values. */
  static FogSettings fromJson(const nlohmann::json& json,
                              const FogSettings& defaults);
  static FogSettings fromJson(const nlohmann::json& json);

  bool operator==(const FogSettings&) const = default;
  nlohmann::json toJson() const;

  bool enabled = false;
  float heightFalloff = 0.2f;
  float baseHeight = 0.0f;
  float startDistance = 0.0f;
  float maxOpacity = 1.0f;
  float anisotropy = 0.6f;
  float lampGlow = 1.0f;
  float litReach = 200.0f;
};

/**
 * How much of a point fog of `density` (Fog's) hides, seen from `camera`: 0
 * (none) to the fog's maxOpacity. The fog's density integrated along the line
 * between them (past startDistance), in closed form; the lit shader works it
 * out the same way (air.wgsl's airDepth).
 */
float fogOpacity(const FogSettings& fog,
                 float density,
                 const glm::vec3& camera,
                 const glm::vec3& point);

/**
 * How much light the fog scatters toward the eye from a direction
 * `cosAngle` (the cosine) away from the light's, with FogSettings'
 * `anisotropy`: Henyey-Greenstein's phase function, per steradian (integrates
 * to 1 over the sphere).
 */
float fogPhase(float cosAngle, float anisotropy);

} // namespace sfs
