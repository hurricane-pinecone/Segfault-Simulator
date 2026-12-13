#include "../../testHarness.h"
#include "engine/core/util/uniqueFunction.h"

#include <memory>
#include <utility>
#include <vector>

using namespace sfs;

int main()
{
  TEST("a unique function should hold what can only be moved, call it, and "
       "move it on, leaving the one moved from empty")
  {
    auto value = std::make_unique<int>(41);
    UniqueFunction<int(int)> add = [held = std::move(value)](int more)
    { return *held + more; };
    CHECK(static_cast<bool>(add));
    CHECK(add(1) == 42);

    UniqueFunction<int(int)> moved = std::move(add);
    CHECK(!add);
    CHECK(moved(2) == 43);

    std::vector<UniqueFunction<int(int)>> queue;
    queue.push_back(std::move(moved));
    CHECK(queue.front()(3) == 44);
    queue.front() = nullptr;
    CHECK(!queue.front());
  }

  TEST("a default-made unique function should be empty")
  {
    const UniqueFunction<void()> none;
    CHECK(!none);
  }

  return testing::report("uniqueFunctionTests");
}
