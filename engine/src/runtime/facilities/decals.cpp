#include "engine/runtime/facilities/decals.h"

#include "engine/core/particles/decal.h"
#include "engine/core/rendering/stains.h"
#include "engine/runtime/facilities/graphics.h"
#include "engine/runtime/rendering/modules/decalModule.h"

#include <cstdint>

namespace sfs::facility
{

bool Decals::add(const DecalSpawn& mark) const
{
  if (!m_module)
    return false;

  m_module->addDecal(mark);
  return true;
}

bool Decals::available() const { return m_module != nullptr; }

Decals Decals::in(Registry* registry)
{
  return Decals(Graphics::in(registry).module<DecalModule>());
}

void Decals::setAtlasSize(uint32_t size) const
{
  if (m_module)
    m_module->setAtlasSize(size);
}

void Decals::setStainLayer(const StainLayerSettings& settings) const
{
  if (m_module)
    m_module->setStainLayer(settings);
}

} // namespace sfs::facility
