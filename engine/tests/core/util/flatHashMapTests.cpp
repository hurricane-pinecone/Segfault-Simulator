#include "../../testHarness.h"
#include "engine/core/util/flatHashMap.h"

#include <cstdint>
#include <random>
#include <unordered_map>

using namespace sfs;

int main()
{
  TEST("FlatHashMap should hold, find and count keys")
  {
    FlatHashMap<uint64_t, int> map;
    CHECK(map.empty());
    CHECK(map.find(7) == nullptr);

    map[7] = 70;
    const auto [value, added] = map.tryEmplace(9, 90);
    CHECK(added);
    CHECK(*value == 90);
    CHECK(!map.tryEmplace(9, 1).second);
    CHECK(map.size() == 2);
    CHECK(map.contains(7));
    CHECK(*map.find(7) == 70);
    CHECK(*map.find(9) == 90);
    CHECK(!map.contains(8));
  }

  TEST("FlatHashMap should agree with std::unordered_map as it grows")
  {
    FlatHashMap<uint64_t, uint32_t> map;
    std::unordered_map<uint64_t, uint32_t> same;
    std::mt19937_64 random(12345);

    for (uint32_t i = 0; i < 20000; ++i)
    {
      // Keys packed from small fields, as a search's are, collide often.
      const uint64_t key = (random() % 64) << 32 | (random() % 512);
      map[key] += i;
      same[key] += i;
    }

    CHECK(map.size() == same.size());
    bool agree = true;

    for (const auto& [key, value] : same)
      agree = agree && map.find(key) && *map.find(key) == value;

    CHECK(agree);
  }

  TEST("FlatHashMap's clear should empty it, keep its room and hold anew")
  {
    FlatHashMap<int, int> map;
    map.reserve(1000);
    const std::size_t slots = map.slots();

    for (int round = 0; round < 3; ++round)
    {
      for (int k = 0; k < 900; ++k)
        map[k * 7 + round] = k;

      CHECK(map.size() == 900);
      CHECK(*map.find(7 * 5 + round) == 5);
      map.clear();
      CHECK(map.empty());
      CHECK(!map.contains(7 * 5 + round));
    }

    CHECK(map.slots() == slots);
  }

  TEST("FlatHashSet should tell new keys from held ones")
  {
    FlatHashSet<uint32_t> set;
    CHECK(set.insert(3));
    CHECK(!set.insert(3));
    CHECK(set.insert(4));
    CHECK(set.size() == 2);
    CHECK(set.contains(3));
    set.clear();
    CHECK(!set.contains(3));
    CHECK(set.insert(3));
  }

  return testing::report("flatHashMapTests");
}
