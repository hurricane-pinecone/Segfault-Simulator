#include "engine/core/rendering/fog.h"

#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <cmath>

namespace sfs
{

namespace
{

void read(const nlohmann::json& json, const char* key, float& out)
{
  if (const auto it = json.find(key); it != json.end() && it->is_number())
    out = it->get<float>();
}

} // namespace

FogSettings FogSettings::fromJson(const nlohmann::json& json,
                                  const FogSettings& defaults)
{
  FogSettings out = defaults;

  if (!json.is_object())
    return out;

  if (const auto it = json.find("enabled");
      it != json.end() && it->is_boolean())
    out.enabled = it->get<bool>();

  read(json, "heightFalloff", out.heightFalloff);
  read(json, "baseHeight", out.baseHeight);
  read(json, "startDistance", out.startDistance);
  read(json, "maxOpacity", out.maxOpacity);
  read(json, "anisotropy", out.anisotropy);
  read(json, "lampGlow", out.lampGlow);
  read(json, "litReach", out.litReach);
  return out;
}

FogSettings FogSettings::fromJson(const nlohmann::json& json)
{
  return fromJson(json, FogSettings());
}

nlohmann::json FogSettings::toJson() const
{
  return {{"enabled", enabled},
          {"heightFalloff", heightFalloff},
          {"baseHeight", baseHeight},
          {"startDistance", startDistance},
          {"maxOpacity", maxOpacity},
          {"anisotropy", anisotropy},
          {"lampGlow", lampGlow},
          {"litReach", litReach}};
}

float fogOpacity(const FogSettings& fog,
                 float density,
                 const glm::vec3& camera,
                 const glm::vec3& point)
{
  if (!fog.enabled)
    return 0.0f;

  const glm::vec3 away = point - camera;
  const float length = glm::length(away);
  const float start = glm::max(fog.startDistance, 0.0f);

  if (length <= start || length <= 0.0f)
    return 0.0f;

  // Through the fog from where it starts to the point: density
  // d * exp(-k (z - base)) along a line whose height changes by `rise`, which
  // integrates to (exp(-k (z0 - base)) - exp(-k (z1 - base))) / (k rise)
  // times its length (or, level, the density there times the length).
  const float travelled = length - start;
  const float startHeight = camera.z + away.z * (start / length);
  const float rise = away.z * (travelled / length);
  const float k = glm::max(fog.heightFalloff, 0.0f);
  const float near =
      std::exp(glm::min(-k * (startHeight - fog.baseHeight), 80.0f));
  const float far =
      std::exp(glm::min(-k * (startHeight + rise - fog.baseHeight), 80.0f));
  const float slope = k * rise;
  const float mean =
      std::abs(slope) > 1e-3f ? (near - far) / slope : 0.5f * (near + far);
  const float depth = glm::max(density, 0.0f) * travelled * mean;
  return glm::min(
      1.0f - std::exp(-depth), glm::clamp(fog.maxOpacity, 0.0f, 1.0f));
}

float fogPhase(float cosAngle, float anisotropy)
{
  const float g = glm::clamp(anisotropy, -0.99f, 0.99f);
  const float denominator =
      1.0f + g * g - 2.0f * g * glm::clamp(cosAngle, -1.0f, 1.0f);
  return (1.0f - g * g) /
         (4.0f * 3.14159265f * denominator * std::sqrt(denominator));
}

} // namespace sfs
