#include "engine/core/assets/scriptableObject.h"

#include "engine/core/assets/assetId.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/typeKey.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <typeinfo>

namespace sfs
{

namespace
{
std::atomic<detail::ScriptableObjectResolver> g_resolver{nullptr};

// Caches are filled one at a time, so a cache's object and stamp are always
// written as a pair.
std::mutex g_fillMutex;
} // namespace

std::atomic<uint64_t> detail::ScriptableStamp::s_value{1};

uint64_t detail::ScriptableStamp::bump()
{
  return s_value.fetch_add(1, std::memory_order_relaxed) + 1;
}

const void* AssetRefBase::resolve(Cast cast) const
{
  const std::lock_guard lock(g_fillMutex);
  // Read before the lookup: if the stamp moves meanwhile, the cache is
  // stale at once and is made again.
  const uint64_t stamp = detail::ScriptableStamp::current();
  const ScriptableObject* object =
      m_asset.valid() ? detail::findScriptableObject(m_asset) : nullptr;
  const void* typed = object ? cast(object) : nullptr;
  m_object.store(typed, std::memory_order_relaxed);
  m_stamp.store(stamp, std::memory_order_release);
  return typed;
}

const ScriptableObject* detail::findScriptableObject(const AssetId& asset)
{
  const detail::ScriptableObjectResolver resolver = g_resolver.load();
  return resolver ? resolver(asset) : nullptr;
}

void detail::setScriptableObjectResolver(
    detail::ScriptableObjectResolver resolver)
{
  g_resolver.store(resolver);
}

void detail::warnAssetDefaulted(const AssetId& asset,
                                const std::type_info& referenced,
                                const std::type_info& wanted,
                                bool found)
{
  const std::string name = readableTypeName(referenced);
  const std::string defaults = readableTypeName(wanted);
  std::string why = "is unset";

  if (found)
    why = "names " + asset.reference() + ", which isn't a " + defaults;
  else if (asset.valid())
    why = "names " + asset.reference() + ", which is missing or isn't one";

  LOG_WARN("A reference to a " + name + " " + why + ": using " + defaults +
           "'s defaults");
}

} // namespace sfs
