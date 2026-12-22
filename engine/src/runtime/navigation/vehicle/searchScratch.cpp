#include "searchScratch.h"

#include "engine/core/util/threadSpares.h"
#include "obstacleHeuristic.h"

#include <cstddef>
#include <memory>
#include <utility>

namespace sfs::nav::vehicle
{

namespace
{

/**
 * The scratches a thread keeps for its next searches: one, as a plan's
 * searches run one after another.
 */
using Spares = ThreadSpares<SearchScratch, 1>;

} // namespace

std::size_t SearchScratch::bytes() const
{
  // The large blocks only: the rest stay small whatever the search.
  return best.bytes() + shotFrom.bytes() +
         nodes.capacity() * sizeof(SearchNode) +
         open.capacity() * sizeof(OpenItem) +
         (heuristic ? heuristic->bytes() : 0);
}

void SearchScratch::clear()
{
  clearSearch();
  goalPoses.clear();
  levels.clear();
  lined.clear();
  passage.clear();
  route.clear();
  sides.clear();
}

void SearchScratch::clearSearch()
{
  best.clear();
  nodes.clear();
  open.clear();
  prims.clear();
  shot.clear();
  shotFrom.clear();
  whole.clear();

  for (WordList& list : wordLists)
    list.clear();
}

void SearchScratch::give(SearchScratch* scratch)
{
  std::unique_ptr<SearchScratch> owned(scratch);

  if (!owned || owned->bytes() > MAX_KEPT_SCRATCH_BYTES)
    return;

  // Emptied now, so nothing it refers to, such as a steering's turn table, is
  // kept alive with it.
  owned->clear();
  Spares::give(std::move(owned));
}

SearchScratch* SearchScratch::take() { return Spares::take().release(); }

} // namespace sfs::nav::vehicle
