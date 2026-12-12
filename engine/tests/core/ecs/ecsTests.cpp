#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/allocationMetrics.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/errorDialog.h"
#include "engine/core/util/fatalError.h"

#include <algorithm>
#include <csignal>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(__linux__)
  #include <sys/wait.h>
  #include <unistd.h>
#endif

using namespace sfs;

namespace
{
struct Position
{
  float x = 0.0f;
  float y = 0.0f;
};
struct Velocity
{
  float dx = 0.0f;
  float dy = 0.0f;
};
struct Health
{
  int hp = 100;
};
struct Enemy
{
}; // data-free tag
struct Hidden
{
};
// Used only by the matches test, so matches is the first to see it.
struct FirstSeenByMatches
{
};

// Runs `body`, which should stop with a FatalError; its message, or empty if
// it didn't.
template <typename Body>
std::string fatalMessage(Body&& body)
{
  try
  {
    body();
  }
  catch (const FatalError& error)
  {
    return error.what();
  }
  return {};
}

template <int N>
struct Numbered
{
  int value = N;
};

// Every Numbered<0>..Numbered<N-1> registers a component type.
template <int... Ns>
void registerNumbered(std::integer_sequence<int, Ns...>)
{
  (Component<Numbered<Ns>>::getId(), ...);
}

// A system type per N, for registries with many kinds of system.
template <int N>
class NumberedSystem : public System
{
};

// Adds a NumberedSystem<N> for each N to `reg`, in order, noting each.
template <int... Ns>
void addNumberedSystems(Registry& reg,
                        std::vector<System*>& added,
                        std::integer_sequence<int, Ns...>)
{
  (added.push_back(&reg.addSystem<NumberedSystem<Ns>>()), ...);
}

// Whether `reg` finds each NumberedSystem<N> as the one added for it.
template <int... Ns>
bool findsNumberedSystems(const Registry& reg,
                          const std::vector<System*>& added,
                          std::integer_sequence<int, Ns...>)
{
  return ((reg.tryGetSystem<NumberedSystem<Ns>>() == added[Ns]) && ...);
}

// Interested in entities that have both Position and Velocity.
class MovementSystem : public System
{
public:
  int created = 0;

protected:
  void create() override
  {
    registerComponent<Position>();
    registerComponent<Velocity>();
    ++created;
  }
};

// Works on movers and observes everything with Health, recording each hook
// and callback as "added"/"removed" lists of (entity id, which: 0 the movers,
// 1 the Health observer), in the order they ran.
class WatchingSystem : public System
{
public:
  std::vector<std::pair<Entity::EntityId, int>> added, removed;
  // Whether a leaving entity still had Position as it left.
  std::vector<bool> leftWithPosition;
  // Every hook and callback, across systems, in the order they ran.
  std::vector<std::string>* log = nullptr;
  std::string name = "watching";

protected:
  void create() override
  {
    registerComponent<Position>();
    registerComponent<Velocity>();
    observe<Health>([this](const Entity& entity) { joined(entity, 1); },
                    [this](const Entity& entity) { left(entity, 1); });
  }
  void onEntityAdded(const Entity& entity) override { joined(entity, 0); }
  void onEntityRemoved(const Entity& entity) override { left(entity, 0); }

private:
  void joined(const Entity& entity, int which)
  {
    added.emplace_back(entity.getId(), which);

    if (log)
      log->push_back(name + "+" + std::to_string(which));
  }
  void left(const Entity& entity, int which)
  {
    removed.emplace_back(entity.getId(), which);
    leftWithPosition.push_back(entity.hasComponent<Position>());

    if (log)
      log->push_back(name + "-" + std::to_string(which));
  }
};

// Whether `list` holds `entity`.
bool lists(const std::vector<Entity>& list, const Entity& entity)
{
  return std::find(list.begin(), list.end(), entity) != list.end();
}

// Observes Health only, with no leave callback, and checks, as each joins,
// that every list it should be in (its Health, and the movers when it moves)
// already holds it.
class HealthCounter : public System
{
public:
  int joined = 0;
  bool listedWhenTold = true;
  std::vector<std::string>* log = nullptr;

protected:
  void create() override
  {
    observe<Health>(
        [this](const Entity& entity)
        {
          ++joined;
          listedWhenTold =
              listedWhenTold && lists(registry->query<Health>(), entity) &&
              (!entity.hasComponent<Velocity>() ||
               lists(registry->query<Position, Velocity>(), entity));

          if (log)
            log->push_back("counter+");
        });
  }
};

// Works on visible positioned entities (Position, Excluding Hidden) and
// observes those with Velocity or Health, recording each hook and callback as
// (entity id, which: 0 its entities, 1 the observer), and whether a leaving
// entity had Hidden as it left.
class VisibleSystem : public System
{
public:
  std::vector<std::pair<Entity::EntityId, int>> added, removed;
  std::vector<bool> leftHidden;

protected:
  void create() override
  {
    registerComponent<Position>();
    registerComponent<Excluding<Hidden>>();
    observe<Any<Velocity, Health>>(
        [this](const Entity& entity) { added.emplace_back(entity.getId(), 1); },
        [this](const Entity& entity) { left(entity, 1); });
  }
  void onEntityAdded(const Entity& entity) override
  {
    added.emplace_back(entity.getId(), 0);
  }
  void onEntityRemoved(const Entity& entity) override { left(entity, 0); }

private:
  void left(const Entity& entity, int which)
  {
    removed.emplace_back(entity.getId(), which);
    leftHidden.push_back(entity.hasComponent<Hidden>());
  }
};

// Registers two Any groups: the second should be ignored.
class TwoAnySystem : public System
{
protected:
  void create() override
  {
    registerComponent<Any<Velocity, Health>>();
    registerComponent<Any<Enemy, Hidden>>();
  }
};

// VisibleSystem's terms, each list named once with Query.
class NamedQuerySystem : public System
{
public:
  using Visible = Query<Position, Excluding<Hidden>>;
  using Moving = Query<Any<Velocity, Health>>;
  int observed = 0;

protected:
  void create() override
  {
    registerComponent<Visible>();
    observe<Moving>([this](const Entity&) { ++observed; });
  }
};

// Registers an Any group, then a Query list holding another Any group and a
// component: only the second Any group should be ignored.
class QueryAnySystem : public System
{
protected:
  void create() override
  {
    registerComponent<Any<Velocity, Health>>();
    registerComponent<Query<Position, Any<Enemy, Hidden>>>();
  }
};

// Works on positioned enemies, requiring Enemy through a With group (a Query
// list it registers and goes through), and observes those with a With group
// alone.
class WithSystem : public System
{
public:
  using Entities = Query<Position, With<Enemy>>;
  int observed = 0;

protected:
  void create() override
  {
    registerComponent<Entities>();
    observe<With<Velocity>, Excluding<Hidden>>([this](const Entity&)
                                               { ++observed; });
  }
};

// Works on entities without Hidden and observes those with it, logging each
// hook and callback in the order they ran ("shown+", "shown-", "hidden+",
// "hidden-").
class HiddenWatcher : public System
{
public:
  std::vector<std::string> log;

protected:
  void create() override
  {
    registerComponent<Excluding<Hidden>>();
    observe<Hidden>([this](const Entity&) { log.push_back("hidden+"); },
                    [this](const Entity&) { log.push_back("hidden-"); });
  }
  void onEntityAdded(const Entity&) override { log.push_back("shown+"); }
  void onEntityRemoved(const Entity&) override { log.push_back("shown-"); }
};

// Collects the errors logged while it lives (the log's repeat folding is reset
// first, so a message logged by an earlier test still reaches it).
struct ErrorLog
{
  std::vector<std::string> errors;
  Logger::SinkId sink;

  ErrorLog()
  {
    Logger::flush();
    sink = Logger::addSink(
        [this](Logger::Level level, const std::string& message)
        {
          if (level == Logger::Level::Error)
            errors.push_back(message);
        });
  }
  ~ErrorLog()
  {
    Logger::removeSink(sink);
    Logger::flush();
  }
  ErrorLog(const ErrorLog&) = delete;
  ErrorLog& operator=(const ErrorLog&) = delete;

  // Whether the error `index` (default: the last) says `part`.
  bool says(std::string_view part, std::size_t index = ~std::size_t{0}) const
  {
    if (errors.empty())
      return false;

    const std::string& error =
        errors[index < errors.size() ? index : errors.size() - 1];
    return error.find(part) != std::string::npos;
  }
};

// A component one call site looks up: each call is the same expect site.
bool expectHealth(const Entity& entity)
{
  return expect(entity.getComponent<Health>(), entity);
}

// The canonical signature of a query's terms.
template <typename... TTerms>
QuerySignature signatureOf()
{
  return detail::makeQuerySignature<TTerms...>();
}

// Works on Health, noting what a leaving entity's lookups gave.
class HealthLeaving : public System
{
public:
  bool hadBit = true;
  Health* leaving = nullptr;
  int hp = -1;

protected:
  void create() override { registerComponent<Health>(); }
  void onEntityRemoved(const Entity& entity) override
  {
    hadBit = entity.hasComponent<Health>();
    leaving = entity.getComponent<Health>();
    hp = leaving ? leaving->hp : -1;
  }
};

// Names its terms once and registers them as one alias.
class AliasSystem : public System
{
public:
  using Entities = Query<Position, Velocity, Excluding<Hidden>>;

protected:
  void create() override { registerComponent<Entities>(); }
};

// Registers a const term, which is the plain component.
class ConstSystem : public System
{
protected:
  void create() override { registerComponent<const Velocity>(); }
};

// Works on positioned entities with either Velocity or Health.
class EitherSystem : public System
{
protected:
  void create() override
  {
    registerComponent<Position>();
    registerComponent<Any<Velocity, Health>>();
  }
};

// Only presents: counts its create()s.
class PresentingSystem : public System
{
public:
  bool presentation() const override { return true; }

  int created = 0;

protected:
  void create() override { ++created; }
};

// The ids in `list`, in its order.
std::vector<Entity::EntityId> idsOf(const std::vector<Entity>& list)
{
  std::vector<Entity::EntityId> ids;
  ids.reserve(list.size());

  for (const Entity& entity : list)
    ids.push_back(entity.getId());

  return ids;
}

} // namespace

int main()
{
  TEST("a default-constructed entity should be invalid")
  {
    Entity none;
    CHECK(!none.isValid());
    CHECK(!static_cast<bool>(none));
    CHECK(none.getId() == Entity::INVALID_ID);
  }

  TEST("createEntity should return unique, live entities")
  {
    Registry reg;
    Entity a = reg.createEntity();
    Entity b = reg.createEntity();
    CHECK(a.isValid());
    CHECK(b.isValid());
    CHECK(static_cast<bool>(a));
    CHECK(a.getId() != b.getId());
    CHECK(a.getDebugId() != b.getDebugId());
    CHECK(a != b);
  }

  TEST("a pool should store, fetch, and remove elements")
  {
    Pool<int> pool;
    CHECK(pool.isEmpty());
    pool.set(2, 42); // grows to hold index 2
    CHECK(pool.getSize() == 3);
    CHECK(pool.has(2));
    CHECK(!pool.has(0));
    CHECK(pool.get(2) == 42);
    CHECK(pool[2] == 42);

    // remove(size_t) clears by index; the cast is needed because a bare int
    // binds to remove(const T&) (the by-value overload) instead.
    pool.remove(static_cast<std::size_t>(2));
    CHECK(!pool.has(2));

    pool.set(0, 7);
    CHECK(pool.has(0));
    pool.remove(7); // remove(const T&) clears the slot holding that value
    CHECK(!pool.has(0));

    pool.clear();
    CHECK(pool.isEmpty());
  }

  TEST("an entity should add, read, mutate, and remove components")
  {
    Registry reg;
    Entity e = reg.createEntity();
    CHECK(!e.hasComponent<Position>());

    e.addComponent<Position>(Position{1.0f, 2.0f});
    e.addComponent<Velocity>(Velocity{3.0f, 4.0f});
    CHECK(e.hasComponent<Position>());
    CHECK(e.hasComponent<Velocity>());
    CHECK(!e.hasComponent<Health>());

    CHECK(testing::approx(e.getComponent<Position>()->x, 1.0f));
    CHECK(testing::approx(e.getComponent<Velocity>()->dy, 4.0f));

    e.getComponent<Position>()->x =
        9.0f; // mutation through the reference persists
    CHECK(testing::approx(e.getComponent<Position>()->x, 9.0f));

    e.removeComponent<Position>();
    CHECK(!e.hasComponent<Position>());
    CHECK(e.hasComponent<Velocity>());
  }

  TEST("components should be independent per entity")
  {
    Registry reg;
    Entity a = reg.createEntity();
    Entity b = reg.createEntity();
    a.addComponent<Health>(Health{30});
    b.addComponent<Health>(Health{70});
    CHECK(a.getComponent<Health>()->hp == 30);
    CHECK(b.getComponent<Health>()->hp == 70);
  }

  TEST("addTag should attach a marker component")
  {
    Registry reg;
    Entity e = reg.createEntity();
    e.addTag<Enemy>();
    CHECK(e.hasComponent<Enemy>());
  }

  TEST("query should match entities having all requested components")
  {
    Registry reg;
    Entity moving = reg.createEntity();
    moving.addComponent<Position>();
    moving.addComponent<Velocity>();

    Entity still = reg.createEntity();
    still.addComponent<Position>();

    Entity hurt = reg.createEntity();
    hurt.addComponent<Health>();

    reg.flushEntities();
    CHECK(reg.query<Position>().size() == 2);           // moving + still
    CHECK(reg.query<Position, Velocity>().size() == 1); // moving only
    CHECK(reg.query<Health>().size() == 1);
    CHECK(reg.query<Velocity, Health>().empty());
  }

  TEST("destroying an entity should bump the generation and reuse its id")
  {
    Registry reg;
    Entity a = reg.createEntity();
    const Entity::EntityId aid = a.getId();
    const uint32_t gen = a.getGeneration();

    reg.destroyEntity(a);
    CHECK(a.isValid()); // deferred: alive until flush
    reg.flushEntities();
    CHECK(!a.isValid());
    CHECK(!reg.isValid(a));

    Entity b = reg.createEntity();
    CHECK(b.getId() == aid);             // id reused
    CHECK(b.getGeneration() == gen + 1); // with a bumped generation
    CHECK(!reg.isValid(a));              // stale handle stays dead
    CHECK(!a.isValid());
    CHECK(reg.isValid(b));
  }

  TEST("an entity's key should pack its generation and id, and differ once "
       "its id is reused")
  {
    Registry reg;
    Entity a = reg.createEntity();
    CHECK(a.getKey() ==
          ((uint64_t(a.getGeneration()) << 32) | uint64_t(a.getId())));
    CHECK(EntityView(a).getKey() == a.getKey());
    const uint64_t key = a.getKey();

    reg.destroyEntity(a);
    reg.flushEntities();
    Entity b = reg.createEntity();
    CHECK(b.getId() == a.getId());
    CHECK(b.getKey() != key);
  }

  TEST("query should drop a destroyed entity at the flush")
  {
    Registry reg;
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    reg.flushEntities();
    CHECK(reg.query<Position>().size() == 1);
    reg.destroyEntity(e);
    CHECK(reg.query<Position>().size() == 1); // (until the flush)
    reg.flushEntities();
    CHECK(reg.query<Position>().empty());
  }

  TEST("systems should register, look up, and remove")
  {
    Registry reg;
    CHECK(!reg.hasSystem<MovementSystem>());
    CHECK(reg.tryGetSystem<MovementSystem>() == nullptr);

    MovementSystem& sys = reg.addSystem<MovementSystem>();
    CHECK(sys.created == 1); // create() ran once
    CHECK(reg.hasSystem<MovementSystem>());
    CHECK(reg.tryGetSystem<MovementSystem>() == &sys);
    CHECK(&reg.getSystem<MovementSystem>() == &sys);

    reg.removeSystem<MovementSystem>();
    CHECK(!reg.hasSystem<MovementSystem>());
    CHECK(reg.tryGetSystem<MovementSystem>() == nullptr);
  }

  TEST("a registry that presents nothing should leave presentation systems "
       "out")
  {
    Registry shown;
    PresentingSystem& drawn = shown.addSystem<PresentingSystem>();
    CHECK(drawn.created == 1);
    CHECK(shown.tryGetSystem<PresentingSystem>() == &drawn);

    Registry headless;
    headless.setPresenting(false);
    PresentingSystem& leftOut = headless.addSystem<PresentingSystem>();
    MovementSystem& kept = headless.addSystem<MovementSystem>();
    int run = 0;
    headless.forEachSystem([&](System&) { ++run; });
    CHECK(leftOut.created == 0);
    CHECK(run == 1);
    CHECK(headless.tryGetSystem<PresentingSystem>() == nullptr);
    CHECK(headless.tryGetSystem<MovementSystem>() == &kept);
    CHECK(kept.created == 1);
  }

  TEST("tryGetSystem should return null when the system is absent")
  {
    // getSystem asserts presence and aborts on a missing system, so the
    // recoverable lookup is tryGetSystem, which reports absence as a null.
    Registry reg;
    CHECK(reg.tryGetSystem<MovementSystem>() == nullptr);
  }

  TEST("a system looked up while missing should be found once it's added")
  {
    Registry reg;
    CHECK(reg.tryGetSystem<MovementSystem>() == nullptr);
    CHECK(reg.tryGetSystem<MovementSystem>() == nullptr); // asked again
    MovementSystem& first = reg.addSystem<MovementSystem>();
    CHECK(reg.tryGetSystem<MovementSystem>() == &first);
    CHECK(reg.tryGetSystem<MovementSystem>() == &first);

    reg.removeSystem<MovementSystem>();
    CHECK(reg.tryGetSystem<MovementSystem>() == nullptr);
    MovementSystem& second = reg.addSystem<MovementSystem>();
    CHECK(reg.tryGetSystem<MovementSystem>() == &second);
    CHECK(&reg.getSystem<MovementSystem>() == &second);
  }

  TEST("a system should be found by a class it derives from, first added first")
  {
    class Base : public System
    {
    };
    class First : public Base
    {
    };
    class Second : public Base
    {
    };
    Registry reg;
    CHECK(reg.tryGetSystem<Base>() == nullptr);
    Second& second = reg.addSystem<Second>();
    CHECK(reg.tryGetSystem<Base>() == &second);
    First& first = reg.addSystem<First>();
    CHECK(reg.tryGetSystem<Base>() == &second);
    CHECK(reg.tryGetSystem<First>() == &first);
    CHECK(reg.tryGetSystem<System>() == &second);

    reg.removeSystem<Second>();
    CHECK(reg.tryGetSystem<Base>() == &first);
    CHECK(reg.tryGetSystem<Second>() == nullptr);
    reg.removeSystem<Base>(); // every system that is one
    CHECK(reg.tryGetSystem<First>() == nullptr);
    CHECK(!reg.hasSystem<System>());
  }

  TEST("registries should each answer for their own systems")
  {
    Registry with;
    Registry without;
    MovementSystem& sys = with.addSystem<MovementSystem>();
    CHECK(with.tryGetSystem<MovementSystem>() == &sys);
    CHECK(without.tryGetSystem<MovementSystem>() == nullptr);
    CHECK(with.tryGetSystem<MovementSystem>() == &sys);
  }

  TEST("two system types sharing a name should still be told apart in a "
       "debug build")
  {
    // Local classes of one name in one function share a name, so a lookup
    // id: the remembered answer is the other's, which a debug build catches.
    // It runs before the test that uses up the lookup's slots.
    Registry reg;
    System* added = nullptr;
    {
      class Twin : public System
      {
      };
      added = &reg.addSystem<Twin>();
      CHECK(reg.tryGetSystem<Twin>() == added);
    }
    {
      class Twin : public System
      {
      public:
        int other = 0;
      };

      if (debugFeatures::enabled())
      {
        CHECK(reg.tryGetSystem<Twin>() == nullptr);
        CHECK(!reg.hasSystem<Twin>());
      }
    }
  }

  TEST("a type's lookup id should be its own and the same every time")
  {
    const int movement = detail::systemLookupId<MovementSystem>();
    CHECK(movement == detail::systemLookupId<MovementSystem>());
    CHECK(movement != detail::systemLookupId<WatchingSystem>());
    CHECK(detail::systemTypeId(detail::componentTypeKey<MovementSystem>()) ==
          movement);
  }

  TEST("systems of more types than the lookup has slots should all be found")
  {
    Registry reg;
    std::vector<System*> added;
    addNumberedSystems(reg, added, std::make_integer_sequence<int, 300>());
    CHECK(added.size() == 300u);
    CHECK(findsNumberedSystems(
        reg, added, std::make_integer_sequence<int, 300>()));
    // Asked again: the remembered answers, and the scans past the slots.
    CHECK(findsNumberedSystems(
        reg, added, std::make_integer_sequence<int, 300>()));
    reg.removeSystem<NumberedSystem<299>>();
    reg.removeSystem<NumberedSystem<0>>();
    CHECK(reg.tryGetSystem<NumberedSystem<299>>() == nullptr);
    CHECK(reg.tryGetSystem<NumberedSystem<0>>() == nullptr);
    CHECK(reg.tryGetSystem<NumberedSystem<1>>() == added[1]);
  }

  TEST("a system looked up as it's removed should not be found after")
  {
    // Its destructor looks it up while it's still being taken out (as the
    // scan always has, it may find itself then): that answer mustn't stay.
    class Leaving : public System
    {
    public:
      ~Leaving() override
      {
        static_cast<void>(registry->tryGetSystem<Leaving>());
        static_cast<void>(registry->tryGetSystem<MovementSystem>());
      }
    };
    Registry reg;
    Leaving& leaving = reg.addSystem<Leaving>();
    MovementSystem& movement = reg.addSystem<MovementSystem>();
    CHECK(reg.tryGetSystem<Leaving>() == &leaving);
    reg.removeSystem<Leaving>();
    CHECK(reg.tryGetSystem<Leaving>() == nullptr);
    CHECK(!reg.hasSystem<Leaving>());
    CHECK(reg.tryGetSystem<MovementSystem>() == &movement);
  }

  TEST("in teardown a system should find no other, even one looked up before")
  {
    struct Seen
    {
      bool movementFound = true;
      bool selfFound = true;
    } seen;
    class Last : public System
    {
    public:
      Seen* seen = nullptr;
      ~Last() override
      {
        seen->movementFound =
            registry->tryGetSystem<MovementSystem>() != nullptr;
        seen->selfFound = registry->hasSystem<Last>();
      }
    };
    {
      Registry reg;
      MovementSystem& movement = reg.addSystem<MovementSystem>();
      Last& last = reg.addSystem<Last>();
      last.seen = &seen;
      CHECK(reg.tryGetSystem<MovementSystem>() == &movement); // remembered
      CHECK(reg.tryGetSystem<Last>() == &last);
    }
    CHECK(!seen.movementFound);
    CHECK(!seen.selfFound);
  }

  TEST("a system should gain and lose entities on flush")
  {
    Registry reg;
    MovementSystem& sys = reg.addSystem<MovementSystem>();

    Entity moving = reg.createEntity();
    moving.addComponent<Position>();
    moving.addComponent<Velocity>();

    Entity still = reg.createEntity();
    still.addComponent<Position>(); // missing Velocity -> not matched

    reg.flushEntities();
    CHECK(sys.getEntities().size() == 1);
    CHECK(sys.getEntities()[0] == moving);

    reg.destroyEntity(moving);
    reg.flushEntities();
    CHECK(sys.getEntities().empty());
  }

  TEST("setEnabled should toggle a system on and off")
  {
    Registry reg;
    MovementSystem& sys = reg.addSystem<MovementSystem>();
    CHECK(sys.enabled());
    sys.setEnabled(false);
    CHECK(!sys.enabled());
  }

  TEST("a system added after entities exist should pick up the matching ones")
  {
    Registry reg;
    Entity mover = reg.createEntity();
    mover.addComponent<Position>();
    mover.addComponent<Velocity>();
    Entity statue = reg.createEntity();
    statue.addComponent<Position>();
    reg.flushEntities();

    MovementSystem& movement = reg.addSystem<MovementSystem>();
    CHECK(movement.getEntities().size() == 1u);
    CHECK(movement.getEntities().front().getId() == mover.getId());
  }

  TEST("an entity still pending a flush should join a new system only once")
  {
    Registry reg;
    Entity pending = reg.createEntity();
    pending.addComponent<Position>();
    pending.addComponent<Velocity>();

    MovementSystem& movement = reg.addSystem<MovementSystem>();
    CHECK(movement.getEntities().empty());
    reg.flushEntities();
    CHECK(movement.getEntities().size() == 1u);
  }

  TEST(
      "freed ids should be reused lowest-first, whatever order they were freed")
  {
    Registry reg;
    Entity a = reg.createEntity();
    Entity b = reg.createEntity();
    Entity c = reg.createEntity();
    reg.flushEntities();

    reg.destroyEntity(b); // freed first...
    reg.flushEntities();
    reg.destroyEntity(c);
    reg.destroyEntity(a); // ...then the rest
    reg.flushEntities();

    CHECK(reg.createEntity().getId() == a.getId());
    CHECK(reg.createEntity().getId() == b.getId());
    CHECK(reg.createEntity().getId() == c.getId());
  }

  TEST("a component reference should stay good while the pool grows")
  {
    Registry reg;
    Entity first = reg.createEntity();
    first.addComponent<Health>(Health{7});
    Health* health = first.getComponent<Health>();

    for (int i = 0; i < 1000; ++i)
      reg.createEntity().addComponent<Health>(Health{i});

    CHECK(health == first.getComponent<Health>());
    CHECK(health->hp == 7);
  }

  TEST("a stale handle should not read the components of its id's new entity")
  {
    Registry reg;
    Entity old = reg.createEntity();
    old.addComponent<Health>(Health{1});
    reg.flushEntities();
    reg.destroyEntity(old);
    reg.flushEntities();

    Entity reused = reg.createEntity();
    reused.addComponent<Health>(Health{2});
    CHECK(reused.getId() == old.getId());
    CHECK(!old.isValid());
    CHECK(!old.hasComponent<Health>());
    CHECK(old.getComponent<Health>() == nullptr);
    CHECK(reused.getComponent<Health>()->hp == 2);
  }

  TEST("a handle should be valid exactly while its entity lives")
  {
    static_assert(sizeof(void*) != 8 || sizeof(Entity) == 24,
                  "an entity handle is 24 bytes on 64-bit targets");
    Registry reg;
    Entity none;
    CHECK(!none.isValid());
    CHECK(!static_cast<bool>(none));

    Entity a = reg.createEntity();
    CHECK(a.isValid());
    CHECK(static_cast<bool>(a));
    CHECK(reg.isValid(a));
    reg.flushEntities();
    reg.destroyEntity(a);
    CHECK(a.isValid()); // until the flush
    reg.flushEntities();
    CHECK(!a.isValid());
    CHECK(!reg.isValid(a));
    CHECK(!reg.getEntity(a.getId()).isValid());

    Entity b = reg.createEntity(); // a's id, reused
    CHECK(b.getId() == a.getId());
    CHECK(!a.isValid());
    CHECK(!reg.isValid(a));
    CHECK(b.isValid());
    CHECK(reg.getEntity(a.getId()) == b);

    // Many lives of one id: each generation new, none carrying the dead bit.
    std::set<uint32_t> generations;
    bool deadBitSeen = false;

    for (int i = 0; i < 100; ++i)
    {
      const Entity e = reg.createEntity();
      generations.insert(e.getGeneration());
      deadBitSeen = deadBitSeen || (e.getGeneration() & 0x80000000u) != 0;
      CHECK(e.isValid());
      reg.destroyEntity(e);
      reg.flushEntities();
      CHECK(!e.isValid());
    }

    CHECK(generations.size() == 100u);
    CHECK(!deadBitSeen);
  }

  TEST("getComponent should give the stored component, or null without a "
       "log")
  {
    Registry reg;
    Entity other = reg.createEntity();
    other.addComponent<Velocity>();
    Entity e = reg.createEntity();
    e.addComponent<Health>(Health{5});
    ErrorLog log;

    Health* health = e.getComponent<Health>();
    CHECK(health != nullptr);
    health->hp = 9; // writes through
    CHECK(e.getComponent<Health>()->hp == 9);
    CHECK(reg.getComponent<Health>(e) == health);
    CHECK(e.getComponent<Velocity>() == nullptr); // a miss
    CHECK(e.getComponent<Enemy>() == nullptr);    // no such pool yet
    CHECK(Entity{}.getComponent<Health>() == nullptr);

    reg.flushEntities();
    reg.destroyEntity(e);
    CHECK(e.getComponent<Health>() == health); // until the flush
    reg.flushEntities();
    CHECK(e.getComponent<Health>() == nullptr);
    CHECK(reg.getComponent<Health>(e) == nullptr);

    Entity reused = reg.createEntity();
    reused.addComponent<Health>(Health{2});
    CHECK(reused.getId() == e.getId());
    CHECK(e.getComponent<Health>() == nullptr); // stale
    CHECK(reused.getComponent<Health>()->hp == 2);
    CHECK(log.errors.empty());
  }

  TEST("in a hook told of its removal, getComponent should still give the "
       "component while hasComponent says it's gone")
  {
    Registry reg;
    HealthLeaving& sys = reg.addSystem<HealthLeaving>();
    Entity e = reg.createEntity();
    e.addComponent<Health>(Health{4});
    reg.flushEntities();
    e.removeComponent<Health>();
    CHECK(!sys.hadBit);
    CHECK(sys.leaving != nullptr);
    CHECK(sys.hp == 4);
    CHECK(e.getComponent<Health>() == nullptr); // gone after the hooks
  }

  TEST("adding to a destroyed or empty handle should log an error and add "
       "nothing")
  {
    Registry reg;
    Entity e = reg.createEntity();
    reg.flushEntities();
    reg.destroyEntity(e);
    reg.flushEntities();
    ErrorLog log;

    e.addComponent<Health>();
    CHECK(log.errors.size() == 1u);
    CHECK(log.says("addComponent<"));
    CHECK(log.says("Health"));
    CHECK(log.says("entity " + std::to_string(e.getId()) + " was destroyed"));
    CHECK(log.says("nothing added"));
    e.addTag<Enemy>();
    CHECK(log.errors.size() == 2u);
    CHECK(log.says("addTag<"));
    reg.addComponent<Velocity>(e);
    CHECK(log.errors.size() == 3u);
    e.removeComponent<Health>(); // nothing to remove: no error
    CHECK(log.errors.size() == 3u);
    CHECK(reg.query<Health>().empty());

    Entity none;
    none.addComponent<Health>();
    CHECK(log.errors.size() == 4u);
    CHECK(log.says("default-made"));
    none.addTag<Enemy>();
    CHECK(log.errors.size() == 5u);
    CHECK(!none.hasComponent<Health>());

    Entity reused = reg.createEntity();
    CHECK(reused.getId() == e.getId());
    e.addComponent<Health>();
    CHECK(log.errors.size() == 6u);
    CHECK(log.says("belongs to another entity"));
    CHECK(!reused.hasComponent<Health>());
  }

  TEST("removeComponent should destroy the component")
  {
    static int alive = 0;
    struct Counted
    {
      Counted() { ++alive; }
      Counted(const Counted&) { ++alive; }
      ~Counted() { --alive; }
    };
    Registry reg;
    Entity e = reg.createEntity();
    e.addComponent<Counted>();
    CHECK(alive == 1);
    e.removeComponent<Counted>();
    CHECK(alive == 0);
    CHECK(!e.hasComponent<Counted>());
  }

  TEST("adding and removing components should move a live entity between "
       "systems")
  {
    Registry reg;
    MovementSystem& movement = reg.addSystem<MovementSystem>();
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    reg.flushEntities();
    CHECK(movement.getEntities().empty());

    e.addComponent<Velocity>(); // now it matches
    CHECK(movement.getEntities().size() == 1u);
    e.addComponent<Velocity>(Velocity{1.0f, 0.0f}); // again: still once
    CHECK(movement.getEntities().size() == 1u);

    e.removeComponent<Position>(); // no longer
    CHECK(movement.getEntities().empty());
  }

  TEST("destroying many entities should leave each system's list right")
  {
    Registry reg;
    MovementSystem& movement = reg.addSystem<MovementSystem>();
    std::vector<Entity> made;

    for (int i = 0; i < 200; ++i)
    {
      Entity e = reg.createEntity();
      e.addComponent<Position>();
      e.addComponent<Velocity>();
      made.push_back(e);
    }

    reg.flushEntities();
    CHECK(movement.getEntities().size() == 200u);

    for (std::size_t i = 0; i < made.size(); i += 2)
      reg.destroyEntity(made[i]);

    reg.flushEntities();
    CHECK(movement.getEntities().size() == 100u);
    bool onlyOdd = true;

    for (const Entity& e : movement.getEntities())
      onlyOdd = onlyOdd && e.getId() % 2 == 1;

    CHECK(onlyOdd);
  }

  TEST("an entity made and destroyed before a flush should join no system")
  {
    Registry reg;
    MovementSystem& movement = reg.addSystem<MovementSystem>();
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    e.addComponent<Velocity>();
    reg.destroyEntity(e);
    reg.flushEntities();
    CHECK(movement.getEntities().empty());
  }

  TEST("componentChanges should count gaining and losing a component, not "
       "changing it")
  {
    Registry reg;
    const uint64_t before = reg.componentChanges<Velocity>();
    Entity a = reg.createEntity();
    a.addComponent<Position>();
    CHECK(reg.componentChanges<Velocity>() == before); // another type
    a.addComponent<Velocity>();
    const uint64_t gained = reg.componentChanges<Velocity>();
    CHECK(gained != before);
    reg.flushEntities();
    a.getComponent<Velocity>()->dx = 3.0f;
    a.addComponent<Velocity>(); // (replaced: still has one)
    CHECK(reg.componentChanges<Velocity>() == gained);
    a.removeComponent<Velocity>();
    const uint64_t lost = reg.componentChanges<Velocity>();
    CHECK(lost != gained);
    a.addComponent<Velocity>();
    const uint64_t again = reg.componentChanges<Velocity>();
    CHECK(again != lost);
    reg.destroyEntity(a);
    CHECK(reg.componentChanges<Velocity>() == again); // (until the flush)
    reg.flushEntities();
    CHECK(reg.componentChanges<Velocity>() != again);
  }

  TEST("query should list the entities with all its components in id order, "
       "kept up to date, the same list each time")
  {
    Registry reg;
    Entity a = reg.createEntity();
    Entity b = reg.createEntity();
    Entity c = reg.createEntity();
    a.addComponent<Position>();
    a.addComponent<Velocity>();
    c.addComponent<Position>();
    c.addComponent<Velocity>();
    b.addComponent<Position>();
    const std::vector<Entity>& movers = reg.query<Position, Velocity>();
    CHECK(movers.empty()); // pending: they join at the flush
    reg.flushEntities();
    CHECK(movers.size() == 2u);
    CHECK(movers[0].getId() == a.getId());
    CHECK(movers[1].getId() == c.getId());
    CHECK(&reg.query<Velocity, Position>().entities() == &movers); // (cached)

    // A list first asked for after the flush is filled by its scan.
    CHECK(reg.query<Position>().size() == 3u);

    // Joining in the middle keeps id order; leaving drops it, at once.
    b.addComponent<Velocity>();
    CHECK(movers.size() == 3u);
    CHECK(movers[1].getId() == b.getId());
    a.removeComponent<Velocity>();
    CHECK(movers.size() == 2u);
    CHECK(movers[0].getId() == b.getId());

    // Destroyed: gone once the flush takes it.
    reg.destroyEntity(c);
    CHECK(movers.size() == 2u);
    reg.flushEntities();
    CHECK(movers.size() == 1u);
    CHECK(movers[0].getId() == b.getId());

    // A reused id joins in id order, not at the end.
    Entity d = reg.createEntity();
    CHECK(d.getId() == c.getId());
    d.addComponent<Position>();
    d.addComponent<Velocity>();
    reg.flushEntities();
    CHECK(movers.size() == 2u);
    CHECK(movers[0].getId() == b.getId());
    CHECK(movers[1].getId() == d.getId());
  }

  TEST("an entity made and destroyed before a flush should join no query")
  {
    Registry reg;
    const std::vector<Entity>& positioned = reg.query<Position>();
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    reg.destroyEntity(e);
    reg.flushEntities();
    CHECK(positioned.empty());
  }

  TEST("a system's entities should be the registry's query for its components, "
       "in id order")
  {
    Registry reg;
    MovementSystem& movement = reg.addSystem<MovementSystem>();
    std::vector<Entity> made;

    for (int i = 0; i < 4; ++i)
    {
      Entity e = reg.createEntity();
      e.addComponent<Position>();
      e.addComponent<Velocity>();
      made.push_back(e);
    }

    reg.flushEntities();
    CHECK(&movement.getEntities().entities() ==
          &reg.query<Position, Velocity>().entities());
    reg.destroyEntity(made[0]);
    reg.flushEntities();
    made[1].removeComponent<Velocity>();
    made[1].addComponent<Velocity>(); // back in, before the others by id
    const std::vector<Entity>& movers = movement.getEntities();
    CHECK(movers.size() == 3u);
    CHECK(movers[0] == made[1] && movers[1] == made[2] && movers[2] == made[3]);
  }

  TEST("a system should be told as entities join and leave its entities and "
       "what it observes")
  {
    Registry reg;
    WatchingSystem& sys = reg.addSystem<WatchingSystem>();

    Entity mover = reg.createEntity();
    mover.addComponent<Position>();
    mover.addComponent<Velocity>();
    Entity hurt = reg.createEntity();
    hurt.addComponent<Health>();
    CHECK(sys.added.empty()); // (until the flush)
    reg.flushEntities();
    CHECK(sys.added.size() == 2u);
    CHECK(sys.added[0] == std::make_pair(mover.getId(), 0));
    CHECK(sys.added[1] == std::make_pair(hurt.getId(), 1));
    CHECK(sys.getEntities().size() == 1u);
    CHECK(reg.query<Health>().size() == 1u);
    CHECK(reg.query<Health>().front().getId() == hurt.getId());

    // Gaining Health: the observer is told.
    mover.addComponent<Health>();
    CHECK(sys.added.size() == 3u);
    CHECK(sys.added.back() == std::make_pair(mover.getId(), 1));

    // Losing Velocity: it leaves the system's entities only.
    mover.removeComponent<Velocity>();
    CHECK(sys.removed.size() == 1u);
    CHECK(sys.removed.back() == std::make_pair(mover.getId(), 0));
    CHECK(sys.leftWithPosition.back());
    CHECK(sys.getEntities().empty());

    // Destroyed: it leaves what it's still in, its components still there.
    reg.destroyEntity(mover);
    reg.flushEntities();
    CHECK(sys.removed.size() == 2u);
    CHECK(sys.removed.back() == std::make_pair(mover.getId(), 1));
    CHECK(sys.leftWithPosition.back());
    CHECK(reg.query<Health>().size() == 1u);
  }

  TEST("hooks should run after every list is updated, by system registration "
       "order, the entities' hooks before the observe callbacks")
  {
    Registry reg;
    std::vector<std::string> log;
    HealthCounter& counter = reg.addSystem<HealthCounter>();
    counter.log = &log;
    WatchingSystem& first = reg.addSystem<WatchingSystem>();
    first.log = &log;

    Entity e = reg.createEntity();
    e.addComponent<Position>();
    e.addComponent<Velocity>();
    e.addComponent<Health>();
    reg.flushEntities();
    CHECK(log ==
          std::vector<std::string>({"counter+", "watching+0", "watching+1"}));
    CHECK(counter.joined == 1);
    CHECK(counter.listedWhenTold);

    // Destroyed: told in the same order, still with its components.
    log.clear();
    reg.destroyEntity(e);
    reg.flushEntities();
    CHECK(log == std::vector<std::string>({"watching-0", "watching-1"}));
    CHECK(first.leftWithPosition.size() == 2u);
    CHECK(first.leftWithPosition[0] && first.leftWithPosition[1]);
  }

  TEST("a system added late should be told of the entities already there, in "
       "id order, but not of those pending a flush")
  {
    Registry reg;
    Entity healer = reg.createEntity();
    healer.addComponent<Health>();
    Entity mover = reg.createEntity();
    mover.addComponent<Position>();
    mover.addComponent<Velocity>();
    mover.addComponent<Health>();
    reg.flushEntities();
    Entity pending = reg.createEntity();
    pending.addComponent<Health>();

    WatchingSystem& sys = reg.addSystem<WatchingSystem>();
    CHECK(sys.added.size() == 3u);
    CHECK(sys.added[0] == std::make_pair(healer.getId(), 1));
    CHECK(sys.added[1] == std::make_pair(mover.getId(), 0));
    CHECK(sys.added[2] == std::make_pair(mover.getId(), 1));
    CHECK(sys.getEntities().size() == 1u);
    reg.flushEntities();
    CHECK(sys.added.size() == 4u);
    CHECK(sys.added.back() == std::make_pair(pending.getId(), 1));
  }

  TEST("a removed system should no longer be told")
  {
    Registry reg;
    HealthCounter& counter = reg.addSystem<HealthCounter>();
    Entity e = reg.createEntity();
    e.addComponent<Health>();
    reg.flushEntities();
    CHECK(counter.joined == 1);
    reg.removeSystem<HealthCounter>();
    reg.createEntity().addComponent<Health>();
    reg.flushEntities(); // (counter is gone: nothing may call it)
    CHECK(reg.query<Health>().size() == 2u);
  }

  TEST("a system's destructor should still read components and queries")
  {
    struct Seen
    {
      int hp = -1;
      std::size_t listed = 0;
      bool systemFound = true;
    } seen;
    class Flusher : public System
    {
    public:
      Seen* seen = nullptr;
      Entity watched;
      ~Flusher() override
      {
        seen->hp = watched.getComponent<Health>()->hp;
        seen->listed = registry->query<Health>().size();
        seen->systemFound = registry->tryGetSystem<Flusher>() != nullptr;
      }
    };
    {
      Registry reg;
      Entity e = reg.createEntity();
      e.addComponent<Health>(42);
      reg.createEntity().addComponent<Health>();
      reg.flushEntities();
      Flusher& flusher = reg.addSystem<Flusher>();
      flusher.seen = &seen;
      flusher.watched = e;
    }
    CHECK(seen.hp == 42);
    CHECK(seen.listed == 2u);
    CHECK(!seen.systemFound);
  }

  TEST("an Any query should list entities with at least one of its "
       "components, moving them in and out as they gain and lose them")
  {
    Registry reg;
    Entity a = reg.createEntity();
    Entity b = reg.createEntity();
    Entity c = reg.createEntity();
    Entity d = reg.createEntity();
    a.addComponent<Position>();
    b.addComponent<Velocity>();
    c.addComponent<Health>();
    d.addComponent<Position>();
    d.addComponent<Velocity>();
    const std::vector<Entity>& either = reg.query<Any<Position, Velocity>>();
    CHECK(either.empty()); // pending: they join at the flush
    reg.flushEntities();
    using Ids = std::vector<Entity::EntityId>;
    CHECK(idsOf(either) == Ids({a.getId(), b.getId(), d.getId()}));

    // Losing the only one leaves; losing one of two stays; gaining one joins
    // in id order.
    a.removeComponent<Position>();
    d.removeComponent<Position>();
    c.addComponent<Velocity>();
    CHECK(idsOf(either) == Ids({b.getId(), c.getId(), d.getId()}));

    // Destroyed: gone once the flush takes it.
    reg.destroyEntity(b);
    CHECK(either.size() == 3u);
    reg.flushEntities();
    CHECK(idsOf(either) == Ids({c.getId(), d.getId()}));
  }

  TEST("an Excluding query should drop an entity that gains an excluded "
       "component and take it back when it loses it")
  {
    Registry reg;
    Entity a = reg.createEntity();
    Entity b = reg.createEntity();
    a.addComponent<Position>();
    b.addComponent<Position>();
    b.addComponent<Hidden>();
    const std::vector<Entity>& shown = reg.query<Position, Excluding<Hidden>>();
    reg.flushEntities();
    using Ids = std::vector<Entity::EntityId>;
    CHECK(idsOf(shown) == Ids({a.getId()}));

    b.removeComponent<Hidden>();
    CHECK(idsOf(shown) == Ids({a.getId(), b.getId()}));
    a.addComponent<Hidden>();
    CHECK(idsOf(shown) == Ids({b.getId()}));
    a.removeComponent<Position>(); // hidden and unpositioned: still out
    a.removeComponent<Hidden>();
    CHECK(idsOf(shown) == Ids({b.getId()}));

    // Excluding alone: everything flushed without the component.
    CHECK(idsOf(reg.query<Excluding<Hidden>>()) == Ids({a.getId(), b.getId()}));

    reg.destroyEntity(b);
    CHECK(shown.size() == 1u);
    reg.flushEntities();
    CHECK(shown.empty());
  }

  TEST("a query should mix all-of, Any and Excluding, Excluding winning")
  {
    Registry reg;
    std::vector<Entity> made;

    for (int i = 0; i < 5; ++i)
    {
      made.push_back(reg.createEntity());
      made.back().addComponent<Position>();
    }

    // 0 and 1 match; 2 is excluded; 3 has no Any and is excluded; 4 has no
    // Position.
    made[0].addComponent<Velocity>();
    made[1].addComponent<Health>();
    made[2].addComponent<Velocity>();
    made[2].addComponent<Enemy>();
    made[3].addComponent<Hidden>();
    made[4].removeComponent<Position>();
    made[4].addComponent<Velocity>();
    reg.flushEntities();
    const std::vector<Entity>& mixed =
        reg.query<Position, Any<Velocity, Health>, Excluding<Enemy, Hidden>>();
    using Ids = std::vector<Entity::EntityId>;
    CHECK(idsOf(mixed) == Ids({made[0].getId(), made[1].getId()}));

    made[2].removeComponent<Enemy>();
    made[3].addComponent<Health>(); // has one of Any, but still Hidden
    made[4].addComponent<Position>();
    CHECK(idsOf(mixed) == Ids({made[0].getId(),
                               made[1].getId(),
                               made[2].getId(),
                               made[4].getId()}));
    made[0].addComponent<Hidden>();
    CHECK(idsOf(mixed) ==
          Ids({made[1].getId(), made[2].getId(), made[4].getId()}));

    // Excluding wins over all-of and over Any.
    CHECK(reg.query<Position, Excluding<Position>>().empty());
    CHECK(reg.query<Any<Position, Velocity>, Excluding<Position, Velocity>>()
              .empty());
  }

  TEST("queries that differ only in their filters should keep separate "
       "lists; the same terms in any order should share one")
  {
    Registry reg;
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    e.addComponent<Velocity>();
    reg.flushEntities();
    const std::vector<const std::vector<Entity>*> lists = {
        &reg.query<Position, Velocity>().entities(),
        &reg.query<Position, Any<Velocity, Health>>().entities(),
        &reg.query<Position, Excluding<Velocity>>().entities(),
        &reg.query<Any<Position, Velocity>>().entities(),
        &reg.query<Excluding<Position, Velocity>>().entities(),
        &reg.query<Position>().entities()};

    for (std::size_t i = 0; i < lists.size(); ++i)
      for (std::size_t j = i + 1; j < lists.size(); ++j)
        CHECK(lists[i] != lists[j]);

    CHECK(lists[0]->size() == 1u && lists[1]->size() == 1u);
    CHECK(lists[2]->empty() && lists[4]->empty());

    CHECK(&reg.query<Excluding<Hidden>, Position>().entities() ==
          &reg.query<Position, Excluding<Hidden>>().entities());
    CHECK(&reg.query<Any<Velocity, Health>, Position>().entities() ==
          &reg.query<Position, Any<Health, Velocity>>().entities());
    CHECK(&reg.query<Excluding<Hidden>, Position, Excluding<Enemy>>()
               .entities() ==
          &reg.query<Position, Excluding<Enemy, Hidden>>().entities());
  }

  TEST("queries that always list the same entities should share one list")
  {
    Registry reg;
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    e.addComponent<Velocity>();
    reg.flushEntities();
    // An Any of one component is that component.
    CHECK(&reg.query<Position, Any<Velocity>>().entities() ==
          &reg.query<Position, Velocity>().entities());
    CHECK(&reg.query<Any<Position>>().entities() ==
          &reg.query<Position>().entities());
    // An Any sharing a component with the all-of terms is always met.
    CHECK(&reg.query<Position, Any<Position, Health>>().entities() ==
          &reg.query<Position>().entities());
    // An Any of one excluded component can't be met: still nothing listed.
    CHECK(reg.query<Any<Velocity>, Excluding<Velocity>>().empty());
    CHECK(reg.query<Any<Velocity, Health>, Excluding<Velocity, Health>>()
              .empty());
    CHECK(reg.query<Position, Any<Velocity>>().size() == 1u);
  }

  TEST("a With group should require its components as plain terms do, share "
       "their list and bind nothing")
  {
    Registry reg;
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>(Position{1.0f, 0.0f});
    a.addComponent<Enemy>();
    a.addComponent<Velocity>();
    b.addComponent<Position>(Position{2.0f, 0.0f});
    b.addComponent<Enemy>();
    b.addComponent<Hidden>();
    c.addComponent<Position>(Position{4.0f, 0.0f});
    reg.flushEntities();
    using Ids = std::vector<Entity::EntityId>;

    // The same signature and the same list as the plain terms, in any order;
    // const inside the group means nothing.
    CHECK(detail::makeQuerySignature<Position, With<Enemy>>() ==
          detail::makeQuerySignature<Position, Enemy>());
    CHECK(&reg.query<Position, With<Enemy>>().entities() ==
          &reg.query<Position, Enemy>().entities());
    CHECK(&reg.query<With<Enemy>, Position>().entities() ==
          &reg.query<Enemy, Position>().entities());
    CHECK(&reg.query<With<Position, Enemy>>().entities() ==
          &reg.query<Position, Enemy>().entities());
    CHECK(&reg.query<With<const Enemy>, Position>().entities() ==
          &reg.query<Position, Enemy>().entities());
    CHECK(&reg.query<Position, With<Position>>().entities() ==
          &reg.query<Position>().entities());
    CHECK(idsOf(reg.query<Position, With<Enemy>>()) ==
          Ids({a.getId(), b.getId()}));

    // It binds nothing: the rows unpack the other terms alone, and a row
    // left with one required component converts to it.
    static_assert(std::tuple_size_v<QueryRow<Position, With<Enemy>>> == 2);
    static_assert(std::tuple_size_v<QueryRow<With<Position, Enemy>>> == 1);
    static_assert(std::tuple_size_v<ComponentRow<Position, With<Enemy>>> == 1);
    static_assert(
        std::is_convertible_v<QueryRow<With<Enemy>, Position>, Position&>);
    static_assert(
        std::is_convertible_v<QueryRow<const Position, With<Enemy, Velocity>>,
                              const Position&>);
    static_assert(!std::is_convertible_v<QueryRow<With<Position>>,
                                         detail::NoSoleComponent&>);
    float sum = 0.0f;

    for (auto [entity, position] : reg.query<With<Enemy>, Position>())
    {
      static_assert(std::is_same_v<decltype(position), Position&>);
      CHECK(&position == entity.getComponent<Position>());
      sum += position.x;
    }

    CHECK(testing::approx(sum, 3.0f));
    sum = 0.0f;

    for (auto [position] : reg.query<Position, With<Enemy>>().components())
      sum += position.x;

    CHECK(testing::approx(sum, 3.0f));
    sum = 0.0f;

    for (const Position& position : reg.query<Position, With<Enemy>>())
      sum += position.x;

    CHECK(testing::approx(sum, 3.0f));
    int rows = 0;

    for (const Entity& entity : reg.query<With<Position, Enemy>>())
      rows += entity == a || entity == b ? 1 : 100;

    CHECK(rows == 2);

    // Inside a Query list, beside Any and Excluding.
    using Shown = Query<With<Position>, Excluding<Hidden>>;
    CHECK(&reg.query<Shown>().entities() ==
          &reg.query<Position, Excluding<Hidden>>().entities());
    CHECK(idsOf(reg.query<Shown>()) == Ids({a.getId(), c.getId()}));
    rows = 0;

    for (auto [entity, velocity, hidden] :
         reg.query<With<Enemy>, Any<Velocity, Hidden>, Excluding<Health>>())
    {
      static_assert(std::is_same_v<decltype(velocity), Velocity*>);
      rows += entity == a ? (velocity && !hidden ? 1 : 100)
                          : (entity == b && hidden && !velocity ? 1 : 100);
    }

    CHECK(rows == 2);
    CHECK(
        &reg.query<Position, With<Enemy>, Any<Velocity, Hidden>>().entities() ==
        &reg.query<Position, Enemy, Any<Velocity, Hidden>>().entities());
    // An Any sharing a component with a With group is always met.
    CHECK(&reg.query<With<Enemy>, Any<Enemy, Health>>().entities() ==
          &reg.query<Enemy>().entities());
    // Excluding wins over it as over a plain term.
    CHECK(reg.query<With<Enemy>, Excluding<Enemy>>().empty());
    CHECK(reg.query<Position, With<Enemy, Velocity>, Excluding<Velocity>>()
              .empty());

    // matches() reads it as a plain term.
    CHECK(a.matches<With<Position, Enemy>>());
    CHECK(!c.matches<Position, With<Enemy>>());
    CHECK(!b.matches<With<Enemy>, Excluding<Hidden>>());

    // A system registers it as the plain terms, and goes through the list
    // with or without it.
    WithSystem& sys = reg.addSystem<WithSystem>();
    CHECK(sys.getComponentSignature() ==
          detail::makeQuerySignature<Position, Enemy>());
    CHECK(&sys.getEntities().entities() ==
          &reg.query<Position, Enemy>().entities());
    CHECK(&sys.getEntities<WithSystem::Entities>().entities() ==
          &sys.getEntities().entities());
    sum = 0.0f;

    for (auto [entity, position] : sys.getEntities<WithSystem::Entities>())
      sum += position.x;

    CHECK(testing::approx(sum, 3.0f));
    CHECK(sys.getEntities<Position, Enemy>().size() == 2u);
    CHECK(sys.getEntities<With<Enemy>>().size() == 2u);
    {
      ErrorLog log;
      CHECK(sys.getEntities<With<Velocity>>().empty());
      CHECK(log.errors.size() == 1u);
    }

    // Its observer follows the With group's entities, already there or new.
    CHECK(sys.observed == 1); // a
    Entity d = reg.createEntity();
    d.addComponent<Velocity>();
    reg.flushEntities();
    CHECK(sys.observed == 2);
    d.addComponent<Hidden>();
    d.removeComponent<Hidden>();
    CHECK(sys.observed == 3);

    // implies() reads it as the plain terms.
    CHECK(signatureOf<Position, Enemy>().implies(signatureOf<With<Enemy>>()));
    CHECK(signatureOf<With<Position, Enemy>>().implies(
        signatureOf<Position, Enemy>()));
    CHECK(!signatureOf<Position>().implies(signatureOf<With<Enemy>>()));
  }

  TEST("a loop that adds a component its own query excludes should go "
       "through a copy of the list")
  {
    Registry reg;

    for (int i = 0; i < 4; ++i)
      reg.createEntity().addComponent<Position>();

    reg.flushEntities();
    const std::vector<Entity>& shown = reg.query<Position, Excluding<Hidden>>();

    for (Entity entity : std::vector<Entity>(shown))
      entity.addComponent<Hidden>();

    CHECK(shown.empty());
    CHECK(reg.query<Hidden>().size() == 4u);
  }

  TEST("one change that moves an entity out of a system's list and into its "
       "observer's should tell it in list order")
  {
    Registry reg;
    HiddenWatcher& watcher = reg.addSystem<HiddenWatcher>();
    Entity e = reg.createEntity();
    reg.flushEntities();
    e.addComponent<Hidden>();
    e.removeComponent<Hidden>();
    CHECK(watcher.log ==
          std::vector<std::string>(
              {"shown+", "shown-", "hidden+", "shown+", "hidden-"}));
  }

  TEST("filtered queries should join and leave at the same flushes as all-of "
       "queries")
  {
    Registry reg;
    const std::vector<Entity>& positioned = reg.query<Position>();
    const std::vector<Entity>& shown = reg.query<Position, Excluding<Hidden>>();
    const std::vector<Entity>& either = reg.query<Any<Position, Velocity>>();

    // Made and destroyed before a flush: in none.
    Entity gone = reg.createEntity();
    gone.addComponent<Position>();
    reg.destroyEntity(gone);
    // Pending: joins at the flush, as it is then.
    Entity e = reg.createEntity();
    e.addComponent<Position>();
    e.addComponent<Hidden>();
    e.removeComponent<Hidden>();
    CHECK(positioned.empty() && shown.empty() && either.empty());
    reg.flushEntities();
    CHECK(positioned.size() == 1u && shown.size() == 1u && either.size() == 1u);
    CHECK(shown.front() == e && either.front() == e);

    reg.destroyEntity(e);
    CHECK(positioned.size() == 1u && shown.size() == 1u && either.size() == 1u);
    reg.flushEntities();
    CHECK(positioned.empty() && shown.empty() && either.empty());
  }

  TEST("a system's own terms and observers should take Any and Excluding, its "
       "hooks running as entities move in and out")
  {
    Registry reg;
    VisibleSystem& sys = reg.addSystem<VisibleSystem>();
    CHECK(&sys.getEntities().entities() ==
          &reg.query<Position, Excluding<Hidden>>().entities());

    Entity e = reg.createEntity();
    e.addComponent<Position>();
    e.addComponent<Health>();
    reg.flushEntities();
    using Joins = std::vector<std::pair<Entity::EntityId, int>>;
    CHECK(sys.added == Joins({{e.getId(), 0}, {e.getId(), 1}}));

    // Gaining the excluded component leaves, already having it; losing it
    // joins again.
    e.addComponent<Hidden>();
    CHECK(sys.removed == Joins({{e.getId(), 0}}));
    CHECK(sys.leftHidden.back());
    CHECK(sys.getEntities().empty());
    e.removeComponent<Hidden>();
    CHECK(sys.added.back() == std::make_pair(e.getId(), 0));
    CHECK(sys.getEntities().size() == 1u);

    // The observer's Any: gaining a second keeps it, losing both leaves.
    e.addComponent<Velocity>();
    e.removeComponent<Health>();
    CHECK(sys.removed.size() == 1u);
    e.removeComponent<Velocity>();
    CHECK(sys.removed.back() == std::make_pair(e.getId(), 1));

    // A second Any group is ignored.
    TwoAnySystem& twoAny = reg.addSystem<TwoAnySystem>();
    QuerySignature firstAny;
    firstAny.any.set(Component<Velocity>::getId());
    firstAny.any.set(Component<Health>::getId());
    CHECK(twoAny.getComponentSignature() == firstAny);
    CHECK(&twoAny.getEntities().entities() ==
          &reg.query<Any<Velocity, Health>>().entities());
  }

  TEST("a Query list should be the same query as its terms written out")
  {
    using Shown = Query<Position, Excluding<Hidden>>;
    using Moving = Query<Position, Any<Velocity, Health>, Excluding<Enemy>>;
    CHECK(detail::makeQuerySignature<Shown>() ==
          detail::makeQuerySignature<Position, Excluding<Hidden>>());
    CHECK(detail::makeQuerySignature<Moving>() ==
          detail::makeQuerySignature<Position,
                                     Any<Velocity, Health>,
                                     Excluding<Enemy>>());

    using Ids = std::vector<Entity::EntityId>;
    Registry reg;
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>();
    a.addComponent<Velocity>();
    b.addComponent<Position>();
    b.addComponent<Hidden>();
    c.addComponent<Position>();
    c.addComponent<Health>();
    c.addComponent<Enemy>();
    reg.flushEntities();
    CHECK(&reg.query<Shown>().entities() ==
          &reg.query<Position, Excluding<Hidden>>().entities());
    CHECK(idsOf(reg.query<Shown>()) == Ids({a.getId(), c.getId()}));
    CHECK(&reg.query<Moving>().entities() ==
          &reg.query<Position, Any<Velocity, Health>, Excluding<Enemy>>()
               .entities());
    CHECK(idsOf(reg.query<Moving>()) == Ids({a.getId()}));

    // Beside other terms, in any order, and inside another Query.
    CHECK(&reg.query<Shown, Velocity>().entities() ==
          &reg.query<Position, Velocity, Excluding<Hidden>>().entities());
    CHECK(&reg.query<Any<Velocity, Health>, Shown>().entities() ==
          &reg.query<Position, Any<Velocity, Health>, Excluding<Hidden>>()
               .entities());
    CHECK(&reg.query<Query<Shown, Excluding<Enemy>>>().entities() ==
          &reg.query<Position, Excluding<Hidden, Enemy>>().entities());
    CHECK(&reg.query<Query<Query<Position>>>().entities() ==
          &reg.query<Position>().entities());
    // Canonical as written out: an Any of one is that component.
    CHECK(&reg.query<Query<Any<Velocity>>, Position>().entities() ==
          &reg.query<Position, Velocity>().entities());

    // A system's terms and observers take it too.
    NamedQuerySystem& named = reg.addSystem<NamedQuerySystem>();
    CHECK(&named.getEntities().entities() ==
          &reg.query<Position, Excluding<Hidden>>().entities());
    CHECK(named.getComponentSignature() ==
          detail::makeQuerySignature<Position, Excluding<Hidden>>());
    CHECK(named.observed == 2); // a and c, already there
    Entity d = reg.createEntity();
    d.addComponent<Velocity>();
    reg.flushEntities();
    CHECK(named.observed == 3);

    // A second Any inside a Query is ignored, the rest of the list kept.
    QueryAnySystem& queryAny = reg.addSystem<QueryAnySystem>();
    CHECK(&queryAny.getEntities().entities() ==
          &reg.query<Position, Any<Velocity, Health>>().entities());
  }

  TEST("matches should test one entity against a query's terms, as its list "
       "would")
  {
    Registry reg;
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>();
    a.addComponent<Velocity>();
    b.addComponent<Position>();
    b.addComponent<Hidden>();
    c.addComponent<Health>();

    // Plain components: all of them; not yet flushed, it already matches.
    CHECK(a.matches<Position>());
    CHECK(a.matches<Position, Velocity>());
    CHECK(!b.matches<Position, Velocity>());
    CHECK(a.matches<>());

    // Any: at least one of the group.
    CHECK(a.matches<Any<Velocity, Health>>());
    CHECK(c.matches<Any<Velocity, Health>>());
    CHECK(!b.matches<Any<Velocity, Health>>());

    // Excluding: none of the group, and it wins over the others.
    CHECK(a.matches<Position, Excluding<Hidden>>());
    CHECK(!b.matches<Position, Excluding<Hidden>>());
    CHECK(!a.matches<Position, Excluding<Position>>());

    // A Query alias is its terms written out, nested or beside others.
    using Moving = Query<Position, Any<Velocity, Health>, Excluding<Hidden>>;
    CHECK(a.matches<Moving>());
    CHECK(!b.matches<Moving>());
    CHECK(!c.matches<Moving>());
    CHECK(a.matches<Query<Moving>, Velocity>());
    reg.flushEntities();

    for (const Entity& e : {a, b, c})
      CHECK(e.matches<Moving>() ==
            (std::find(reg.query<Moving>().entities().begin(),
                       reg.query<Moving>().entities().end(),
                       e) != reg.query<Moving>().entities().end()));

    // Changes count at once, as hasComponent sees them.
    b.removeComponent<Hidden>();
    b.addComponent<Health>();
    CHECK(b.matches<Moving>());

    // A dead or empty handle matches nothing, not even no terms.
    reg.destroyEntity(a);
    reg.flushEntities();
    CHECK(!a.matches<Position>());
    CHECK(!a.matches<>());
    CHECK(!Entity().matches<Excluding<Hidden>>());

    // A term type no registry has a pool for yet: its id comes from the
    // signature, and it matches once added.
    CHECK(!c.matches<FirstSeenByMatches>());
    c.addComponent<FirstSeenByMatches>();
    CHECK(c.matches<FirstSeenByMatches>());

    // The same instantiation in another registry.
    Registry other;
    Entity d = other.createEntity();
    d.addComponent<Position>();
    d.addComponent<Velocity>();
    CHECK(d.matches<Moving>());
    CHECK(!d.matches<FirstSeenByMatches>());
  }

  TEST("find should give a living entity's component by id, or null")
  {
    Registry reg;
    Entity entity = reg.createEntity();
    entity.addComponent<Position>();
    Entity other = reg.createEntity();
    // Before the flush too: the entity is alive from its creation.
    CHECK(reg.find<Position>(entity.getId()) ==
          entity.getComponent<Position>());
    CHECK(reg.find<Velocity>(entity.getId()) == nullptr);
    CHECK(reg.find<Position>(other.getId()) == nullptr);
    reg.flushEntities();
    entity.removeComponent<Position>();
    CHECK(reg.find<Position>(entity.getId()) == nullptr);
    CHECK(reg.getEntity(entity.getId()) == entity);
    reg.destroyEntity(other);
    reg.flushEntities();
    CHECK(!reg.getEntity(other.getId()).isValid());
    CHECK(!reg.isValid(other));
#ifndef NDEBUG
    // A dead id is a caller's mistake: logged in debug builds, null.
    CHECK(reg.find<Position>(other.getId()) == nullptr);
    CHECK(reg.find<Position>(1000) == nullptr);
#endif
  }

  TEST("a query's rows should unpack its components in term order")
  {
    Registry reg;
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>(Position{1.0f, 0.0f});
    a.addComponent<Velocity>(Velocity{2.0f, 0.0f});
    a.addComponent<Health>(Health{10});
    b.addComponent<Position>(Position{3.0f, 0.0f});
    b.addComponent<Velocity>(Velocity{4.0f, 0.0f});
    c.addComponent<Position>(Position{5.0f, 0.0f});
    c.addComponent<Health>(Health{30});
    c.addComponent<Hidden>();
    reg.flushEntities();

    // Required components bind as references, and writes go through.
    std::vector<Entity> seen;

    for (auto [entity, position, velocity] : reg.query<Position, Velocity>())
    {
      static_assert(std::is_same_v<decltype(entity), const Entity&>);
      static_assert(std::is_same_v<decltype(position), Position&>);
      static_assert(std::is_same_v<decltype(velocity), Velocity&>);
      position.x += velocity.dx;
      seen.push_back(entity);
    }

    CHECK(seen == std::vector<Entity>({a, b}));
    CHECK(testing::approx(a.getComponent<Position>()->x, 3.0f));
    CHECK(testing::approx(b.getComponent<Position>()->x, 7.0f));

    // Any members bind as pointers, null when absent; Excluding binds nothing.
    using Shown = Query<Position, Any<Velocity, Health>, Excluding<Hidden>>;
    static_assert(std::tuple_size_v<QueryRow<Shown>> == 4);
    int rows = 0;
    bool pointersRight = true;

    for (auto [entity, position, velocity, health] : reg.query<Shown>())
    {
      static_assert(std::is_same_v<decltype(velocity), Velocity*>);
      static_assert(std::is_same_v<decltype(health), Health*>);
      ++rows;

      if (entity == a)
        pointersRight = pointersRight && velocity && health &&
                        health->hp == 10 &&
                        &position == a.getComponent<Position>();
      else
        pointersRight = pointersRight && entity == b && velocity && !health;
    }

    CHECK(rows == 2);
    CHECK(pointersRight);

    // Query aliases, nested too, unpack their terms in order.
    using Moving = Query<Position, Velocity>;
    using Tagged = Query<Moving, Any<Health, Enemy>>;
    static_assert(std::tuple_size_v<QueryRow<Excluding<Hidden>, Tagged>> == 5);
    rows = 0;

    for (const auto& [entity, position, velocity, health, enemy] :
         reg.query<Excluding<Hidden>, Tagged>())
    {
      static_assert(std::is_same_v<decltype(position), Position&>);
      static_assert(std::is_same_v<decltype(enemy), Enemy* const>);
      ++rows;
      CHECK(entity == a);
      CHECK(health == a.getComponent<Health>());
      CHECK(enemy == nullptr);
    }

    CHECK(rows == 1);

    // Entity-only loops go through the same entities as the list.
    const QueryView<Position> view = reg.query<Position>();
    std::vector<Entity> byReference, byCopy;

    for (const Entity& entity : view)
      byReference.push_back(entity);

    for (Entity entity : view)
      byCopy.push_back(entity);

    CHECK(byReference == view.entities());
    CHECK(byCopy == view.entities());
    CHECK((view.size() == 3u));
    CHECK(!view.empty());
    CHECK(view[1] == b);
    CHECK(view.front() == a);
    CHECK(view.back() == c);

    // It converts to the registry's list itself; a copy is made on request.
    const std::vector<Entity>& list = reg.query<Position>();
    CHECK(&list == &view.entities());
    const std::vector<Entity> copy(reg.query<Position>());
    CHECK(copy == list);

    // An empty view goes through nothing.
    const QueryView<Position, Velocity> none;
    CHECK(none.empty());
    CHECK((none.size() == 0u));
    CHECK(none.entities().empty());
    rows = 0;

    for (auto [entity, position, velocity] : none)
      ++rows;

    CHECK(rows == 0);
  }

  TEST("a row of one component should convert to it, and components() "
       "should unpack rows without their entity")
  {
    Registry reg;
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>(Position{1.0f, 0.0f});
    a.addComponent<Velocity>(Velocity{2.0f, 0.0f});
    a.addComponent<Health>(Health{10});
    b.addComponent<Position>(Position{3.0f, 0.0f});
    b.addComponent<Velocity>(Velocity{4.0f, 0.0f});
    c.addComponent<Position>(Position{5.0f, 0.0f});
    c.addComponent<Hidden>();
    reg.flushEntities();

    // Exactly one bound component, a required one, converts; const stays.
    static_assert(std::is_convertible_v<QueryRow<Position>, Position&>);
    static_assert(std::is_convertible_v<QueryRow<Position, Excluding<Hidden>>,
                                        const Position&>);
    static_assert(
        std::is_convertible_v<QueryRow<const Position>, const Position&>);
    static_assert(!std::is_convertible_v<QueryRow<const Position>, Position&>);
    static_assert(
        !std::is_convertible_v<QueryRow<Position, Velocity>, Position&>);
    static_assert(!std::is_convertible_v<QueryRow<Any<Position>>, Position*>);
    static_assert(
        !std::is_convertible_v<QueryRow<Position, Any<Velocity>>, Position&>);
    static_assert(!std::is_convertible_v<QueryRow<Excluding<Hidden>>,
                                         detail::NoSoleComponent&>);
    // The entity conversion and the unpacking stay.
    static_assert(std::is_convertible_v<QueryRow<Position>, const Entity&>);
    static_assert(std::tuple_size_v<QueryRow<Position>> == 2);
    static_assert(std::is_convertible_v<ComponentRow<Velocity>, Velocity&>);

    float sum = 0.0f;

    for (Position& position : reg.query<Position>())
    {
      sum += position.x;
      position.y = 1.0f;
    }

    CHECK(testing::approx(sum, 9.0f));
    CHECK(testing::approx(c.getComponent<Position>()->y, 1.0f));
    sum = 0.0f;

    for (const Position& position : reg.query<Position, Excluding<Hidden>>())
      sum += position.x;

    CHECK(testing::approx(sum, 4.0f));
    int rows = 0;

    for (const Velocity& velocity : reg.query<const Velocity>())
      rows += &velocity == a.getComponent<Velocity>() ||
                      &velocity == b.getComponent<Velocity>()
                  ? 1
                  : 100;

    CHECK(rows == 2);
    // The same list as the plain term.
    CHECK(&reg.query<const Velocity>().entities() ==
          &reg.query<Velocity>().entities());

    for (auto [entity, velocity] : reg.query<const Velocity>())
      static_assert(std::is_same_v<decltype(velocity), const Velocity&>);

    std::vector<Entity> seen;

    for (const Entity& entity : reg.query<Position>())
      seen.push_back(entity);

    CHECK(seen == std::vector<Entity>({a, b, c}));

    // components(): the same rows, the entity left out.
    seen.clear();
    rows = 0;

    for (auto [position, velocity] :
         reg.query<Position, Velocity>().components())
    {
      static_assert(std::is_same_v<decltype(position), Position&>);
      static_assert(std::is_same_v<decltype(velocity), Velocity&>);
      position.x += velocity.dx;
      ++rows;
    }

    CHECK(rows == 2);
    CHECK(testing::approx(a.getComponent<Position>()->x, 3.0f));
    CHECK(testing::approx(b.getComponent<Position>()->x, 7.0f));
    using Shown = Query<Position, Any<Velocity, Health>, Excluding<Hidden>>;
    static_assert(std::tuple_size_v<std::remove_cvref_t<
                      decltype(*reg.query<Shown>().components().begin())>> ==
                  3);
    rows = 0;

    for (const auto& [position, velocity, health] :
         reg.query<Shown>().components())
    {
      static_assert(std::is_same_v<decltype(velocity), Velocity* const>);
      rows += &position == a.getComponent<Position>()
                  ? (velocity && health ? 1 : 100)
                  : (velocity && !health ? 10 : 100);
    }

    CHECK(rows == 11);

    for (auto [velocity] : reg.query<const Velocity>().components())
      static_assert(std::is_same_v<decltype(velocity), const Velocity&>);

    sum = 0.0f;

    for (Velocity& velocity : reg.query<Velocity>().components())
      sum += velocity.dx;

    CHECK(testing::approx(sum, 6.0f));

    // Empty lists and an empty view go through nothing.
    rows = 0;

    for (auto [position, health, hidden] :
         reg.query<Position, Health, Hidden>().components())
      ++rows;

    for (Enemy& enemy : reg.query<Enemy>())
      ++rows;

    const QueryView<Position, Velocity> none;

    for (auto [position, velocity] : none.components())
      ++rows;

    CHECK(rows == 0);
  }

  TEST("a const component should be the plain component in every term and "
       "lookup")
  {
    Registry reg;
    AliasSystem& alias = reg.addSystem<AliasSystem>();
    ConstSystem& constant = reg.addSystem<ConstSystem>();
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>();
    a.addComponent<Velocity>(Velocity{2.0f, 0.0f});
    b.addComponent<Position>();
    b.addComponent<Health>(Health{5});
    c.addComponent<Position>();
    c.addComponent<Velocity>();
    c.addComponent<Hidden>();
    reg.flushEntities();

    // Any<const A> binds const A* and shares Any<A>'s list.
    CHECK(&reg.query<Position, Any<const Velocity, Health>>().entities() ==
          &reg.query<Position, Any<Velocity, Health>>().entities());
    int rows = 0;

    for (auto [entity, position, velocity, health] :
         reg.query<Position, Any<const Velocity, Health>>())
    {
      static_assert(std::is_same_v<decltype(velocity), const Velocity*>);
      static_assert(std::is_same_v<decltype(health), Health*>);
      rows += velocity == entity.getComponent<Velocity>() ? 1 : 100;
    }

    CHECK(rows == 3);
    // Excluding<const A> excludes A.
    CHECK(&reg.query<Position, Excluding<const Hidden>>().entities() ==
          &reg.query<Position, Excluding<Hidden>>().entities());
    CHECK(reg.query<Position, Excluding<const Hidden>>().size() == 2u);
    // registerComponent<const A> follows A's list; getEntities<const A> of
    // a system registered with A binds const A&.
    CHECK(&constant.getEntities().entities() ==
          &reg.query<Velocity>().entities());
    rows = 0;

    for (const Velocity& velocity : alias.getEntities<const Velocity>())
      rows += &velocity == a.getComponent<Velocity>() ? 1 : 100;

    CHECK(rows == 1);

    for (auto [entity, velocity] : alias.getEntities<const Velocity>())
      static_assert(std::is_same_v<decltype(velocity), const Velocity&>);

    // Lookups and tests of const A are of A.
    CHECK(a.matches<const Velocity>());
    CHECK(!b.matches<const Velocity>());
    CHECK(a.hasComponent<const Velocity>());
    CHECK(!b.hasComponent<const Velocity>());
    const Velocity* read = a.getComponent<const Velocity>();
    CHECK(read != nullptr && read == a.getComponent<Velocity>());
    CHECK(b.getComponent<const Velocity>() == nullptr);
    CHECK(Component<const Velocity>::getId() == Component<Velocity>::getId());
    // The registry's reads take T's storage and give const.
    const Velocity* found = reg.find<const Velocity>(a.getId());
    CHECK(found != nullptr && found == a.getComponent<Velocity>());
    CHECK(reg.find<const Velocity>(b.getId()) == nullptr);
    const Registry::Finder<const Velocity> velocities =
        reg.finder<const Velocity>();
    CHECK(velocities(a.getId()) == found);
    CHECK(velocities(b.getId()) == nullptr);
    CHECK(&velocities.held(a.getId()) == found);
    static_assert(
        std::is_same_v<decltype(velocities.held(0)), const Velocity&>);
    // These don't compile, so they aren't tested here: const on a group or
    // list (query<const Query<...>>(): QueryTerm's static_assert says to put
    // it on the components inside), and adding or removing a const component
    // (add's and removeComponent's static_asserts).
  }

  TEST("getEntities should view the system's list, its rows unpacking the "
       "terms asked for when the registered ones imply them")
  {
    Registry reg;
    AliasSystem& sys = reg.addSystem<AliasSystem>();
    Entity a = reg.createEntity(), b = reg.createEntity(),
           c = reg.createEntity();
    a.addComponent<Position>();
    a.addComponent<Velocity>(Velocity{1.0f, 0.0f});
    b.addComponent<Position>();
    b.addComponent<Velocity>();
    b.addComponent<Hidden>();
    c.addComponent<Position>();
    reg.flushEntities();
    CHECK(&sys.getEntities().entities() ==
          &reg.query<AliasSystem::Entities>().entities());
    CHECK(&sys.getEntities<AliasSystem::Entities>().entities() ==
          &sys.getEntities().entities());

    int rows = 0;

    for (const Entity& entity : sys.getEntities())
      rows += entity == a ? 1 : 100;

    CHECK(rows == 1);

    for (auto [entity, position, velocity] :
         sys.getEntities<AliasSystem::Entities>())
      position.x = velocity.dx;

    CHECK(testing::approx(a.getComponent<Position>()->x, 1.0f));
    rows = 0;

    for (auto [entity, velocity] : sys.getEntities<Velocity>())
    {
      static_assert(std::is_same_v<decltype(velocity), Velocity&>);
      rows += &velocity == a.getComponent<Velocity>() ? 1 : 100;
    }

    CHECK(rows == 1);
    CHECK(sys.getEntities<Excluding<Hidden>>().size() == 1u);

    // An Any group through the system's own.
    EitherSystem& either = reg.addSystem<EitherSystem>();
    Entity hurt = reg.createEntity();
    hurt.addComponent<Position>();
    hurt.addComponent<Health>();
    reg.flushEntities();
    rows = 0;

    for (auto [entity, velocity, health] :
         either.getEntities<Any<Velocity, Health>>())
    {
      ++rows;
      const bool exactlyOne = (velocity != nullptr) != (health != nullptr);
      CHECK(exactlyOne);
    }

    CHECK(rows == 3); // a, b and hurt
    CHECK(either.getEntities<Position>().size() == 3u);

    // Terms it can't vouch for: logged once, an empty view.
    ErrorLog log;
    CHECK(sys.getEntities<Health>().empty());
    CHECK(log.errors.size() == 1u);
    CHECK(log.says("AliasSystem"));
    CHECK(log.says("Health"));
    CHECK(sys.getEntities<Health>().empty());
    CHECK(either.getEntities<Velocity>().empty());
    CHECK(log.errors.size() == 2u);
    CHECK(sys.getEntities<Health>().empty());
    CHECK(log.errors.size() == 2u);
  }

  TEST("implies should tell whether one signature's entities all match "
       "another's terms")
  {
    // Required terms: a subset is implied, a superset isn't.
    CHECK(signatureOf<Position, Velocity>().implies(signatureOf<Position>()));
    CHECK(!signatureOf<Position>().implies(signatureOf<Position, Velocity>()));
    CHECK(signatureOf<>().implies(signatureOf<>()));
    // Exclusions must be excluded here too.
    CHECK(signatureOf<Position, Excluding<Hidden>>().implies(
        signatureOf<Excluding<Hidden>>()));
    CHECK(signatureOf<Position, Excluding<Hidden, Enemy>>().implies(
        signatureOf<Position, Excluding<Hidden>>()));
    CHECK(!signatureOf<Position>().implies(
        signatureOf<Position, Excluding<Hidden>>()));
    // An Any group met by a required term here.
    CHECK(signatureOf<Position, Velocity>().implies(
        signatureOf<Any<Velocity, Health>>()));
    CHECK(
        !signatureOf<Position>().implies(signatureOf<Any<Velocity, Health>>()));
    // An Any group holding this one's whole group.
    CHECK(signatureOf<Any<Velocity, Health>>().implies(
        signatureOf<Any<Velocity, Health, Enemy>>()));
    CHECK(!signatureOf<Any<Velocity, Health, Enemy>>().implies(
        signatureOf<Any<Velocity, Health>>()));
    CHECK(
        !signatureOf<Any<Velocity, Health>>().implies(signatureOf<Velocity>()));
    // A canonical Any of one is a required term, either way round.
    CHECK(signatureOf<Any<Velocity>>().implies(signatureOf<Velocity>()));
    CHECK(signatureOf<Velocity>().implies(signatureOf<Any<Velocity>>()));
  }

#ifndef NDEBUG
  TEST("changing a list's own components in its loop should log once and end "
       "the loop (debug builds)")
  {
    Registry reg;

    for (int i = 0; i < 3; ++i)
      reg.createEntity().addComponent<Position>();

    reg.flushEntities();
    ErrorLog log;

    int visited = 0;

    for (const Entity& entity : reg.query<Position, Excluding<Hidden>>())
    {
      ++visited;
      Entity(entity).addComponent<Hidden>();
    }

    CHECK(visited == 1);
    CHECK(log.errors.size() == 1u);
    CHECK(log.says("query list changed"));
    CHECK(log.says("Hidden"));
    CHECK(log.says("no system"));

    // A component the list doesn't name changes nothing.
    visited = 0;

    for (const Entity& entity : reg.query<Position>())
    {
      ++visited;
      Entity(entity).addComponent<Velocity>();
    }

    CHECK(visited == 3);
    CHECK(log.errors.size() == 1u);

    // A system's own list names the system.
    for (const Entity& entity : reg.entities())
      Entity(entity).removeComponent<Hidden>();

    AliasSystem& sys = reg.addSystem<AliasSystem>();
    CHECK(sys.getEntities().size() == 3u);
    visited = 0;

    for (const Entity& entity : sys.getEntities())
    {
      ++visited;
      Entity(entity).addComponent<Hidden>();
    }

    CHECK(visited == 1);
    CHECK(log.errors.size() == 2u);
    CHECK(log.says("AliasSystem (its entities)"));

    // Rows without their entity check the same way.
    visited = 0;

    for (const Entity& entity : reg.entities())
      Entity(entity).removeComponent<Hidden>();

    for (auto [position] :
         reg.query<Position, Excluding<Hidden>>().components())
    {
      ++visited;

      for (const Entity& entity : reg.entities())
        Entity(entity).addComponent<Hidden>();

      position.x = 1.0f;
    }

    CHECK(visited == 1);
    CHECK(log.errors.size() == 3u);

    for (const Entity& entity : reg.entities())
      Entity(entity).removeComponent<Hidden>();

    visited = 0;

    // Another list, as the logger folds a repeated message into a count.
    for (Position& position : reg.query<Position, Excluding<Hidden, Enemy>>())
    {
      ++visited;

      for (const Entity& entity : reg.entities())
        Entity(entity).addComponent<Hidden>();

      position.x = 1.0f;
    }

    CHECK(visited == 1);
    CHECK(log.errors.size() == 4u);
  }
#endif

  TEST("expect should pass a component silently and log a missing one with "
       "where, which entity and what")
  {
    Registry reg;
    Entity e = reg.createEntity();
    e.addComponent<Health>();
    ErrorLog log;
    // sfs-ignore-next-line(component-pointer)
    CHECK(expect(e.getComponent<Health>(), e));
    CHECK(log.errors.empty());
    const int line = __LINE__ + 2;
    // sfs-ignore-next-line(component-pointer)
    CHECK(!expect(e.getComponent<Velocity>(), e));
    CHECK(log.errors.size() == 1u);
    CHECK(log.says("ecsTests.cpp:" + std::to_string(line) + ":"));
    CHECK(log.says("entity " + std::to_string(e.getId()) + " has no"));
    CHECK(log.says("Velocity"));
    // sfs-ignore-next-line(component-pointer)
    CHECK(!expect(Entity{}.getComponent<Health>(), Entity{}));
    CHECK(log.errors.size() == 2u);
  }

  TEST("a failing expect should report once per call site")
  {
    Registry reg;
    Entity bare = reg.createEntity();
    detail::forgetExpectFailures();
    ErrorLog log;

    for (int i = 0; i < 3; ++i)
      CHECK(!expectHealth(bare));

    CHECK(log.errors.size() == 1u);
    CHECK(log.says("has no"));
    // Another site reports on its own.
    // sfs-ignore-next-line(component-pointer)
    CHECK(!expect(bare.getComponent<Velocity>(), bare));
    CHECK(log.errors.size() == 2u);
    // Forgotten (as a new run), the first site reports again.
    detail::forgetExpectFailures();
    CHECK(!expectHealth(bare));
    CHECK(log.errors.size() == 3u);
  }

  TEST("in development a failing expect should show the error dialog once per "
       "call site, unless SFS_NO_ERROR_DIALOG is set")
  {
    Registry reg;
    Entity bare = reg.createEntity();
    const bool wasEnabled = debugFeatures::enabled();
    debugFeatures::allow(true);
    std::vector<std::string> shown;
    setErrorDialog([&shown](const std::string& message)
                   { shown.push_back(message); });
    ErrorLog log;
    {
      const testing::ScopedEnvironment dialogs("SFS_NO_ERROR_DIALOG", nullptr);
      detail::forgetExpectFailures();
      CHECK(!expectHealth(bare));
      CHECK(!expectHealth(bare));
      CHECK(shown.size() == (debugFeatures::compiled() ? 1u : 0u));
      CHECK(
          (shown.empty() || shown.front().find("has no") != std::string::npos));
      CHECK((shown.empty() ||
             shown.front().find("carries on") != std::string::npos));
    }
    {
      const testing::ScopedEnvironment dialogs("SFS_NO_ERROR_DIALOG", "1");
      detail::forgetExpectFailures();
      Logger::flush(); // the same line again isn't folded into the last
      const std::size_t before = shown.size();
      CHECK(!expectHealth(bare));
      CHECK(shown.size() == before); // a log line only
      CHECK(log.errors.size() == 2u);
    }
    setErrorDialog({});
    debugFeatures::allow(wasEnabled);
  }

  TEST("in release a failing expect should log once per call site and fall "
       "back, with no dialog and no abort")
  {
    Registry reg;
    Entity bare = reg.createEntity();
    const bool wasEnabled = debugFeatures::enabled();
    debugFeatures::allow(false);
    std::size_t shown = 0;
    setErrorDialog([&shown](const std::string&) { ++shown; });
    const testing::ScopedEnvironment dialogs("SFS_NO_ERROR_DIALOG", nullptr);
    const testing::ScopedEnvironment abort("SFS_EXPECT_ABORT", "1");
    detail::forgetExpectFailures();
    ErrorLog log;
    CHECK(!expectHealth(bare));
    CHECK(!expectHealth(bare));
    CHECK(log.errors.size() == 1u);
    CHECK(shown == 0u);
    setErrorDialog({});
    debugFeatures::allow(wasEnabled);
  }

#if defined(__linux__)
  TEST("in development SFS_EXPECT_ABORT=1 should make a failing expect abort "
       "(in a child process)")
  {
    if (debugFeatures::compiled())
    {
      Logger::flush();
      std::fflush(nullptr);
      const pid_t child = fork();

      if (child == 0)
      {
        setenv("SFS_EXPECT_ABORT", "1", 1);
        debugFeatures::allow(true);
        detail::forgetExpectFailures();
        Registry reg;
        const Entity bare = reg.createEntity();
        expectHealth(bare);
        _exit(0); // not aborted
      }

      int status = 0;
      CHECK(child > 0);
      CHECK(waitpid(child, &status, 0) == child);
      CHECK(WIFSIGNALED(status));
      CHECK((WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT));
    }
  }
#endif

  TEST("views, rows, typed walks and lookups should allocate nothing")
  {
    Registry reg;
    AliasSystem& sys = reg.addSystem<AliasSystem>();
    Entity root = reg.createEntity();
    root.addComponent<Position>();
    std::vector<Entity> made;

    for (int i = 0; i < 64; ++i)
    {
      Entity e = reg.createEntity();
      e.addComponent<Position>();

      if (i % 2 == 0)
        e.addComponent<Velocity>();

      if (i % 3 == 0)
        e.addComponent<Health>();

      hierarchy::setParent(e, i < 32 ? root : made[i - 32]);
      made.push_back(e);
    }

    reg.flushEntities();

    float sum = 0.0f;
    std::size_t count = 0;
    const auto pass = [&]
    {
      for (auto [entity, position, velocity, health] :
           reg.query<Position, Any<Velocity, Health>>())
        sum += position.x + (velocity ? velocity->dx : 0.0f) +
               (health ? static_cast<float>(health->hp) : 0.0f);

      for (const Entity& entity : reg.query<Position>())
        count += entity.getId();

      for (auto [entity, position, velocity] :
           sys.getEntities<AliasSystem::Entities>())
        sum += position.x + velocity.dy;

      for (auto [child, position] : hierarchy::childrenOf<Position>(root))
        sum += position.y;

      for (auto [entity, velocity] : hierarchy::descendants<Velocity>(root))
        sum += velocity.dx;

      for (Position& position : reg.query<Position>())
        sum += position.y;

      for (auto [position, velocity] :
           reg.query<Position, Velocity>().components())
        sum += position.x + velocity.dx;

      for (const Position& position :
           hierarchy::childrenOf<const Position>(root))
        sum += position.x;

      for (auto [velocity] :
           hierarchy::descendants<Velocity>(root).components())
        sum += velocity.dy;

      count += hierarchy::findChild<Health>(root).isValid() ? 1 : 0;
      count += hierarchy::findDescendant<Velocity, Health>(root).isValid();

      for (const Entity& entity : made)
      {
        if (const Velocity* velocity = entity.getComponent<Velocity>())
          sum += velocity->dx;

        count += entity.hasComponent<Health>() + entity.isValid();
        count += entity.matches<Position, Any<Velocity, Health>>();
      }
    };
    pass(); // makes the lists and the terms' signatures

    MemoryMetrics& metrics = getMemoryMetrics();
    const std::size_t probe = metrics.allocationCount.load();
    {
      ScopedMemoryTracking track(MemoryTrackingPhase::Update);
      int* volatile block = new int(1);
      delete block;
    }

    if (metrics.allocationCount.load() == probe)
      std::fprintf(stderr,
                   "      note: allocation tracking is off in this build; "
                   "nothing to count\n");
    else
    {
      const std::size_t before = metrics.allocationCount.load();
      {
        ScopedMemoryTracking track(MemoryTrackingPhase::Update);
        pass();
      }
      CHECK(metrics.allocationCount.load() == before);
    }

    CHECK(count > 0u);
  }

  TEST("getSystem on a missing system should be a fatal error naming it")
  {
    Registry reg;
    const std::string message =
        fatalMessage([&] { (void)reg.getSystem<MovementSystem>(); });
    CHECK(message.find("MovementSystem") != std::string::npos);
  }

  TEST("more component types than MAX_COMPONENTS should be a fatal error")
  {
    // However many the program has registered so far, this many more is past
    // the limit.
    const std::string message = fatalMessage(
        [] {
          registerNumbered(std::make_integer_sequence<int, MAX_COMPONENTS>());
        });
    CHECK(message.find("MAX_COMPONENTS") != std::string::npos);
    CHECK(message.find("Numbered") != std::string::npos);
  }

  return testing::report("ecsTests");
}
