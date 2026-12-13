#include "engine/core/ecs/links.h"

#include <cstddef>
#include <memory>

namespace sfs
{

LinkNode& PagedLinks::at(Entity::EntityId id)
{
  const std::size_t page = id / NODES_A_PAGE;

  if (page >= m_pages.size())
    m_pages.resize(page + 1);

  if (!m_pages[page])
    m_pages[page] = std::make_unique<Page>();

  return (*m_pages[page])[id % NODES_A_PAGE];
}

std::size_t PagedLinks::bytes() const
{
  std::size_t made = 0;

  for (const std::unique_ptr<Page>& page : m_pages)
    made += page ? sizeof(Page) : 0;

  return made + m_pages.capacity() * sizeof(std::unique_ptr<Page>);
}

} // namespace sfs
