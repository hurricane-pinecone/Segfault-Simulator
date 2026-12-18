#include "../../testHarness.h"
#include "engine/core/util/functionRef.h"

#include <vector>

using namespace sfs;

namespace
{

/**
 * Calls a callable once for each of three numbers.
 * @param each the callable
 * @return the sum of what it returned
 */
int sumOver(FunctionRef<int(int)> each) { return each(1) + each(2) + each(3); }

/**
 * Doubles a number.
 * @param n the number
 * @return twice it
 */
int twice(int n) { return 2 * n; }

} // namespace

int main()
{
  TEST("FunctionRef should call a lambda, keeping what it captured")
  {
    int calls = 0;
    CHECK(sumOver(
              [&](int n)
              {
                ++calls;
                return n * n;
              }) == 14);
    CHECK(calls == 3);
  }

  TEST("FunctionRef should call a plain function")
  {
    CHECK(sumOver(twice) == 12);
  }

  TEST("FunctionRef should let the callable change its own state")
  {
    std::vector<int> seen;
    const auto keep = [&](int n) { seen.push_back(n); };
    const FunctionRef<void(int)> each = keep;
    each(4);
    each(5);
    CHECK(seen.size() == 2);
    CHECK(seen[1] == 5);
  }

  return testing::report("functionRefTests");
}
