#include "engine/core/Color/colorSpace.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string_view>

namespace sfs::color
{
float srgbToLinear(float srgb)
{
  return srgb <= 0.04045f ? srgb / 12.92f
                          : std::pow((srgb + 0.055f) / 1.055f, 2.4f);
}

glm::vec3 srgbToLinear(glm::vec3 srgb)
{
  return {srgbToLinear(srgb.r), srgbToLinear(srgb.g), srgbToLinear(srgb.b)};
}

float linearToSrgb(float linear)
{
  const float c = std::clamp(linear, 0.0f, 1.0f);
  return c <= 0.0031308f ? c * 12.92f
                         : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
}

glm::vec3 linearToSrgb(glm::vec3 linear)
{
  return {
      linearToSrgb(linear.r), linearToSrgb(linear.g), linearToSrgb(linear.b)};
}

uint8_t linearToSrgb8(float linear)
{
  return static_cast<uint8_t>(std::lround(linearToSrgb(linear) * 255.0f));
}

std::optional<glm::vec3> hexToLinear(std::string_view hex)
{
  if (!hex.empty() && hex.front() == '#')
    hex.remove_prefix(1);

  if (hex.size() != 6)
    return std::nullopt;

  const auto digit = [](char c) -> int
  {
    if (c >= '0' && c <= '9')
      return c - '0';

    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;

    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;

    return -1;
  };
  float channels[3] = {};

  for (int i = 0; i < 3; ++i)
  {
    const int high = digit(hex[static_cast<std::size_t>(2 * i)]);
    const int low = digit(hex[static_cast<std::size_t>(2 * i + 1)]);

    if (high < 0 || low < 0)
      return std::nullopt;

    channels[i] = srgbToLinear(static_cast<float>(high * 16 + low) / 255.0f);
  }

  return glm::vec3(channels[0], channels[1], channels[2]);
}
} // namespace sfs::color
