#pragma once

#include <glm/glm/ext/vector_float3.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace sfs::color
{
/**
 * One sRGB-encoded channel as linear light (the sRGB transfer function's
 * inverse), as a colour picked in an editor or written as hex is converted
 * before lighting maths.
 * @param srgb the encoded channel, 0..1
 * @return the linear channel, 0..1
 */
float srgbToLinear(float srgb);

/**
 * An sRGB-encoded colour as linear light, channel by channel.
 * @param srgb the encoded colour, 0..1 a channel
 * @return the linear colour
 */
glm::vec3 srgbToLinear(glm::vec3 srgb);

/**
 * One linear channel encoded as sRGB (the sRGB transfer function), as shown on
 * screen or stored in an 8-bit texture.
 * @param linear the linear channel (clamped to 0..1)
 * @return the encoded channel, 0..1
 */
float linearToSrgb(float linear);

/**
 * A linear colour encoded as sRGB, channel by channel.
 * @param linear the linear colour (each channel clamped to 0..1)
 * @return the encoded colour
 */
glm::vec3 linearToSrgb(glm::vec3 linear);

/**
 * One linear channel encoded as an 8-bit sRGB value, rounded (a texel, a UI
 * colour's byte).
 * @param linear the linear channel (clamped to 0..1)
 * @return 0..255
 */
uint8_t linearToSrgb8(float linear);

/**
 * A hex colour ("#ff8800" or "ff8800", sRGB as written in a style sheet or an
 * asset) as linear light.
 * @param hex six hex digits, with or without a leading '#'
 * @return the linear colour; none if it isn't six hex digits
 */
std::optional<glm::vec3> hexToLinear(std::string_view hex);
} // namespace sfs::color
