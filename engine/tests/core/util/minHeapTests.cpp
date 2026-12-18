#include "../../testHarness.h"
#include "engine/core/util/minHeap.h"

#include <functional>
#include <queue>
#include <random>
#include <utility>
#include <vector>

using namespace sfs;

int main()
{
  TEST("MinHeap should pop in the order std::priority_queue does, ties too")
  {
    using Item = std::pair<float, int>;
    std::vector<Item> storage;
    MinHeap<Item> heap(storage);
    std::priority_queue<Item, std::vector<Item>, std::greater<>> same;
    std::mt19937 random(7);
    bool agree = true;

    for (int i = 0; i < 5000; ++i)
    {
      // Few distinct priorities, so ties are common.
      const Item item{static_cast<float>(random() % 16), i};
      heap.push(item);
      same.push(item);

      if (random() % 3 == 0)
      {
        agree = agree && heap.top() == same.top() && heap.pop() == same.top();
        same.pop();
      }
    }

    while (!same.empty())
    {
      agree = agree && heap.pop() == same.top();
      same.pop();
    }

    CHECK(agree);
    CHECK(heap.empty());
  }

  TEST("MinHeap should keep its storage's room when cleared")
  {
    std::vector<int> storage;
    MinHeap<int> heap(storage);

    for (int i = 100; i > 0; --i)
      heap.push(i);

    CHECK(heap.size() == 100);
    CHECK(heap.top() == 1);
    const std::size_t room = storage.capacity();
    heap.clear();
    CHECK(heap.empty());
    CHECK(storage.capacity() == room);
  }

  return testing::report("minHeapTests");
}
