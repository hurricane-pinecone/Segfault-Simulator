#include "searchScratch.h"

#include "engine/core/util/threadSpares.h"
#include "engine/runtime/navigation/vehicle/motions.h"
#include "heuristic.h"

#include <cstddef>
#include <memory>
#include <utility>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * The scratches a thread keeps for its next searches: one, as a plan's windows
 * are searched one after another.
 */
using Spares = ThreadSpares<SearchScratch, 1>;

} // namespace

std::size_t SearchScratch::bytes() const
{
  // The large blocks only: the rest stay small whatever the search.
  return best.bytes() + shotFrom.bytes() +
         nodes.capacity() * sizeof(SearchNode) +
         open.capacity() * sizeof(OpenItem);
}

void SearchScratch::clear()
{
  best.clear();
  heur.reset(nullptr);
  hitches.clear();
  nodes.clear();
  open.clear();
  poses.clear();
  seeds.clear();
  shot.clear();
  shotFrom.clear();
  spare.clear();
  walls.clear();
  whole.clear();

  for (Motions::WordList& list : wordLists)
  {
    list.order.clear();
    list.segs.clear();
  }
}

void SearchScratch::give(SearchScratch* scratch)
{
  std::unique_ptr<SearchScratch> owned(scratch);

  if (!owned || owned->bytes() > MAX_KEPT_SCRATCH_BYTES)
    return;

  // Emptied now, so nothing it refers to, such as a plan's heuristic, is kept
  // alive with it.
  owned->clear();
  Spares::give(std::move(owned));
}

SearchScratch* SearchScratch::take() { return Spares::take().release(); }

} // namespace sfs::nav::vehicle
