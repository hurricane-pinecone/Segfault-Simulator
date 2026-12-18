#pragma once

#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs::nav
{

/**
 * Things offered by name, such as a scene's agent kinds and a kind's path
 * searches: add() offers one, find() looks one up. Safe from any thread.
 * @tparam T what's offered, copied out by find(): a shared pointer or a
 *   factory
 */
template <typename T>
class NamedRegistry
{
public:
  /**
   * Offers one, replacing any of the same name.
   * @param name its name
   * @param item what's offered
   */
  void add(std::string name, T item)
  {
    const std::lock_guard lock(m_mutex);

    for (auto& [n, kept] : m_list)
      if (n == name)
      {
        kept = std::move(item);
        return;
      }

    m_list.emplace_back(std::move(name), std::move(item));
  }

  /**
   * The one of a name.
   * @param name its name
   * @return a copy of it; T{} when none has that name
   */
  T find(std::string_view name) const
  {
    const std::lock_guard lock(m_mutex);

    for (const auto& [n, kept] : m_list)
      if (n == name)
        return kept;

    return T{};
  }

  /**
   * Every name, in the order they were added.
   * @return the names
   */
  std::vector<std::string> names() const
  {
    const std::lock_guard lock(m_mutex);
    std::vector<std::string> out;
    out.reserve(m_list.size());

    for (const auto& [n, kept] : m_list)
      out.push_back(n);

    return out;
  }

private:
  mutable std::mutex m_mutex;
  std::vector<std::pair<std::string, T>> m_list;
};

} // namespace sfs::nav
