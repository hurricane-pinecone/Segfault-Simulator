#include "../../testHarness.h"
#include "engine/core/util/threadSpares.h"

#include <memory>
#include <thread>
#include <vector>

using namespace sfs;

namespace
{

/** Scratch a caller borrows. */
struct Scratch
{
  /** Its buffer, kept between borrowers. */
  std::vector<int> buffer;
};

/** Another kind of scratch, kept apart from the first. */
struct Other
{
  /** Its value. */
  int value = 0;
};

} // namespace

int main()
{
  TEST("ThreadSpares should hand back what was given, with its room")
  {
    std::unique_ptr<Scratch> scratch = ThreadSpares<Scratch, 2>::take();
    scratch->buffer.reserve(256);
    const Scratch* given = scratch.get();
    ThreadSpares<Scratch, 2>::give(std::move(scratch));

    const std::unique_ptr<Scratch> again = ThreadSpares<Scratch, 2>::take();
    CHECK(again.get() == given);
    CHECK(again->buffer.capacity() >= 256);
  }

  TEST("ThreadSpares should keep no more than its most, and make more")
  {
    std::vector<std::unique_ptr<Other>> taken;

    for (int i = 0; i < 4; ++i)
      taken.push_back(ThreadSpares<Other, 2>::take());

    for (std::unique_ptr<Other>& o : taken)
      ThreadSpares<Other, 2>::give(std::move(o));

    const std::unique_ptr<Other> a = ThreadSpares<Other, 2>::take();
    const std::unique_ptr<Other> b = ThreadSpares<Other, 2>::take();
    const std::unique_ptr<Other> c = ThreadSpares<Other, 2>::take();
    CHECK(a && b && c);
    CHECK(a.get() != b.get());
  }

  TEST("ThreadSpares should keep each thread's spares apart")
  {
    std::unique_ptr<Scratch> mine = ThreadSpares<Scratch, 2>::take();
    const Scratch* kept = mine.get();
    ThreadSpares<Scratch, 2>::give(std::move(mine));
    const Scratch* theirs = nullptr;

    // A thread's own spares are given back as it ends, safely.
    std::thread other(
        [&]
        {
          std::unique_ptr<Scratch> s = ThreadSpares<Scratch, 2>::take();
          theirs = s.get();
          ThreadSpares<Scratch, 2>::give(std::move(s));
        });
    other.join();
    CHECK(theirs != kept);

    const std::unique_ptr<Scratch> back = ThreadSpares<Scratch, 2>::take();
    CHECK(back.get() == kept);
  }

  return testing::report("threadSparesTests");
}
