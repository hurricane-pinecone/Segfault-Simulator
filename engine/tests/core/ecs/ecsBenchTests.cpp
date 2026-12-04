#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <random>
#include <ratio>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// The ECS's benchmarks, meant for a Release build (the Debug and Static trees
// are unoptimised). Each prints `bench <case> <entities> <ns>` lines.
//
// Lookups and loops: 2,000 and 50,000 entities, A on all, B on half and C on a
// third, and a quarter as many stale handles (their ids reused); handles are
// visited in random orders from a fixed seed. Each case is the best of 200
// rounds (a round going through 2,000 entities 25 times), its result kept
// through a volatile sink, in ns per row or lookup.
//
// Changes: what one component add or remove on a flushed entity costs with a
// game's worth of cached query lists and systems (120 lists over 40 component
// types, 60 systems, 2000 entities), toggling a component that no list names,
// one that a few name, and one that many name, in ns per change.
//
// Links: the hierarchy's (setParent, walks, destroying parents), and
// relationships' (a target read, a walk over a target's sources, a row
// binding the target, adds, removes and retargets, a target destroyed with its
// sources, and a flush with relationships in use), on the same layouts as the
// cases they're gated against. The memory a relationship type's links take is
// printed as bench lines in bytes.
//
// Every case is run in three passes, each on a registry made afresh, and the
// best pass is printed at the end.
//
// With SFS_BENCH_BASELINE set to a file of an earlier run's output, it checks
// the speed gates against it (docs/core/ecs/index.md).

using namespace sfs;

namespace
{

volatile uint64_t g_sink = 0;

constexpr int PASSES = 3;

// One result per case and entity count: the best pass's.
using Results = std::map<std::pair<std::string, int>, double>;
Results g_results;

struct BenchA
{
  uint32_t value = 1;
  float pad[3] = {};
};
struct BenchB
{
  uint32_t value = 2;
  float pad[3] = {};
};
struct BenchC
{
  uint32_t value = 3;
  float pad[3] = {};
};

// A registry of `count` entities as the header describes, and the handle
// lists the cases visit.
struct World
{
  Registry reg;
  std::vector<Entity> withB;    // living, with B, shuffled
  std::vector<Entity> withoutB; // living, without B, shuffled
  std::vector<Entity> mixed;    // living and stale, shuffled

  explicit World(int count)
  {
    std::mt19937 random(12345u + static_cast<unsigned>(count));
    std::vector<Entity> made;
    made.reserve(count);

    for (int i = 0; i < count; ++i)
      made.push_back(reg.createEntity());

    reg.flushEntities();

    std::vector<Entity> stale = made;
    std::shuffle(stale.begin(), stale.end(), random);
    stale.resize(count / 4);

    for (const Entity& entity : stale)
      reg.destroyEntity(entity);

    reg.flushEntities();

    for (int i = 0; i < count / 4; ++i)
      reg.createEntity();

    reg.flushEntities();

    const std::vector<Entity> living = reg.entities();

    for (Entity entity : living)
    {
      const Entity::EntityId id = entity.getId();
      entity.addComponent<BenchA>();

      if (id % 2 == 0)
        entity.addComponent<BenchB>();

      if (id % 3 == 0)
        entity.addComponent<BenchC>();

      (id % 2 == 0 ? withB : withoutB).push_back(entity);
    }

    reg.flushEntities();

    mixed = living;
    mixed.insert(mixed.end(), stale.begin(), stale.end());
    std::shuffle(withB.begin(), withB.end(), random);
    std::shuffle(withoutB.begin(), withoutB.end(), random);
    std::shuffle(mixed.begin(), mixed.end(), random);
  }
};

constexpr int BEST_OF_ROUNDS = 200;

constexpr int TYPES = 40;
constexpr int LISTS = 120;
constexpr int SYSTEMS = 60;
constexpr int ENTITIES = 2000;
// Named by about 40% of the lists, as a transform is.
constexpr int COMMON = 0;
// Named by a few lists.
constexpr int RARE = 36;
// Named by no list.
constexpr int UNNAMED = TYPES;

template <int N>
struct Part
{
};

// A system per N, working on two parts.
template <int N>
class BenchSystem : public System
{
protected:
  void create() override
  {
    registerComponent<Part<(N % 2 == 0) ? COMMON : 1 + N % (TYPES - 4)>>();
    registerComponent<Part<1 + (N * 11) % (TYPES - 4)>>();
  }
  void onEntityAdded(const Entity&) override { ++joined; }
  void onEntityRemoved(const Entity&) override { ++left; }

public:
  int joined = 0;
  int left = 0;
};

struct BenchTag
{
};

// A link from a source to a target, many sources a target.
struct [[sfs::relationship]] BenchLink
{
};

// A link whose sources go with their target.
struct [[sfs::relationship(on_delete_target = delete)]] BenchOwned
{
};

/** An entity field another entity's component points with, as a game's own
 * link would be kept before relationships. */
struct BenchHolder
{
  /** The entity it points at. */
  Entity to;
};

constexpr int CHILDREN = 8;

// A registry of `parents` parents with CHILDREN children each, and the
// parents in creation order.
struct Forest
{
  Registry reg;
  std::vector<Entity> parents;

  explicit Forest(int parents)
  {
    this->parents.reserve(parents);

    for (int p = 0; p < parents; ++p)
    {
      const Entity parent = reg.createEntity();
      this->parents.push_back(parent);

      for (int c = 0; c < CHILDREN; ++c)
        hierarchy::setParent(reg.createEntity(), parent);
    }

    reg.flushEntities();
  }
};

void record(const std::string& name, int entities, double ns)
{
  const auto [at, made] = g_results.try_emplace({name, entities}, ns);

  if (!made)
    at->second = std::min(at->second, ns);
}

void printResults()
{
  for (const auto& [key, ns] : g_results)
    std::printf("bench %s %d %.3f\n", key.first.c_str(), key.second, ns);
}

// The best time of `rounds` rounds, each running `body` (which returns a
// checksum) `repeats` times, in ns per one of `rows` (a run's).
template <typename TBody>
double bestNs(int rounds, int repeats, std::size_t rows, TBody&& body)
{
  double best = std::numeric_limits<double>::max();

  for (int r = 0; r < rounds; ++r)
  {
    uint64_t sum = 0;
    const auto start = std::chrono::steady_clock::now();

    for (int i = 0; i < repeats; ++i)
      sum += body();

    const auto end = std::chrono::steady_clock::now();
    g_sink = g_sink + sum;
    best = std::min(
        best, std::chrono::duration<double, std::nano>(end - start).count());
  }

  return rows ? best / (static_cast<double>(rows) * repeats) : 0.0;
}

void benchLookups(int count)
{
  World world(count);
  Registry& reg = world.reg;
  // Small registries are gone through several times a round, so a round is
  // long enough to time well.
  const int repeats = std::max(1, 50000 / count);

  const std::vector<Entity>& two = reg.query<BenchA, BenchB>();
  const std::vector<Entity>& three = reg.query<BenchA, BenchB, BenchC>();
  const QueryView<BenchA, BenchB> twoView = reg.query<BenchA, BenchB>();
  const QueryView<BenchA, BenchB, BenchC> threeView =
      reg.query<BenchA, BenchB, BenchC>();

  record("entity-loop-vector",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                two.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : two)
                    sum += entity.getId();

                  return sum;
                }));
  record("entity-loop-view",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                twoView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : twoView)
                    sum += entity.getId();

                  return sum;
                }));

  record("rows-2",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                twoView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (auto [entity, a, b] : twoView)
                    sum += a.value + b.value;

                  return sum;
                }));
  record("rows-3",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                threeView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (auto [entity, a, b, c] : threeView)
                    sum += a.value + b.value + c.value;

                  return sum;
                }));

  // The same rows without the entity: one component by its conversion,
  // several through components(). Each should cost what its entity row does.
  const QueryView<BenchA> oneView = reg.query<BenchA>();
  record("rows-1",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                oneView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (auto [entity, a] : oneView)
                    sum += a.value;

                  return sum;
                }));
  record("component-1",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                oneView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const BenchA& a : oneView)
                    sum += a.value;

                  return sum;
                }));
  record("components-2",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                twoView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (auto [a, b] : twoView.components())
                    sum += a.value + b.value;

                  return sum;
                }));
  record("components-3",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                threeView.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (auto [a, b, c] : threeView.components())
                    sum += a.value + b.value + c.value;

                  return sum;
                }));

  record("getComponent-loop-2",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                two.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : two)
                    sum += entity.getComponent<const BenchA>()->value +
                           entity.getComponent<const BenchB>()->value;

                  return sum;
                }));
  record("finder-loop-2",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                two.size(),
                [&]
                {
                  uint64_t sum = 0;
                  const auto a = reg.finder<BenchA>();
                  const auto b = reg.finder<BenchB>();

                  for (const Entity& entity : two)
                    sum += a(entity.getId())->value + b(entity.getId())->value;

                  return sum;
                }));

  record("getComponent-loop-3",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                three.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : three)
                    sum += entity.getComponent<const BenchA>()->value +
                           entity.getComponent<const BenchB>()->value +
                           entity.getComponent<const BenchC>()->value;

                  return sum;
                }));
  record("finder-loop-3",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                three.size(),
                [&]
                {
                  uint64_t sum = 0;
                  const auto a = reg.finder<BenchA>();
                  const auto b = reg.finder<BenchB>();
                  const auto c = reg.finder<BenchC>();

                  for (const Entity& entity : three)
                  {
                    const Entity::EntityId id = entity.getId();
                    sum += a(id)->value + b(id)->value + c(id)->value;
                  }

                  return sum;
                }));

  record("getComponent-hit",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.withB.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.withB)
                    sum += entity.getComponent<const BenchB>()->value;

                  return sum;
                }));
  record("hasComponent-miss",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.withoutB.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.withoutB)
                    sum += entity.hasComponent<BenchB>() ? 1 : 0;

                  return sum;
                }));
  record("getComponent-miss",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.withoutB.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.withoutB)
                    sum += entity.getComponent<const BenchB>() ? 1 : 0;

                  return sum;
                }));
  record("has-get-pair",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.withB.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.withB)
                    // sfs-ignore-next-line(has-then-get)
                    if (entity.hasComponent<BenchB>())
                      sum += entity.getComponent<const BenchB>()->value;

                  return sum;
                }));

  record("isValid",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.mixed.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.mixed)
                    sum += entity.isValid() ? 1 : 0;

                  return sum;
                }));
}

// List I: a common part in 40% of them, two others spread over the types,
// and an Excluding group in every fourth.
template <int I>
void askForList(Registry& reg, std::set<const std::vector<Entity>*>& lists)
{
  constexpr int SPREAD = TYPES - 4;
  constexpr int A = 1 + I % SPREAD;
  constexpr int B = 1 + (I / SPREAD * 7 + I * 13 + 5) % SPREAD;
  constexpr int C = 1 + (I / SPREAD + I * 3 + 11) % SPREAD;

  if constexpr (I % 5 < 2 && I % 4 == 0)
    lists.insert(
        &reg.query<Part<COMMON>, Part<A>, Excluding<Part<B>>>().entities());
  else if constexpr (I % 5 < 2)
    lists.insert(&reg.query<Part<COMMON>, Part<A>>().entities());
  else if constexpr (I % 4 == 0)
    lists.insert(&reg.query<Part<A>, Any<Part<B>, Part<C>>>().entities());
  else
    lists.insert(&reg.query<Part<A>, Part<B>>().entities());
}

template <int... Is>
void askForLists(Registry& reg,
                 std::set<const std::vector<Entity>*>& lists,
                 std::integer_sequence<int, Is...>)
{
  (askForList<Is>(reg, lists), ...);
}

template <int... Ns>
void addSystems(Registry& reg, std::integer_sequence<int, Ns...>)
{
  (reg.addSystem<BenchSystem<Ns>>(), ...);
}

// Gives entity `i` part N one time in three, never RARE.
template <int N>
void maybeGivePart(Entity& entity, int i)
{
  if (N != RARE && (i * 31 + N * 17) % 3 == 0)
    entity.addComponent<Part<N>>();
}

// Gives entity `i` COMMON and about a third of the other parts.
template <int... Ns>
void giveParts(Entity& entity, int i, std::integer_sequence<int, Ns...>)
{
  (maybeGivePart<Ns>(entity, i), ...);
  entity.addComponent<Part<COMMON>>();
}

// Toggles TPart on and off across the entities, twice a round so a round
// adds and removes it once each: the best round's ns per change.
template <typename TPart>
double timeToggles(std::vector<Entity>& entities, int rounds)
{
  return bestNs(rounds,
                1,
                2 * entities.size(),
                [&]
                {
                  for (int pass = 0; pass < 2; ++pass)
                    for (Entity& entity : entities)
                    {
                      if (entity.hasComponent<TPart>())
                        entity.removeComponent<TPart>();
                      else
                        entity.addComponent<TPart>();
                    }

                  return uint64_t{0};
                });
}

// The hierarchy's costs (H1): setParent, a walk over a parent's children, a
// walk below a root, and destroying parents with their children.
void benchHierarchy(int count)
{
  const int parents = count / (CHILDREN + 1);
  Forest forest(parents);
  const int repeats = std::max(1, 50000 / count);

  record("hier-children-8",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                static_cast<std::size_t>(parents) * CHILDREN,
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& parent : forest.parents)
                    for (const Entity& child : hierarchy::childrenOf(parent))
                      sum += child.getId();

                  return sum;
                }));
  record("hier-descendants",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                static_cast<std::size_t>(parents) * CHILDREN,
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& parent : forest.parents)
                    for (const Entity& below : hierarchy::descendants(parent))
                      sum += below.getId();

                  return sum;
                }));

  // Each child moves to the next parent and back: two setParent calls.
  std::vector<Entity> children;
  children.reserve(static_cast<std::size_t>(parents) * CHILDREN);

  for (const Entity& parent : forest.parents)
    for (const Entity& child : hierarchy::childrenOf(parent))
      children.push_back(child);

  record(
      "hier-setParent",
      count,
      bestNs(BEST_OF_ROUNDS / 10,
             1,
             2 * children.size(),
             [&]
             {
               for (std::size_t i = 0; i < children.size(); ++i)
                 hierarchy::setParent(
                     children[i], forest.parents[(i / CHILDREN + 1) % parents]);

               for (std::size_t i = 0; i < children.size(); ++i)
                 hierarchy::setParent(
                     children[i], forest.parents[i / CHILDREN]);

               return uint64_t{0};
             }));
}

// A target with CHILDREN sources of each relationship, to destroy before a
// timed flush so it measures a warmed registry.
Entity warm(Registry& reg)
{
  const Entity target = reg.createEntity();

  for (int c = 0; c < CHILDREN; ++c)
  {
    reg.createEntity().addRelation<BenchLink>(target);
    reg.createEntity().addRelation<BenchOwned>(target);
  }

  return target;
}

// The best of `rounds` timings of destroying what `make` makes in a fresh
// registry and flushing, in ns per entity `make` returns.
template <typename TMake>
double timeDestroys(int rounds, TMake&& make)
{
  double best = std::numeric_limits<double>::max();
  std::size_t destroyed = 1;

  for (int r = 0; r < rounds; ++r)
  {
    Registry reg;
    const std::vector<Entity> doomed = make(reg);
    reg.flushEntities();
    destroyed = std::max<std::size_t>(1, doomed.size());
    const auto start = std::chrono::steady_clock::now();

    for (const Entity& entity : doomed)
      reg.destroyEntity(entity);

    reg.flushEntities();
    const auto end = std::chrono::steady_clock::now();
    best = std::min(
        best, std::chrono::duration<double, std::nano>(end - start).count());
  }

  return best / static_cast<double>(destroyed);
}

// What a flush costs per destroyed entity: plain ones (R7), and parents
// taking their children with them (H1).
void benchDestroys()
{
  constexpr int DOOMED = 1000;
  constexpr int ROUNDS = 30;

  record("flush-destroy-plain",
         DOOMED,
         timeDestroys(ROUNDS,
                      [](Registry& reg)
                      {
                        std::vector<Entity> made;

                        for (int i = 0; i < 2 * DOOMED; ++i)
                          made.push_back(
                              reg.createEntity().addComponent<BenchA>());

                        made.resize(DOOMED);
                        return made;
                      }));
  record("hier-destroy-children",
         DOOMED,
         timeDestroys(ROUNDS,
                      [](Registry& reg)
                      {
                        std::vector<Entity> parents;

                        for (int p = 0; p < DOOMED / CHILDREN; ++p)
                        {
                          parents.push_back(reg.createEntity());

                          for (int c = 0; c < CHILDREN; ++c)
                            hierarchy::setParent(
                                reg.createEntity(), parents.back());
                        }

                        return parents;
                      }));
}

// Who points at an entity, found the way a game would before relationships:
// a pass over the holders comparing an entity field (R6's "today").
void benchScan()
{
  Registry reg;
  std::vector<Entity> targets;

  for (int i = 0; i < ENTITIES; ++i)
    targets.push_back(reg.createEntity());

  for (int i = 0; i < ENTITIES; ++i)
    reg.createEntity().addComponent<BenchHolder>(
        BenchHolder{targets[(i * 7) % ENTITIES]});

  reg.flushEntities();
  const QueryView<const BenchHolder> holders = reg.query<const BenchHolder>();
  record("scan-entity-field",
         ENTITIES,
         bestNs(BEST_OF_ROUNDS / 10,
                1,
                targets.size() / 16,
                [&]
                {
                  uint64_t sum = 0;

                  for (std::size_t t = 0; t < targets.size(); t += 16)
                    for (auto [holder, held] : holders)
                      if (held.to == targets[t])
                      {
                        sum += holder.getId();
                        break;
                      }

                  return sum;
                }));
}

// A tag added and removed on every entity of a registry no list or system
// names it in, for R4's comparison.
void benchTagToggles()
{
  Registry reg;
  std::vector<Entity> entities;

  for (int i = 0; i < ENTITIES; ++i)
    entities.push_back(reg.createEntity());

  reg.flushEntities();
  timeToggles<BenchTag>(entities, 1);
  record("tag-toggle-plain", ENTITIES, timeToggles<BenchTag>(entities, 20));
}

// A relationship's reads (R1-R3): its target read on a hit and a miss, as
// getComponent's are, and a row binding the target, as rows-1 binds one
// component; and a walk over a target's 8 sources, laid out as
// hier-children-8's children are.
void benchRelationReads(int count)
{
  World world(count);
  Registry& reg = world.reg;
  const int repeats = std::max(1, 50000 / count);

  for (std::size_t i = 0; i < world.withB.size(); ++i)
  {
    const Entity& target = world.withoutB[i % world.withoutB.size()];
    world.withB[i].addRelation<BenchLink>(target);
    world.withB[i].addComponent<BenchHolder>(BenchHolder{target});
  }

  reg.flushEntities();

  // What a target read adds to a component read: a handle made for a
  // scattered id (R1's yardstick).
  record(
      "getEntity-scattered",
      count,
      bestNs(BEST_OF_ROUNDS,
             repeats,
             world.withB.size(),
             [&]
             {
               uint64_t sum = 0;

               for (std::size_t i = 0; i < world.withB.size(); ++i)
                 sum +=
                     reg.getEntity(
                            world.withoutB[i % world.withoutB.size()].getId())
                         .getGeneration();

               return sum;
             }));

  // A row reading an entity field, the link a relationship replaces (R3's
  // yardstick).
  const QueryView<const BenchHolder> holders = reg.query<const BenchHolder>();
  record("rows-entity-field",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                holders.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (auto [entity, held] : holders)
                    sum += held.to.getId();

                  return sum;
                }));
  record("target-hit",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.withB.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.withB)
                    sum += entity.target<BenchLink>().getId();

                  return sum;
                }));
  record("target-miss",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                world.withoutB.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : world.withoutB)
                    sum += entity.target<BenchLink>().isValid() ? 1 : 0;

                  return sum;
                }));

  // R's rows (both ends: the sources and their one target), each reading its
  // target from the links.
  const QueryView<BenchLink> linked = reg.query<BenchLink>();
  record("rows-target",
         count,
         bestNs(BEST_OF_ROUNDS,
                repeats,
                linked.size(),
                [&]
                {
                  uint64_t sum = 0;

                  for (const Entity& entity : linked)
                    sum += entity.target<BenchLink>().getId();

                  return sum;
                }));

  // Targets and their sources made as a Forest's parents and children are.
  const int targets = count / (CHILDREN + 1);
  Registry links;
  std::vector<Entity> held;
  held.reserve(targets);

  for (int t = 0; t < targets; ++t)
  {
    held.push_back(links.createEntity());

    for (int c = 0; c < CHILDREN; ++c)
      links.createEntity().addRelation<BenchLink>(held.back());
  }

  links.flushEntities();
  record(
      "sources-8",
      count,
      bestNs(BEST_OF_ROUNDS,
             repeats,
             static_cast<std::size_t>(targets) * CHILDREN,
             [&]
             {
               uint64_t sum = 0;

               for (const Entity& target : held)
                 for (const EntityView& source : target.relations<BenchLink>())
                   sum += source.getId();

               return sum;
             }));
}

// Adds then removes the relationship on every entity, each to its target in
// `targets`, `rounds` times: the best round's ns per add and per remove.
std::pair<double, double> timeRelations(const std::vector<Entity>& sources,
                                        const std::vector<Entity>& targets,
                                        int rounds)
{
  double add = std::numeric_limits<double>::max();
  double remove = add;

  for (int r = 0; r < rounds; ++r)
  {
    auto start = std::chrono::steady_clock::now();

    for (std::size_t i = 0; i < sources.size(); ++i)
      sources[i].addRelation<BenchLink>(targets[i % targets.size()]);

    auto end = std::chrono::steady_clock::now();
    add = std::min(
        add, std::chrono::duration<double, std::nano>(end - start).count());
    start = std::chrono::steady_clock::now();

    for (const Entity& source : sources)
      source.removeRelation<BenchLink>();

    end = std::chrono::steady_clock::now();
    remove = std::min(
        remove, std::chrono::duration<double, std::nano>(end - start).count());
  }

  const auto made =
      static_cast<double>(std::max<std::size_t>(1, sources.size()));
  return {add / made, remove / made};
}

// A relationship's changes (R4, R5): adds and removes in a registry no list
// names it in, as tag-toggle-plain toggles a tag, and retargets.
void benchRelationChanges()
{
  Registry reg;
  std::vector<Entity> sources;
  std::vector<Entity> targets;

  for (int i = 0; i < ENTITIES; ++i)
    (i % 2 == 0 ? sources : targets).push_back(reg.createEntity());

  reg.flushEntities();
  timeRelations(sources, targets, 1);
  const auto [add, remove] = timeRelations(sources, targets, 20);
  record("relation-add-plain", ENTITIES, add);
  record("relation-remove-plain", ENTITIES, remove);

  for (std::size_t i = 0; i < sources.size(); ++i)
    sources[i].addRelation<BenchLink>(targets[i]);

  // Each source to the next target and back: two retargets.
  record("relation-retarget",
         ENTITIES,
         bestNs(20,
                1,
                2 * sources.size(),
                [&]
                {
                  for (std::size_t i = 0; i < sources.size(); ++i)
                    sources[i].addRelation<BenchLink>(
                        targets[(i + 1) % targets.size()]);

                  for (std::size_t i = 0; i < sources.size(); ++i)
                    sources[i].addRelation<BenchLink>(targets[i]);

                  return uint64_t{0};
                }));
}

// Who points at an entity, through the relationship's links (R6), against
// benchScan()'s pass over the holders.
void benchSourceOf()
{
  Registry reg;
  std::vector<Entity> targets;

  for (int i = 0; i < ENTITIES; ++i)
    targets.push_back(reg.createEntity());

  for (int i = 0; i < ENTITIES; ++i)
    reg.createEntity().addRelation<BenchLink>(targets[(i * 7) % ENTITIES]);

  reg.flushEntities();
  record("sourceOf",
         ENTITIES,
         bestNs(BEST_OF_ROUNDS / 10,
                1,
                targets.size() / 16,
                [&]
                {
                  uint64_t sum = 0;

                  // Each target has one source: its walk's first entity.
                  for (std::size_t t = 0; t < targets.size(); t += 16)
                    sum += (*targets[t].relations<BenchLink>().begin()).getId();

                  return sum;
                }));
}

// Destroying (R7, R8): plain entities in a registry with relationships in
// use, and targets with 8 sources each, under the remove and delete policies.
void benchRelationDestroys()
{
  constexpr int DOOMED = 1000;
  constexpr int ROUNDS = 30;

  record("flush-destroy-related",
         DOOMED,
         timeDestroys(
             ROUNDS,
             [](Registry& reg)
             {
               std::vector<Entity> made;

               for (int i = 0; i < 2 * DOOMED; ++i)
                 made.push_back(reg.createEntity().addComponent<BenchA>());

               // Relationships in use elsewhere in the registry.
               made[DOOMED].addRelation<BenchLink>(made[DOOMED + 1]);
               made[DOOMED + 2].addRelation<BenchOwned>(made[DOOMED + 3]);
               made.resize(DOOMED);
               return made;
             }));
  record(
      "destroy-target-remove",
      DOOMED,
      timeDestroys(ROUNDS,
                   [](Registry& reg)
                   {
                     std::vector<Entity> held;

                     for (int t = 0; t < DOOMED / CHILDREN; ++t)
                     {
                       held.push_back(reg.createEntity());

                       for (int c = 0; c < CHILDREN; ++c)
                         reg.createEntity().addRelation<BenchLink>(held.back());
                     }

                     // One flushed before the timing, so the registry's reused
                     // buffers are grown.
                     reg.destroyEntity(warm(reg));
                     return held;
                   }));
  record("destroy-target-delete",
         DOOMED,
         timeDestroys(ROUNDS,
                      [](Registry& reg)
                      {
                        std::vector<Entity> held;

                        for (int t = 0; t < DOOMED / CHILDREN; ++t)
                        {
                          held.push_back(reg.createEntity());

                          for (int c = 0; c < CHILDREN; ++c)
                            reg.createEntity().addRelation<BenchOwned>(
                                held.back());
                        }

                        // One flushed before the timing, so the registry's
                        // reused buffers are grown.
                        reg.destroyEntity(warm(reg));
                        return held;
                      }));
}

// The memory a relationship type's links take (M), with 100, 1,000 and
// 10,000 sources spread evenly over 20,000 ids: printed in bytes.
void benchRelationMemory()
{
  constexpr int IDS = 20000;

  for (const int sources : {100, 1000, 10000})
  {
    Registry reg;
    std::vector<Entity> made;
    made.reserve(IDS);

    for (int i = 0; i < IDS; ++i)
      made.push_back(reg.createEntity());

    const int step = IDS / sources;

    for (int i = 0; i < sources; ++i)
      made[i * step].addRelation<BenchLink>(made[(i * step + 1) % IDS]);

    const RelationTable* table = reg.relationTable(
        static_cast<std::size_t>(Component<BenchLink>::getId()));
    record("relation-bytes",
           sources,
           table ? static_cast<double>(table->links.bytes()) : 0.0);
  }
}

// An earlier run's results, from the file SFS_BENCH_BASELINE names (none:
// empty).
Results readBaseline()
{
  Results baseline;
  const char* path = std::getenv("SFS_BENCH_BASELINE");

  if (!path || !*path)
    return baseline;

  std::ifstream file(path);
  std::string line;

  while (std::getline(file, line))
  {
    std::istringstream words(line);
    std::string tag;
    std::string name;
    int entities = 0;
    double ns = 0.0;

    if (words >> tag >> name >> entities >> ns && tag == "bench")
      baseline[{name, entities}] = ns;
  }

  if (baseline.empty())
    std::printf("  no results read from %s\n", path);

  return baseline;
}

// One gate, `now` at most `limit`: printed, and checked when both are known.
void gate(const std::string& what, int entities, double now, double limit)
{
  if (now <= 0.0 || limit <= 0.0)
  {
    std::printf("  gate %-56s %6d: not measured\n", what.c_str(), entities);
    return;
  }

  const bool met = now <= limit;
  std::printf("  gate %-56s %6d: %.3f against %.3f: %s\n",
              what.c_str(),
              entities,
              now,
              limit,
              met ? "met" : "MISSED");
  CHECK(met);
}

double resultOf(const Results& results, const std::string& name, int entities)
{
  const auto found = results.find({name, entities});
  return found == results.end() ? 0.0 : found->second;
}

// The entity API's speed gates (docs/core/ecs/index.md), against an earlier
// run's results where they compare with it.
void checkGates(const Results& before)
{
  if (before.empty())
  {
    std::printf("  no baseline (SFS_BENCH_BASELINE): gates not checked\n");
    return;
  }

  const Results& now = g_results;

  for (const int count : {2000, 50000})
  {
    const double vector = resultOf(now, "entity-loop-vector", count);
    const double view = resultOf(now, "entity-loop-view", count);
    gate("1 entity-only loop, view <= vector + 3%", count, view, vector * 1.03);
    gate("1 entity-only loop, view >= vector - 3%", count, vector * 0.97, view);
    gate("6 component-1 <= rows-1 + 5%",
         count,
         resultOf(now, "component-1", count),
         1.05 * resultOf(now, "rows-1", count));

    for (const std::string width : {"2", "3"})
    {
      const double rows = resultOf(now, "rows-" + width, count);
      gate("6 components-" + width + " <= rows-" + width + " + 5%",
           count,
           resultOf(now, "components-" + width, count),
           1.05 * rows);
      gate("2 rows-" + width + " <= 0.6 x today's getComponent loop",
           count,
           rows,
           0.6 * resultOf(before, "getComponent-loop-" + width, count));
      gate("2 rows-" + width + " <= the finder loop",
           count,
           rows,
           resultOf(now, "finder-loop-" + width, count));
    }

    gate("3 getComponent hit <= today's",
         count,
         resultOf(now, "getComponent-hit", count),
         resultOf(before, "getComponent-hit", count));
    gate("3 getComponent miss <= today's hasComponent miss + 10%",
         count,
         resultOf(now, "getComponent-miss", count),
         1.10 * resultOf(before, "hasComponent-miss", count));
    gate("4 isValid() <= 0.5 x today's isValid() && isAlive()",
         count,
         resultOf(now, "isValid", count),
         0.5 * resultOf(before, "isValid-and-isAlive", count));
  }

  // Relationships (docs/core/relationships), against this run's cases they
  // compare with, and the hierarchy's links against the run before them. The
  // relationship gates are set from measurements with headroom (about 15%):
  // a target read makes the target's handle, which a component read doesn't;
  // a row reads its target through the links, as a lone read does; a paged
  // hop costs more than a dense one; and an add or remove settles both ends'
  // bits (R's, Targeted<R> and InRelation<R>, each end in one change).
  for (const int count : {2000, 50000})
  {
    gate("R1 target hit <= getComponent hit + a handle made + 10%",
         count,
         resultOf(now, "target-hit", count),
         1.10 * (resultOf(now, "getComponent-hit", count) +
                 resultOf(now, "getEntity-scattered", count)));
    gate("R1 target miss <= getComponent miss + 10%",
         count,
         resultOf(now, "target-miss", count),
         1.10 * resultOf(now, "getComponent-miss", count));
    gate("R2 relations, 8 sources <= 2.1 x childrenOf, 8 children",
         count,
         resultOf(now, "sources-8", count),
         2.1 * resultOf(now, "hier-children-8", count));
    gate("R3 rows reading the target <= a lone target read + 10%",
         count,
         resultOf(now, "rows-target", count),
         1.10 * resultOf(now, "target-hit", count));

    for (const std::string hier :
         {"hier-children-8", "hier-descendants", "hier-setParent"})
      gate("H1 " + hier + " <= before + 3%",
           count,
           resultOf(now, hier, count),
           1.03 * resultOf(before, hier, count));
  }

  const double add = resultOf(now, "relation-add-plain", ENTITIES);
  const double remove = resultOf(now, "relation-remove-plain", ENTITIES);
  gate("R4 add + remove <= 6.5 x a tag's",
       ENTITIES,
       add + remove,
       6.5 * 2.0 * resultOf(now, "tag-toggle-plain", ENTITIES));
  gate("R4 add + remove, 120 lists <= 6.5 x a change's",
       ENTITIES,
       resultOf(now, "relation-toggle-many", ENTITIES),
       6.5 * resultOf(now, "change-named-by-none", ENTITIES));
  // A retarget is a removal and an addition, each with its hooks.
  gate("R5 retarget <= (add + remove) + 10%",
       ENTITIES,
       resultOf(now, "relation-retarget", ENTITIES),
       1.10 * (add + remove));
  const double scan = resultOf(now, "scan-entity-field", ENTITIES);
  const double sourceOf = resultOf(now, "sourceOf", ENTITIES);
  std::printf("  R6 sourceOf is %.0fx faster than the scan\n",
              sourceOf > 0.0 ? scan / sourceOf : 0.0);
  gate("R6 sourceOf <= the scan / 50", ENTITIES, sourceOf, scan / 50.0);
  gate("R7 flush, relationships in use <= before + 3%",
       1000,
       resultOf(now, "flush-destroy-related", 1000),
       1.03 * resultOf(before, "flush-destroy-plain", 1000));
  gate("R7 flush, none in use <= before + 3%",
       1000,
       resultOf(now, "flush-destroy-plain", 1000),
       1.03 * resultOf(before, "flush-destroy-plain", 1000));
  // Per target: its own destroy, and each of its 8 sources' removal (or
  // destroy).
  const double plain = resultOf(now, "flush-destroy-plain", 1000);
  gate("R8 a target, 8 sources, remove <= its destroy + 8 removes + 10%",
       1000,
       resultOf(now, "destroy-target-remove", 1000),
       1.10 * (plain + CHILDREN * remove));
  gate("R8 a target, 8 sources, delete <= 9 destroys + 50%",
       1000,
       resultOf(now, "destroy-target-delete", 1000),
       1.50 * (CHILDREN + 1) * plain);
  gate("H1 hier-destroy-children <= before + 3%",
       1000,
       resultOf(now, "hier-destroy-children", 1000),
       1.03 * resultOf(before, "hier-destroy-children", 1000));

  // Only an upper bound: the smaller handle makes list inserts and erases
  // cheaper, so changes may well get faster.
  for (const std::string kind :
       {"change-named-by-none", "change-named-by-few", "change-named-by-many"})
    gate("5 " + kind + " <= today's + 5%",
         ENTITIES,
         resultOf(now, kind, ENTITIES),
         resultOf(before, kind, ENTITIES) * 1.05);
}

} // namespace

int main()
{
  const Results baseline = readBaseline();

  TEST("lookups and loops should cost no more than their fetches")
  {
    for (int pass = 0; pass < PASSES; ++pass)
    {
      benchLookups(2000);
      benchLookups(50000);
    }
  }

  TEST("one component change should cost little with many lists and systems")
  {
    for (int pass = 0; pass < PASSES; ++pass)
    {
      Registry reg;
      std::set<const std::vector<Entity>*> lists;
      askForLists(reg, lists, std::make_integer_sequence<int, LISTS>());
      addSystems(reg, std::make_integer_sequence<int, SYSTEMS>());
      std::vector<Entity> entities;
      entities.reserve(ENTITIES);

      for (int i = 0; i < ENTITIES; ++i)
      {
        entities.push_back(reg.createEntity());
        giveParts(entities.back(), i, std::make_integer_sequence<int, TYPES>());
      }

      reg.flushEntities();

      constexpr int ROUNDS = 20;
      // Warm up, then time each kind.
      timeToggles<Part<UNNAMED>>(entities, 1);
      record("change-named-by-none",
             ENTITIES,
             timeToggles<Part<UNNAMED>>(entities, ROUNDS));
      record("change-named-by-few",
             ENTITIES,
             timeToggles<Part<RARE>>(entities, ROUNDS));
      record("change-named-by-many",
             ENTITIES,
             timeToggles<Part<COMMON>>(entities, ROUNDS));

      // A relationship no list names, between the entities' halves.
      std::vector<Entity> sources(
          entities.begin(), entities.begin() + ENTITIES / 2);
      std::vector<Entity> targets(
          entities.begin() + ENTITIES / 2, entities.end());
      timeRelations(sources, targets, 1);
      const auto [add, remove] = timeRelations(sources, targets, ROUNDS);
      record("relation-toggle-many", ENTITIES, (add + remove) / 2.0);

      if (pass == 0)
        std::printf("  %zu lists, %d systems, %d entities\n",
                    lists.size(),
                    SYSTEMS,
                    ENTITIES);

      // Every entity has COMMON again (an even number of passes).
      CHECK((reg.query<Part<COMMON>>().size() == ENTITIES));
      CHECK((reg.query<Part<UNNAMED>>().empty()));
      CHECK((reg.query<Part<RARE>>().empty()));
    }
  }

  TEST("the hierarchy's links should cost what they did")
  {
    for (int pass = 0; pass < PASSES; ++pass)
    {
      benchHierarchy(2000);
      benchHierarchy(50000);
      benchDestroys();
      benchScan();
      benchTagToggles();
    }
  }

  TEST("relationships should cost what their gates allow")
  {
    // Without this file's codegen traits, BenchOwned would run as a
    // remove-policy type: the cases would measure the wrong thing.
    if (!detail::IS_RELATION<BenchOwned>)
    {
      std::printf("  no codegen traits: relationship benches skipped\n");
      break;
    }

    for (int pass = 0; pass < PASSES; ++pass)
    {
      benchRelationReads(2000);
      benchRelationReads(50000);
      benchRelationChanges();
      benchSourceOf();
      benchRelationDestroys();
    }

    benchRelationMemory();
  }

  printResults();
  TEST("the entity API should meet its speed gates") { checkGates(baseline); }

  return testing::report("ecsBenchTests");
}
