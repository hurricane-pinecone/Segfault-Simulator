#pragma once

#include <nlohmann/json.hpp>

#include <type_traits>

namespace sfs
{

/**
 * A JSON object's value at a key if it holds the type asked for (a flag, a
 * number or a text), else a fallback: nlohmann's `value()` without its throw
 * when a file holds a value of another type there. Anything that isn't an
 * object has no keys.
 * @param object the JSON, normally an object
 * @param key the key
 * @param fallback what a missing key, or one of another type, gives
 * @return the value, or the fallback
 */
template <typename T>
T jsonValueOr(const nlohmann::json& object, const char* key, T fallback)
{
  const auto found = object.find(key);

  if (found == object.end())
    return fallback;

  if constexpr (std::is_same_v<T, bool>)
    return found->is_boolean() ? found->template get<T>() : fallback;
  else if constexpr (std::is_arithmetic_v<T>)
    return found->is_number() ? found->template get<T>() : fallback;
  else
    return found->is_string() ? found->template get<T>() : fallback;
}

} // namespace sfs
