#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/events/eventQueue.h"
#include "engine/core/events/eventRows.h"
#include "engine/core/events/events.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/allocationMetrics.h"

#include <cstdio>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// A system's events (EventVerbs): handlers registered in create() with
// events().on<E>() and its siblings, run before update() and freed with the
// system; consumers made in create(), one span per update; events kept until
// every consumer has passed them, and the cap (docs/core/events).

using namespace sfs;

namespace
{

// A response handler that does nothing, for requesters that only ask.
constexpr auto IGNORED = [](const Entity&, const auto&) {};

struct [[sfs::event_news]] PingEvent
{
  int value = 0;
};

struct [[sfs::event_news]] JobEvent
{
  int value = 0;
};

struct [[sfs::event_entity_news]] OrderEvent
{
  int value = 0;
};

// One type per test that checks its own once-per-type log lines or counts.
struct [[sfs::event_news]] DisabledEvent
{
  int value = 0;
};
struct [[sfs::event_news]] HookedEvent
{
  int value = 0;
};
struct [[sfs::event_news]] HookedLaterEvent
{
  int value = 0;
};
struct [[sfs::event_news]] RenderedEvent
{
  int value = 0;
};
struct [[sfs::event_news]] CappedEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] LatestCappedEvent
{
  int value = 0;
};
struct [[sfs::event_news]] LookupEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] LookupLatestEvent
{
  int value = 0;
};
struct [[sfs::event_news]] MadeLateEvent
{
  int value = 0;
};
struct [[sfs::event_news]] OwnerlessEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] SentWhileEvent
{
  int value = 0;
};
struct [[sfs::event_news]] ChainEvent
{
  int depth = 0;
};
struct [[sfs::event_entity_news]] KeyedChainEvent
{
  int value = 0;
};
struct [[sfs::event_news]] LateReadEvent
{
  int value = 0;
};
struct [[sfs::event_news]] OutlivedEvent
{
  int value = 0;
};
struct [[sfs::event_news]] StopEvent
{
  int value = 0;
};
struct [[sfs::event_news]] SkippedEvent
{
  int value = 0;
};
struct [[sfs::event_news]] CountedEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] KeyedSlowEvent
{
  int value = 0;
};
struct [[sfs::event_news]] HandledEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] HandledKeyedEvent
{
  int value = 0;
};
struct [[sfs::event_news]] LateHandlerEvent
{
  int value = 0;
};
struct [[sfs::event_news]] AlarmEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] AlertEvent
{
  int value = 0;
};
struct [[sfs::event_entity_news]] TwiceEvent
{
  int value = 0;
};
struct [[sfs::event_news]] GoneOwnerEvent
{
  int value = 0;
};
struct [[sfs::event_news]] TornDownEvent
{
  int value = 0;
};
struct [[sfs::event_response]] AskedResponse
{
  int value = 0;
};
struct [[sfs::event_request(AskedResponse)]] AskedRequest
{
  int value = 0;
};

// Collects what is logged while it lives.
struct LogCapture
{
  std::vector<std::pair<Logger::Level, std::string>> lines;
  Logger::SinkId sink;

  LogCapture()
  {
    Logger::flush();
    sink =
        Logger::addSink([this](Logger::Level level, const std::string& message)
                        { lines.emplace_back(level, message); });
  }
  ~LogCapture()
  {
    Logger::removeSink(sink);
    Logger::flush();
  }
  LogCapture(const LogCapture&) = delete;
  LogCapture& operator=(const LogCapture&) = delete;

  int count(Logger::Level level, std::string_view part) const
  {
    int found = 0;

    for (const auto& [at, line] : lines)
      if (at == level && line.find(part) != std::string::npos)
        ++found;

    return found;
  }
};

// A system whose create(), update(), lateUpdate(), render() and hook run
// what a test gives them, with its event calls made public for the test.
// A test's handles are declared after its registry, so they go before the
// systems that own them.
class Probe : public System
{
public:
  /** @param setUp what it does in create(): make its handles */
  explicit Probe(std::function<void(Probe&)> setUp = {})
      : m_setUp(std::move(setUp))
  {
  }

  using EventVerbs::consumer;
  using EventVerbs::events;
  using EventVerbs::requester;
  using EventVerbs::send;

  /**
   * What its handlers saw, by name: they capture only the probe, so a test
   * checks what they noted here.
   */
  std::map<std::string, std::vector<int>> notes;

  std::function<void(Probe&)> body;
  std::function<void(Probe&)> late;
  std::function<void(Probe&)> hook;
  std::function<void(Probe&)> drawn;

  /** Runs render() as a render system would. */
  void renderNow() { render(); }
  /** Runs update() directly, as a host shouldn't. */
  void updateNow() { update(0.0); }

protected:
  void create() override
  {
    registerComponent<int>();

    if (m_setUp)
      m_setUp(*this);
  }
  void update(double) override
  {
    if (body)
      body(*this);
  }
  void lateUpdate(double) override
  {
    if (late)
      late(*this);
  }
  void render() override
  {
    if (drawn)
      drawn(*this);
  }
  void onEntityAdded(const Entity&) override
  {
    if (hook)
      hook(*this);
  }

private:
  std::function<void(Probe&)> m_setUp;
};

// A probe of another type, so a registry can hold two.
class OtherProbe : public Probe
{
public:
  using Probe::Probe;
};

// A system that keeps its consumer of E as a member.
template <typename TEvent>
class Holder : public System
{
public:
  EventConsumer<TEvent> events;

protected:
  void create() override { events = consumer<TEvent>(); }
};

// A guard post whose handlers are its member functions: alarms on their
// own, alerts about one guard, and a const member that only looks.
class GuardPost : public System
{
public:
  std::vector<int> alarms;
  std::vector<std::size_t> alarmBatches;
  std::vector<std::pair<Entity, int>> alerts;
  std::vector<int> newest;
  std::vector<std::size_t> newestBatches;
  mutable int looked = 0;

protected:
  void create() override
  {
    events().on<AlarmEvent>(this, &GuardPost::onAlarm);
    events().onRange<AlarmEvent>(this, &GuardPost::onAlarms);
    events().on<AlarmEvent>(this, &GuardPost::look);
    events().on<AlertEvent>(this, &GuardPost::onAlert);
    events().onLatest<AlertEvent>(this, &GuardPost::onNewestAlert);
    events().onLatestRange<AlertEvent>(this, &GuardPost::onNewestAlerts);
  }
  void update(double) override {}

private:
  void look(const AlarmEvent&) const { ++looked; }
  void onAlarm(const AlarmEvent& alarm) { alarms.push_back(alarm.value); }
  void onAlarms(EventRange<AlarmEvent> batch)
  {
    alarmBatches.push_back(batch.size());
  }
  void onAlert(const Entity& guard, const AlertEvent& alert)
  {
    alerts.emplace_back(guard, alert.value);
  }
  void onNewestAlert(const Entity&, const AlertEvent& alert)
  {
    newest.push_back(alert.value);
  }
  void onNewestAlerts(LatestEventRange<AlertEvent> batch)
  {
    newestBatches.push_back(batch.size());
  }
};

// Registers handlers more than once: a member function, a static member
// function and a lambda. Only the first of each runs.
class Twice : public System
{
public:
  int handled = 0;
  int lambdas = 0;
  static inline int statics = 0;

protected:
  void create() override
  {
    events().on<TwiceEvent>(this, &Twice::onTwice);
    events().on<TwiceEvent>(this, &Twice::onTwice);
    // As another kind it's the same handler too.
    events().onLatest<TwiceEvent>(this, &Twice::onTwice);

    for (int i = 0; i < 2; ++i)
      events().on<TwiceEvent>(
          this, [this](const Entity&, const TwiceEvent&) { ++lambdas; });

    events().on<TwiceEvent>(this, &Twice::onStatic);
    events().onLatest<TwiceEvent>(this, &Twice::onStatic);
  }
  void update(double) override {}

private:
  static void onStatic(const Entity&, const TwiceEvent&) { ++statics; }
  void onTwice(const Entity&, const TwiceEvent&) { ++handled; }
};

// A set-up that makes `into` a consumer of TEvent.
template <typename TEvent>
std::function<void(Probe&)> consuming(EventConsumer<TEvent>& into)
{
  return [&into](Probe& probe) { into = probe.consumer<TEvent>(); };
}

// One frame boundary, as Scene::update() makes it.
void frame(Registry& registry)
{
  registry.flushEntities();
  registry.events().update();
}

// Runs a probe's update once with `body`.
void run(Registry& registry,
         Probe& probe,
         std::function<void(Probe&)> body = {})
{
  probe.body = std::move(body);
  registry.updateSystem(probe, 0.0);
  probe.body = {};
}

// The values a probe's update reads from `consumer`.
template <typename TEvent>
std::vector<int>
values(Registry& registry, Probe& probe, EventConsumer<TEvent>& consumer)
{
  std::vector<int> got;
  run(registry,
      probe,
      [&](Probe&)
      {
        for (const TEvent& event : consumer.read())
          got.push_back(event.value);
      });
  return got;
}

// The values a probe's update reads with readLatest() from `consumer`.
template <typename TEvent>
std::vector<int>
latest(Registry& registry, Probe& probe, EventConsumer<TEvent>& consumer)
{
  std::vector<int> got;
  run(registry,
      probe,
      [&](Probe&)
      {
        for (auto [entity, event] : consumer.readLatest())
          got.push_back(event.value);
      });
  return got;
}

// The stats of the type whose name ends with `name`.
EventStats statsOf(Registry& registry, std::string_view name)
{
  std::vector<EventStats> stats;
  registry.events().stats(stats);

  for (const EventStats& type : stats)
    if (type.type.ends_with(name))
      return type;

  return {};
}

// The kept count of the type whose name ends with `name`.
std::size_t kept(Registry& registry, std::string_view name)
{
  return statsOf(registry, name).kept;
}

// Whether allocations are counted in this build (a static engine build).
bool tracking()
{
  MemoryMetrics& metrics = getMemoryMetrics();
  const std::size_t probe = metrics.allocationCount.load();
  {
    ScopedMemoryTracking track(MemoryTrackingPhase::Update);
    int* volatile block = new int(1);
    delete block;
  }
  return metrics.allocationCount.load() != probe;
}

} // namespace

int main()
{
  TEST("read should give the same span within an update, a new one each "
       "update and lateUpdate")
  {
    Registry registry;
    EventConsumer<PingEvent> pings;
    Probe& probe = registry.addSystem<Probe>(consuming(pings));
    registry.events().send(PingEvent{1});
    std::vector<int> first;
    std::vector<int> second;
    run(registry,
        probe,
        [&](Probe& p)
        {
          for (const PingEvent& ping : pings.read())
            first.push_back(ping.value);

          p.send(PingEvent{2});

          for (const PingEvent& ping : pings.read())
            second.push_back(ping.value);
        });
    CHECK((first == std::vector<int>{1}));
    CHECK((second == std::vector<int>{1}));
    std::vector<int> late;
    probe.late = [&](Probe&)
    {
      for (const PingEvent& ping : pings.read())
        late.push_back(ping.value);
    };
    registry.lateUpdateSystem(probe, 0.0);
    probe.late = {};
    CHECK((late == std::vector<int>{2}));
    CHECK(values(registry, probe, pings).empty());
  }

  TEST("a system added after sends should see the events still kept")
  {
    Registry registry;
    registry.events().send(PingEvent{1});
    frame(registry);
    registry.events().send(PingEvent{2});
    EventConsumer<PingEvent> pings;
    Probe& probe = registry.addSystem<Probe>(consuming(pings));
    CHECK((values(registry, probe, pings) == std::vector<int>{1, 2}));
  }

  TEST("a consumer or requester made outside create() should be logged and "
       "receive nothing")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>();
    LogCapture log;
    EventConsumer<MadeLateEvent> late;
    EventRequester<AskedRequest> asker;
    run(registry,
        probe,
        [&](Probe& p)
        {
          late = p.consumer<MadeLateEvent>();
          asker = p.requester<AskedRequest>().onResponse(IGNORED);
        });
    CHECK(!late.valid());
    CHECK(!asker.valid());
    registry.events().send(MadeLateEvent{1});
    CHECK(values(registry, probe, late).empty());
    CHECK(log.count(Logger::Level::Error, "Probe made a consumer of") == 1);
    CHECK(log.count(Logger::Level::Error, "outside create()") == 1);
  }

  TEST("a handler registered outside its owner's set-up should be logged "
       "and refused")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>();
    LogCapture log;
    run(registry,
        probe,
        [](Probe& p)
        {
          p.events().on<OwnerlessEvent>(
              &p, [&p](const OwnerlessEvent&) { p.notes["ran"].push_back(1); });
        });
    registry.events().send(OwnerlessEvent{1});
    run(registry, probe);
    CHECK(probe.notes["ran"].empty());
    CHECK(statsOf(registry, "::OwnerlessEvent").consumers == 0u);
    CHECK(log.count(Logger::Level::Error, "outside its set-up") == 1);
  }

  TEST("on<E>() should run for each new event before update(), in the "
       "owner's span, and not at all when nothing is new")
  {
    Registry registry;
    EventConsumer<HandledEvent> handled;
    Probe& probe = registry.addSystem<Probe>(
        [&handled](Probe& p)
        {
          handled = p.consumer<HandledEvent>();
          p.events().on<HandledEvent>(&p,
                                      [&p](const HandledEvent& event)
                                      {
                                        p.notes["seen"].push_back(event.value);
                                        p.notes["order"].push_back(0);
                                      });
        });
    registry.events().send(HandledEvent{1});
    registry.events().send(HandledEvent{2});
    std::size_t readInUpdate = 0;
    run(registry,
        probe,
        [&](Probe& p)
        {
          p.notes["order"].push_back(1);
          // The same span the handler got.
          readInUpdate = handled.read().size();
        });
    CHECK((probe.notes["seen"] == std::vector<int>{1, 2}));
    CHECK((probe.notes["order"] == std::vector<int>{0, 0, 1}));
    CHECK(readInUpdate == 2u);
    frame(registry);
    run(registry, probe);
    CHECK(probe.notes["seen"].size() == 2u);
    registry.events().send(HandledEvent{3});
    run(registry, probe);
    CHECK((probe.notes["seen"] == std::vector<int>{1, 2, 3}));
  }

  TEST("member functions of the owner should handle events as lambdas do, "
       "with the entity and without, const or not")
  {
    Registry registry;
    GuardPost& post = registry.addSystem<GuardPost>();
    const Entity a = registry.createEntity();
    const Entity b = registry.createEntity();
    registry.events().send(AlarmEvent{1});
    registry.events().send(AlarmEvent{2});
    registry.events().send(a, AlertEvent{10});
    registry.events().send(b, AlertEvent{20});
    registry.events().send(a, AlertEvent{30});
    registry.updateSystem(post, 0.0);
    CHECK((post.alarms == std::vector<int>{1, 2}));
    CHECK((post.alarmBatches == std::vector<std::size_t>{2}));
    CHECK(post.looked == 2);
    CHECK(post.alerts.size() == 3u);
    CHECK((post.alerts[0] == std::pair<Entity, int>{a, 10}));
    CHECK((post.alerts[1] == std::pair<Entity, int>{b, 20}));
    CHECK((post.alerts[2] == std::pair<Entity, int>{a, 30}));
    CHECK((post.newest == std::vector<int>{20, 30}));
    CHECK((post.newestBatches == std::vector<std::size_t>{2}));
    frame(registry);
    registry.updateSystem(post, 0.0);
    CHECK(post.alarms.size() == 2u);
    CHECK(post.alarmBatches.size() == 1u);
  }

  TEST("a handler registered again should be logged and refused, so it runs "
       "once")
  {
    LogCapture log;
    Registry registry;
    Twice& twice = registry.addSystem<Twice>();
    // The logger folds the repeats into one line.
    CHECK(log.count(Logger::Level::Warn, "registered the same") >= 1);
    CHECK(statsOf(registry, "::TwiceEvent").consumers == 3u);
    registry.events().send(registry.createEntity(), TwiceEvent{1});
    registry.updateSystem(twice, 0.0);
    CHECK(twice.handled == 1);
    CHECK(twice.lambdas == 1);
    CHECK(Twice::statics == 1);
  }

  TEST("onRange should get each update's events at once, and onLatest and "
       "onLatestRange each key's newest")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().onRange<HandledEvent>(
              &p,
              [&p](EventRange<HandledEvent> events) {
                p.notes["batches"].push_back(static_cast<int>(events.size()));
              });
          p.events().onLatest<HandledKeyedEvent>(
              &p,
              [&p](const Entity&, const HandledKeyedEvent& event)
              { p.notes["newest"].push_back(event.value); });
          p.events().onLatestRange<HandledKeyedEvent>(
              &p,
              [&p](LatestEventRange<HandledKeyedEvent> events) {
                p.notes["latestBatches"].push_back(
                    static_cast<int>(events.size()));
              });
          p.events().on<HandledKeyedEvent>(
              &p,
              [&p](const Entity&, const HandledKeyedEvent& event)
              { p.notes["all"].push_back(event.value); });
        });
    const Entity a = registry.createEntity();
    const Entity b = registry.createEntity();

    for (int i = 0; i < 3; ++i)
      registry.events().send(HandledEvent{i});

    registry.events().send(a, HandledKeyedEvent{1});
    registry.events().send(b, HandledKeyedEvent{2});
    registry.events().send(a, HandledKeyedEvent{3});
    run(registry, probe);
    CHECK((probe.notes["batches"] == std::vector<int>{3}));
    CHECK((probe.notes["newest"] == std::vector<int>{2, 3}));
    CHECK((probe.notes["latestBatches"] == std::vector<int>{2}));
    CHECK((probe.notes["all"] == std::vector<int>{1, 2, 3}));
    run(registry, probe);
    CHECK(probe.notes["batches"].size() == 1u);
    CHECK(probe.notes["latestBatches"].size() == 1u);
  }

  TEST("a request handler should answer through its Responder")
  {
    Registry registry;
    Probe& server = registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().on<AskedRequest>(
              &p,
              [&p](const Entity&,
                   const AskedRequest& request,
                   const Responder<AskedRequest>& responder)
              {
                p.notes["asked"].push_back(request.value);
                responder.respond(AskedResponse{request.value * 2});
              });
        });
    EventRequester<AskedRequest> asker;
    OtherProbe& client = registry.addSystem<OtherProbe>(
        [&asker](Probe& p)
        {
          asker = p.requester<AskedRequest>().onResponse(
              [&p](const Entity&, const AskedResponse& response)
              { p.notes["answers"].push_back(response.value); });
        });
    const Entity key = registry.createEntity();
    asker.request(key, AskedRequest{21});
    run(registry, server);
    run(registry, client);
    CHECK((server.notes["asked"] == std::vector<int>{21}));
    CHECK((client.notes["answers"] == std::vector<int>{42}));
    CHECK(!asker.waiting(key));
  }

  TEST("a moved consumer should keep its place, and a destroyed one stop "
       "holding events")
  {
    Registry registry;
    EventConsumer<HandledEvent> first;
    Probe& probe = registry.addSystem<Probe>(consuming(first));
    registry.events().send(HandledEvent{1});
    EventConsumer<HandledEvent> moved = std::move(first);
    CHECK(!first.valid());
    CHECK(moved.valid());
    CHECK(moved.unread() == 1u);
    CHECK(values(registry, probe, moved).size() == 1u);
    moved = EventConsumer<HandledEvent>();
    registry.events().send(HandledEvent{2});
    frame(registry);
    frame(registry);
    CHECK(statsOf(registry, "::HandledEvent").consumers == 0u);
    CHECK(kept(registry, "::HandledEvent") == 0u);
  }

  TEST("a handler registering another while handlers run should be refused")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().on<LateHandlerEvent>(
              &p,
              [&p](const LateHandlerEvent&)
              {
                p.notes["ran"].push_back(1);
                p.events().onRange<LateHandlerEvent>(
                    &p,
                    [&p](EventRange<LateHandlerEvent>)
                    { p.notes["late"].push_back(1); });
              });
        });
    LogCapture log;
    registry.events().send(LateHandlerEvent{1});
    run(registry, probe);
    registry.events().send(LateHandlerEvent{2});
    run(registry, probe);
    CHECK(probe.notes["ran"].size() == 2u);
    CHECK(probe.notes["late"].empty());
    CHECK(statsOf(registry, "::LateHandlerEvent").consumers == 1u);
    CHECK(log.count(Logger::Level::Error, "outside its set-up") == 1);
  }

  TEST("an owner going should free its handlers' slots and kept events, and "
       "a slot reused by another owner run only that owner's handler")
  {
    Registry registry;
    registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().on<GoneOwnerEvent>(&p,
                                        [&p](const GoneOwnerEvent&)
                                        { p.notes["first"].push_back(1); });
          p.events().onRange<GoneOwnerEvent>(
              &p,
              [&p](EventRange<GoneOwnerEvent>)
              { p.notes["firstRange"].push_back(1); });
        });
    registry.events().send(GoneOwnerEvent{1});
    CHECK(statsOf(registry, "::GoneOwnerEvent").consumers == 2u);
    registry.removeSystem<Probe>();
    CHECK(statsOf(registry, "::GoneOwnerEvent").consumers == 0u);
    frame(registry);
    frame(registry);
    CHECK(kept(registry, "::GoneOwnerEvent") == 0u);
    OtherProbe& second = registry.addSystem<OtherProbe>(
        [](Probe& p)
        {
          p.events().on<GoneOwnerEvent>(&p,
                                        [&p](const GoneOwnerEvent&)
                                        { p.notes["second"].push_back(1); });
        });
    registry.events().send(GoneOwnerEvent{2});
    run(registry, second);
    CHECK(second.notes["second"].size() == 1u);
    CHECK(statsOf(registry, "::GoneOwnerEvent").consumers == 1u);
  }

  TEST("handlers should go safely with their registry")
  {
    {
      Registry registry;
      Probe& probe = registry.addSystem<Probe>(
          [](Probe& p)
          {
            p.events().on<TornDownEvent>(&p,
                                         [&p](const TornDownEvent&)
                                         { p.notes["ran"].push_back(1); });
          });
      registry.events().send(TornDownEvent{1});
      run(registry, probe);
      CHECK(probe.notes["ran"].size() == 1u);
      registry.events().send(TornDownEvent{2});
    }
  }

  TEST("a read in lateUpdate() should start its own span, which the next "
       "update's reads then don't get")
  {
    Registry registry;
    EventConsumer<LateReadEvent> late;
    Probe& probe = registry.addSystem<Probe>(consuming(late));
    std::size_t readLate = 0;
    probe.late = [&](Probe&) { readLate += late.read().size(); };
    registry.events().send(LateReadEvent{1});
    registry.lateUpdateSystem(probe, 0.0);
    CHECK(readLate == 1u);
    CHECK(values(registry, probe, late).empty());
    probe.late = {};
  }

  TEST("a consumer that outlives its owning system should go safely")
  {
    EventConsumer<OutlivedEvent> outlived;
    Registry registry;
    registry.addSystem<Probe>(consuming(outlived));
    registry.removeSystem<Probe>();
    registry.events().send(OutlivedEvent{1});
    CHECK(outlived.valid());
    CHECK(outlived.read().size() == 1u);
    outlived = EventConsumer<OutlivedEvent>();
    CHECK(!outlived.valid());
  }

  TEST("a handler that disables its system should stop that update")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().on<StopEvent>(
              &p, [&p](const StopEvent&) { p.setEnabled(false); });
        });
    int updates = 0;
    registry.events().send(StopEvent{1});
    run(registry, probe, [&](Probe&) { ++updates; });
    CHECK(updates == 0);
  }

  TEST("skip() should pass this update's span too")
  {
    Registry registry;
    EventConsumer<SkippedEvent> skipped;
    Probe& probe = registry.addSystem<Probe>(consuming(skipped));
    registry.events().send(SkippedEvent{1});
    std::size_t before = 0;
    std::size_t after = 1;
    run(registry,
        probe,
        [&](Probe&)
        {
          before = skipped.read().size();
          skipped.skip();
          after = skipped.read().size();
        });
    CHECK(before == 1u);
    CHECK(after == 0u);
  }

  TEST("a disabled system should get every event once it's enabled again")
  {
    Registry registry;
    EventConsumer<DisabledEvent> disabled;
    Probe& probe = registry.addSystem<Probe>(consuming(disabled));
    probe.setEnabled(false);

    for (int i = 0; i < 5; ++i)
    {
      registry.events().send(DisabledEvent{i});
      frame(registry);
    }

    probe.setEnabled(true);
    CHECK(
        (values(registry, probe, disabled) == std::vector<int>{0, 1, 2, 3, 4}));
    frame(registry);
    CHECK(kept(registry, "::DisabledEvent") == 0u);
  }

  TEST("a system that reads late should miss nothing, and the queue keep "
       "only what it hasn't passed")
  {
    Registry registry;
    EventConsumer<JobEvent> fastJobs;
    EventConsumer<JobEvent> slowJobs;
    Probe& fast = registry.addSystem<Probe>(consuming(fastJobs));
    Probe& slow = registry.addSystem<Probe>(consuming(slowJobs));

    for (int i = 0; i < 10; ++i)
    {
      registry.events().send(JobEvent{i});
      values(registry, fast, fastJobs);
      frame(registry);
    }

    CHECK(kept(registry, "::JobEvent") == 10u);
    CHECK(values(registry, slow, slowJobs).size() == 10u);
    frame(registry);
    CHECK(kept(registry, "::JobEvent") == 0u);
  }

  TEST("past the cap the oldest events should be dropped, naming the "
       "consumer that holds them, and counted as its misses")
  {
    Registry registry;
    registry.events().setMaxKept(4);
    EventConsumer<CappedEvent> capped;
    Probe& stuck = registry.addSystem<Probe>(consuming(capped));
    stuck.setEnabled(false);
    LogCapture log;

    for (int i = 0; i < 10; ++i)
      registry.events().send(CappedEvent{i});

    frame(registry);
    stuck.setEnabled(true);
    CHECK((values(registry, stuck, capped) == std::vector<int>{6, 7, 8, 9}));
    CHECK(log.count(Logger::Level::Error, "Probe, which hasn't read them") ==
          1);
    CHECK(log.count(Logger::Level::Warn, "Probe missed 6") == 1);
    CHECK(log.count(Logger::Level::Warn, "while it was disabled") == 1);
    CHECK(statsOf(registry, "::CappedEvent").missed == 6u);
  }

  TEST("a latest consumer should count as missed the current events the cap "
       "drops")
  {
    Registry registry;
    registry.events().setMaxKept(2);
    EventConsumer<LatestCappedEvent> reader;
    EventConsumer<LatestCappedEvent> held;
    Probe& stuck = registry.addSystem<Probe>(consuming(reader));
    latest(registry, stuck, reader);
    // A consumer that holds every event, so the cap is what drops them.
    Probe& holder = registry.addSystem<Probe>(consuming(held));
    holder.setEnabled(false);

    for (int i = 0; i < 5; ++i)
      registry.events().send(registry.createEntity(), LatestCappedEvent{i});

    frame(registry);
    // The latest consumer misses the 3 current ones now; the holder counts
    // its own when it next reads.
    CHECK(statsOf(registry, "::LatestCappedEvent").missed == 3u);
  }

  TEST("a removed system should stop holding its types' events")
  {
    Registry registry;
    registry.addSystem<Holder<PingEvent>>();
    registry.events().send(PingEvent{1});
    frame(registry);
    frame(registry);
    EventStats stats = statsOf(registry, "::PingEvent");
    CHECK((stats.kept == 1u && stats.consumers == 1u));
    registry.removeSystem<Holder<PingEvent>>();
    frame(registry);
    frame(registry);
    stats = statsOf(registry, "::PingEvent");
    CHECK((stats.kept == 0u && stats.consumers == 0u));
  }

  TEST("hasUnconsumedEvents should say whether a consumer has events to read")
  {
    Registry registry;
    EventConsumer<OrderEvent> orders;
    Probe& probe = registry.addSystem<Probe>(consuming(orders));
    CHECK(!probe.hasUnconsumedEvents());
    registry.events().send(registry.createEntity(), OrderEvent{1});
    CHECK(probe.hasUnconsumedEvents());
    latest(registry, probe, orders);
    CHECK(!probe.hasUnconsumedEvents());
  }

  TEST("reading from a hook should be logged (builds without NDEBUG)")
  {
    Registry registry;
    EventConsumer<HookedEvent> hooked;
    Probe& probe = registry.addSystem<Probe>(consuming(hooked));
    LogCapture log;
    probe.hook = [&](Probe&) { hooked.read(); };
    registry.createEntity().addComponent<int>(1);
    registry.flushEntities();
#ifndef NDEBUG
    CHECK(log.count(Logger::Level::Error, "outside its update") == 1);
#else
    CHECK(log.count(Logger::Level::Error, "outside its update") == 0);
#endif
  }

  TEST("a hook, render() or direct update() after an update should get only "
       "what's new, never the update's events again")
  {
    Registry registry;
    EventConsumer<HookedLaterEvent> hooked;
    EventConsumer<RenderedEvent> rendered;
    Probe& probe = registry.addSystem<Probe>(
        [&](Probe& p)
        {
          hooked = p.consumer<HookedLaterEvent>();
          rendered = p.consumer<RenderedEvent>();
        });
    const auto readHooked = [&](std::vector<int>& into)
    {
      for (const HookedLaterEvent& event : hooked.read())
        into.push_back(event.value);
    };
    registry.events().send(HookedLaterEvent{1});
    std::vector<int> inUpdate;
    run(registry, probe, [&](Probe&) { readHooked(inUpdate); });
    CHECK((inUpdate == std::vector<int>{1}));
    // Same frame: an entity joins and the hook reads.
    std::vector<int> inHook;
    probe.hook = [&](Probe&) { readHooked(inHook); };
    registry.createEntity().addComponent<int>(1);
    registry.flushEntities();
    CHECK(inHook.empty());
    // Next frame, before the update: the hook reads only what's sent since.
    registry.events().update();
    registry.events().send(HookedLaterEvent{2});
    inHook.clear();
    registry.createEntity().addComponent<int>(2);
    registry.flushEntities();
    CHECK((inHook == std::vector<int>{2}));
    probe.hook = {};
    // render() and a direct update() likewise.
    registry.events().send(RenderedEvent{3});
    std::vector<int> seen;
    probe.drawn = [&](Probe&)
    {
      for (const RenderedEvent& event : rendered.read())
        seen.push_back(event.value);
    };
    run(registry, probe, probe.drawn);
    probe.renderNow();
    probe.body = probe.drawn;
    probe.updateNow();
    probe.body = {};
    CHECK((seen == std::vector<int>{3}));
  }

  TEST("superseded keyed events shouldn't be held by latest consumers")
  {
    Registry registry;
    EventConsumer<OrderEvent> orders;
    Probe& probe = registry.addSystem<Probe>(consuming(orders));
    latest(registry, probe, orders);
    probe.setEnabled(false);
    const Entity a = registry.createEntity();

    for (int i = 0; i < 5; ++i)
      registry.events().send(a, OrderEvent{i});

    frame(registry);
    CHECK(kept(registry, "::OrderEvent") == 1u);
    probe.setEnabled(true);
    CHECK((latest(registry, probe, orders) == std::vector<int>{4}));
  }

  TEST("read of a keyed type should give every event; readLatest the newest")
  {
    Registry registry;
    EventConsumer<OrderEvent> all;
    EventConsumer<OrderEvent> newest;
    Probe& probe = registry.addSystem<Probe>(
        [&](Probe& p)
        {
          all = p.consumer<OrderEvent>();
          newest = p.consumer<OrderEvent>();
        });
    const Entity a = registry.createEntity();
    registry.events().send(a, OrderEvent{1});
    registry.events().send(a, OrderEvent{2});
    std::vector<int> every;
    std::vector<int> last;
    run(registry,
        probe,
        [&](Probe&)
        {
          for (auto [entity, order] : all.read())
            every.push_back(order.value);

          for (auto [entity, order] : newest.readLatest())
            last.push_back(order.value);
        });
    CHECK((every == std::vector<int>{1, 2}));
    CHECK((last == std::vector<int>{2}));
  }

  TEST("compacting behind a slow consumer should keep keys beside their "
       "events")
  {
    Registry registry;
    EventConsumer<KeyedSlowEvent> slowEvents;
    EventConsumer<KeyedSlowEvent> offsetEvents;
    EventConsumer<KeyedSlowEvent> everyEvents;
    Probe& slow = registry.addSystem<Probe>(consuming(slowEvents));
    Probe& offset = registry.addSystem<Probe>(consuming(offsetEvents));
    Probe& every = registry.addSystem<Probe>(consuming(everyEvents));
    std::vector<Entity> keys;

    for (int i = 0; i < 4; ++i)
      keys.push_back(registry.createEntity());

    std::vector<int> read;
    std::vector<int> readOffset;
    std::vector<int> readEvery;
    bool keysMatch = true;
    const auto readInto = [&](Probe& reader,
                              EventConsumer<KeyedSlowEvent>& consumer,
                              std::vector<int>& into)
    {
      run(registry,
          reader,
          [&](Probe&)
          {
            for (auto [entity, event] : consumer.read())
            {
              into.push_back(event.value);
              keysMatch =
                  keysMatch &&
                  entity == keys[static_cast<std::size_t>(event.value % 4)];
            }
          });
    };
    int next = 0;

    for (int frameIndex = 0; frameIndex < 12; ++frameIndex)
    {
      for (int i = 0; i < 4; ++i, ++next)
        registry.events().send(
            keys[static_cast<std::size_t>(i)], KeyedSlowEvent{next});

      readInto(every, everyEvents, readEvery);

      // Two consumers read every third frame, a frame apart, so the head
      // stops between them and the buffer's front is erased behind it.
      if (frameIndex % 3 == 2)
        readInto(slow, slowEvents, read);

      if (frameIndex % 3 == 0)
        readInto(offset, offsetEvents, readOffset);

      frame(registry);
    }

    readInto(offset, offsetEvents, readOffset);
    std::vector<int> all;

    for (int i = 0; i < next; ++i)
      all.push_back(i);

    CHECK(readEvery == all);
    CHECK(read == all);
    CHECK(readOffset == all);
    CHECK(keysMatch);
  }

  TEST("sending a keyed type while going through its rows should keep each "
       "row's entity and event, and give the new ones next update")
  {
    Registry registry;
    EventConsumer<SentWhileEvent> sent;
    Probe& keyed = registry.addSystem<Probe>(consuming(sent));
    const Entity a = registry.createEntity();
    const Entity b = registry.createEntity();
    registry.events().send(a, SentWhileEvent{1});
    registry.events().send(b, SentWhileEvent{2});
    std::vector<std::pair<Entity, int>> seen;
    run(registry,
        keyed,
        [&](Probe& p)
        {
          for (auto [entity, event] : sent.readLatest())
          {
            for (int i = 0; i < 64; ++i)
              p.send(entity, SentWhileEvent{10 + i});

            // The row is read after the sends.
            seen.emplace_back(entity, event.value);
          }
        });
    CHECK((seen == std::vector<std::pair<Entity, int>>{{a, 1}, {b, 2}}));
    CHECK((latest(registry, keyed, sent) == std::vector<int>{73, 73}));
  }

  TEST("a handler sending its own type should handle every event, and the "
       "ones it sent at the next update")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().on<ChainEvent>(&p,
                                    [&p](const ChainEvent& event)
                                    {
                                      p.notes["seen"].push_back(event.depth);

                                      if (event.depth < 2)
                                        for (int i = 0; i < 40; ++i)
                                          p.send(ChainEvent{event.depth + 1});
                                    });
        });
    const std::vector<int>& seen = probe.notes["seen"];
    registry.events().send(ChainEvent{0});
    registry.events().send(ChainEvent{0});
    run(registry, probe);
    CHECK((seen == std::vector<int>{0, 0}));
    run(registry, probe);
    CHECK(seen.size() == 82u);
    run(registry, probe);
    CHECK(seen.size() == 82u + 80u * 40u);
  }

  TEST("a keyed handler sending its own type should keep its rows")
  {
    Registry registry;
    Probe& probe = registry.addSystem<Probe>(
        [](Probe& p)
        {
          p.events().on<KeyedChainEvent>(
              &p,
              [&p](const Entity& entity, const KeyedChainEvent& event)
              {
                for (int i = 0; i < 64; ++i)
                  p.send(entity, KeyedChainEvent{event.value + 1});

                p.notes["keys"].push_back(static_cast<int>(entity.getId()));
                p.notes["values"].push_back(event.value);
              });
        });
    const Entity a = registry.createEntity();
    const Entity b = registry.createEntity();
    registry.events().send(a, KeyedChainEvent{0});
    registry.events().send(b, KeyedChainEvent{5});
    run(registry, probe);
    CHECK(
        (probe.notes["keys"] == std::vector<int>{static_cast<int>(a.getId()),
                                                 static_cast<int>(b.getId())}));
    CHECK((probe.notes["values"] == std::vector<int>{0, 5}));
  }

  TEST("an event call on a system outside a registry should log and do "
       "nothing")
  {
    LogCapture log;
    struct Runner : Probe
    {
      void go() { update(0.0); }
    };
    Runner runner;
    bool valid = true;
    runner.body = [&](Probe& p)
    {
      p.send(PingEvent{1});
      valid = p.consumer<PingEvent>().valid();
    };
    runner.go();
    CHECK(!valid);
    CHECK(log.count(Logger::Level::Error, "used events before it had them") ==
          1);
  }

  TEST("sentLastFrame should go to 0 once a frame sends nothing")
  {
    Registry registry;
    EventConsumer<CountedEvent> counted;
    Probe& probe = registry.addSystem<Probe>(consuming(counted));

    for (int i = 0; i < 5; ++i)
      registry.events().send(CountedEvent{i});

    values(registry, probe, counted);
    frame(registry);
    CHECK(statsOf(registry, "::CountedEvent").sentLastFrame == 5u);
    frame(registry);
    frame(registry);
    CHECK(statsOf(registry, "::CountedEvent").sentLastFrame == 0u);
  }

  TEST("consumerStats should list each consumer, its owner and how it reads")
  {
    Registry registry;
    EventConsumer<OrderEvent> reads;
    EventConsumer<OrderEvent> latestReads;
    Probe& probe = registry.addSystem<Probe>(
        [&](Probe& p)
        {
          reads = p.consumer<OrderEvent>();
          latestReads = p.consumer<OrderEvent>();
        });
    EventConsumer<OrderEvent> loose = registry.events().consumer<OrderEvent>();
    registry.events().send(registry.createEntity(), OrderEvent{1});
    run(registry,
        probe,
        [&](Probe&)
        {
          reads.read();
          latestReads.readLatest();
        });
    registry.events().send(registry.createEntity(), OrderEvent{2});
    std::vector<EventConsumerStats> rows;
    registry.events().consumerStats(rows);
    CHECK(rows.size() == 3u);
    int read = 0;
    int readLatest = 0;
    int unread = 0;

    for (const EventConsumerStats& row : rows)
    {
      read += row.how == "read" && row.consumer.ends_with("Probe") &&
              row.unconsumed == 1u;
      readLatest += row.how == "readLatest" && row.unconsumed == 1u;
      unread += row.how.empty() && row.consumer == "a consumer" &&
                row.unconsumed == 2u;
    }

    CHECK((read == 1 && readLatest == 1 && unread == 1));
  }

  TEST("reads and handlers should allocate nothing after the first frames "
       "(static build)")
  {
    Registry registry;
    EventConsumer<LookupEvent> lookups;
    int runs = 0;
    Probe& probe = registry.addSystem<Probe>(
        [&lookups](Probe& p)
        {
          lookups = p.consumer<LookupEvent>();
          p.notes["count"].push_back(0);
          p.events().on<LookupEvent>(
              &p, [&p](const LookupEvent&) { ++p.notes["count"][0]; });
          p.events().onLatestRange<LookupLatestEvent>(
              &p,
              [&p](LatestEventRange<LookupLatestEvent> events)
              { p.notes["count"][0] += static_cast<int>(events.size()); });
        });
    const int& count = probe.notes["count"][0];
    const Entity key = registry.createEntity();
    const auto once = [&]
    {
      registry.events().send(LookupEvent{1});
      registry.events().send(key, LookupLatestEvent{1});
      ++runs;
      run(registry,
          probe,
          [&](Probe&)
          {
            for (const LookupEvent& lookup : lookups.read())
              (void)lookup;

            for (const LookupEvent& lookup : lookups.read())
              (void)lookup;
          });
      frame(registry);
    };

    for (int i = 0; i < 4; ++i)
      once();

    if (!tracking())
      std::printf("      note: allocation tracking is off in this build\n");
    else
    {
      MemoryMetrics& metrics = getMemoryMetrics();
      const std::size_t before = metrics.allocationCount.load();
      {
        ScopedMemoryTracking track(MemoryTrackingPhase::Update);

        for (int i = 0; i < 100; ++i)
          once();
      }
      CHECK(metrics.allocationCount.load() == before);
    }

    // Each run's event, once per handler.
    CHECK(count == 2 * runs);
  }

  return testing::report("systemEventsTests");
}
