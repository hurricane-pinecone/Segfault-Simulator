#include "engine/core/util/typeKey.h"

#include "core/util/typeIds.h"

#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#if defined(__GNUC__) || defined(__clang__)
  #include <cxxabi.h>
#endif

namespace sfs::detail
{

int TypeIds::idOf(std::string_view typeKey, bool* added)
{
  const std::lock_guard lock(m_mutex);
  const auto [it, inserted] =
      m_ids.try_emplace(std::string(typeKey), static_cast<int>(m_ids.size()));

  if (added)
    *added = inserted;

  return it->second;
}

std::string readableTypeName(std::string_view typeKey)
{
#if defined(_MSC_VER) && !defined(__clang__)
  // "... componentTypeKey<struct game::Door>(void)"
  constexpr std::string_view open = "componentTypeKey<";
  const std::size_t start = typeKey.find(open);
  const std::size_t end = typeKey.rfind(">(");
  if (start == std::string_view::npos || end == std::string_view::npos ||
      end <= start)
    return std::string(typeKey);
  std::string_view name =
      typeKey.substr(start + open.size(), end - (start + open.size()));
  for (const std::string_view prefix : {"struct ", "class ", "enum "})
    if (name.starts_with(prefix))
      name.remove_prefix(prefix.size());
  return std::string(name);
#else
  // "... componentTypeKey() [with T = game::Door; ...]" (GCC) or
  // "... componentTypeKey() [T = game::Door]" (Clang)
  constexpr std::string_view OPEN = "T = ";
  const std::size_t start = typeKey.find(OPEN);
  if (start == std::string_view::npos)
    return std::string(typeKey);
  const std::size_t end = typeKey.find_first_of(";]", start);
  return std::string(typeKey.substr(start + OPEN.size(),
                                    end == std::string_view::npos
                                        ? std::string_view::npos
                                        : end - (start + OPEN.size())));
#endif
}

std::string readableTypeName(const std::type_info& type)
{
  std::string name = type.name();
#if defined(__GNUC__) || defined(__clang__)
  int status = 0;
  char* demangled =
      abi::__cxa_demangle(name.c_str(), nullptr, nullptr, &status);
  if (status == 0 && demangled)
    name = demangled;
  std::free(demangled);
#elif defined(_MSC_VER)
  // MSVC's names keep the keyword each type was declared with ("class
  // game::Door", "struct sfs::Foo<class game::Bar>"): dropped, wherever they
  // start a word, so it reads as the other compilers' do.
  std::string plain;
  plain.reserve(name.size());

  for (std::size_t i = 0; i < name.size();)
  {
    const bool wordStart = i == 0 || name[i - 1] == '<' || name[i - 1] == ',' ||
                           name[i - 1] == ' ';
    bool dropped = false;

    for (const std::string_view keyword :
         {"class ", "struct ", "enum ", "union "})
      if (wordStart && std::string_view(name).substr(i).starts_with(keyword))
      {
        i += keyword.size();
        dropped = true;
        break;
      }

    if (!dropped)
      plain += name[i++];
  }

  name = std::move(plain);
#endif
  return name;
}

} // namespace sfs::detail
