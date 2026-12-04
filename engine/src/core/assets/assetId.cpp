#include "engine/core/assets/assetId.h"

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>

namespace sfs
{

namespace
{
constexpr std::string_view REFERENCE_PREFIX = "asset:";
} // namespace

AssetId AssetId::generate()
{
  static thread_local std::mt19937_64 random{
      std::random_device{}() ^
      (static_cast<uint64_t>(std::random_device{}()) << 32)};
  AssetId id;

  while (!id.valid())
    id = AssetId{random(), random()};

  return id;
}

std::optional<AssetId> AssetId::parse(std::string_view text)
{
  if (text.size() != 32)
    return std::nullopt;

  AssetId id;

  for (std::size_t i = 0; i < 32; ++i)
  {
    const char c =
        static_cast<char>(std::tolower(static_cast<unsigned char>(text[i])));
    int digit = 0;

    if (c >= '0' && c <= '9')
      digit = c - '0';
    else if (c >= 'a' && c <= 'f')
      digit = c - 'a' + 10;
    else
      return std::nullopt;

    uint64_t& half = i < 16 ? id.high : id.low;
    half = (half << 4) | static_cast<uint64_t>(digit);
  }

  return id;
}

std::optional<AssetId> AssetId::parseReference(std::string_view text)
{
  if (!text.starts_with(REFERENCE_PREFIX))
    return std::nullopt;

  return parse(text.substr(REFERENCE_PREFIX.size()));
}

std::string AssetId::reference() const
{
  if (!valid())
    return {};

  return std::string(REFERENCE_PREFIX) + toString();
}

std::string AssetId::toString() const
{
  static constexpr char DIGITS[] = "0123456789abcdef";
  std::string text(32, '0');

  for (int i = 0; i < 16; ++i)
  {
    text[15 - i] = DIGITS[(high >> (4 * i)) & 0xf];
    text[31 - i] = DIGITS[(low >> (4 * i)) & 0xf];
  }

  return text;
}

} // namespace sfs
