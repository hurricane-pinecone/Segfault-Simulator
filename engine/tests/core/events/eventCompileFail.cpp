// Uses of events that the types' declarations forbid: each case must fail to
// compile with its static_assert's message, or the name of the template that
// fails, which names the types (CMake builds one target per case and checks
// the output). Case 0 holds the allowed uses and must compile.

#include "engine/core/ecs/ecs.h"
#include "engine/core/events/events.h"
#include "engine/core/events/responder.h"

#include <memory>
#include <string>

#ifndef SFS_COMPILE_FAIL_CASE
  #define SFS_COMPILE_FAIL_CASE 0
#endif

namespace
{

struct [[sfs::event_news]] NewsEvent
{
  int value = 0;
};

struct [[sfs::event_entity_news]] KeyedEvent
{
  int value = 0;
};

struct [[sfs::event_response]] FoundResponse
{
  int value = 0;
};

struct [[sfs::event_response]] FailedResponse
{
  int value = 0;
};

struct [[sfs::event_response]] StepResponse
{
  int value = 0;
};

struct [[sfs::event_request(FoundResponse,
                            progress = StepResponse,
                            failure = FailedResponse)]] SearchRequest
{
  int value = 0;
};

struct [[sfs::event_response]] OpenedResponse
{
  int value = 0;
};

// Only a success.
struct [[sfs::event_request(OpenedResponse)]] DoorRequest
{
  int value = 0;
};

struct [[sfs::event_news]] DamageEvent
{
  float amount = 0.0f;
};

struct [[sfs::event_news]] FireDamageEvent : DamageEvent
{
  float burnSeconds = 0.0f;
};

// A response that can only be moved.
struct [[sfs::event_response]] MovedResponse
{
  std::unique_ptr<int> value;
};

struct [[sfs::event_request(MovedResponse)]] MoveRequest
{
  int value = 0;
};

// Not marked: not an event.
struct Plain
{
  int value = 0;
};

// Not an owner of event handles: its member functions can't be handlers.
struct Unrelated
{
  void onNews(const NewsEvent&) {}
};

// A component: not an owner of handlers.
struct Position
{
  float x = 0.0f;
};

[[maybe_unused]] void freeDamage(const DamageEvent&) {}

class Uses : public sfs::System
{
protected:
  void create() override
  {
#if SFS_COMPILE_FAIL_CASE == 0
    m_news = consumer<NewsEvent>();
    m_keyed = consumer<KeyedEvent>();
    m_searches = consumer<SearchRequest>();
    events().onLatest<KeyedEvent>(
        this, [](const sfs::Entity&, const KeyedEvent&){});
    events().on<FoundResponse>(
        this, [](const sfs::Entity&, const FoundResponse&){});
    events().on<SearchRequest>(
        this,
        [](const sfs::Entity&,
           const SearchRequest&,
           const sfs::Responder<SearchRequest>& responder)
        {
          responder.progress(StepResponse{});

          if (responder.superseded())
            responder.fail(FailedResponse{});
          else
            responder.respond(FoundResponse{});
        });
    // A lambda capturing `this` alone, a static member function, and a free
    // function.
    events().on<DamageEvent>(
        this, [this](const DamageEvent&) { m_count += 1; });
    events().on<FoundResponse>(this, &Uses::onAnyFound);
    events().on<DamageEvent>(this, &freeDamage);
    m_search = requester<SearchRequest>()
                   .onResponse([](const sfs::Entity&, const FoundResponse&){})
                   .onProgress([](const sfs::Entity&, const StepResponse&){})
                   .onFailure([](const sfs::Entity&, const FailedResponse&){});
    m_both = requester<SearchRequest>().ignoreFailure().onResponses(
        [](sfs::ResponseRange<SearchRequest, FoundResponse>){});
    m_door = requester<DoorRequest>().onResponse(
        [](const sfs::Entity&, const OpenedResponse&){});
    // Member functions of the owner, const, noexcept or neither.
    events().on<NewsEvent>(this, &Uses::onNews);
    events().onRange<NewsEvent>(this, &Uses::onAllNews);
    events().on<KeyedEvent>(this, &Uses::onKeyed);
    events().onLatestRange<KeyedEvent>(this, &Uses::onNewestKeyed);
    events().on<SearchRequest>(this, &Uses::onSearch);
    m_search = requester<SearchRequest>()
                   .onResponse(&Uses::onFound)
                   .onProgress(&Uses::onStep)
                   .onFailure(&Uses::onFailed);
    m_both = requester<SearchRequest>()
                 .onResponses(&Uses::onFounds)
                 .onProgresses(&Uses::onSteps)
                 .onFailures(&Uses::onFailures);
#elif SFS_COMPILE_FAIL_CASE == 1
    m_search = requester<SearchRequest>().onFailure(
        [](const sfs::Entity&, const FailedResponse&){});
#elif SFS_COMPILE_FAIL_CASE == 2
    m_search = requester<SearchRequest>().onResponse(
        [](const sfs::Entity&, const FoundResponse&){});
#elif SFS_COMPILE_FAIL_CASE == 3
    m_search = requester<SearchRequest>()
                   .onResponse([](const sfs::Entity&, const FoundResponse&){})
                   .ignoreFailure()
                   .onResponse([](const sfs::Entity&, const FoundResponse&){});
#elif SFS_COMPILE_FAIL_CASE == 4
    events().on<KeyedEvent>(this, [](const KeyedEvent&){});
#elif SFS_COMPILE_FAIL_CASE == 20
    m_door = requester<DoorRequest>()
                 .onResponse([](const sfs::Entity&, const OpenedResponse&){})
                 .onProgress([](const sfs::Entity&, const OpenedResponse&){});
#elif SFS_COMPILE_FAIL_CASE == 21
    m_door = requester<DoorRequest>()
                 .onResponse([](const sfs::Entity&, const OpenedResponse&){})
                 .ignoreFailure();
#elif SFS_COMPILE_FAIL_CASE == 22
    m_search = requester<SearchRequest>()
                   .onResponse([](const sfs::Entity&, const FailedResponse&){})
                   .ignoreFailure();
#elif SFS_COMPILE_FAIL_CASE == 27
    auto news = requester<NewsEvent>();
#elif SFS_COMPILE_FAIL_CASE == 29
    events().on<NewsEvent>(this, &Unrelated::onNews);
#elif SFS_COMPILE_FAIL_CASE == 30
    events().on<KeyedEvent>(this, &Uses::onNews);
#elif SFS_COMPILE_FAIL_CASE == 31
    events().on<NewsEvent>(this, &Uses::m_count);
#elif SFS_COMPILE_FAIL_CASE == 32
    m_door = requester<DoorRequest>().onResponse(&Uses::onFound);
#elif SFS_COMPILE_FAIL_CASE == 33
    // The owner is a system, service or object, not a component.
    events().on<NewsEvent>(&m_position, [](const NewsEvent&){});
#elif SFS_COMPILE_FAIL_CASE == 34
    // A handler captures nothing but `this`.
    events().on<NewsEvent>(
        this, [this, &other = m_count](const NewsEvent&) { other += m_count; });
#elif SFS_COMPILE_FAIL_CASE == 35
    const std::string name = "news";
    events().on<NewsEvent>(this, [name](const NewsEvent&) { (void)name; });
#elif SFS_COMPILE_FAIL_CASE == 36
    events().onLatest<NewsEvent>(this, &Uses::onNews);
#endif
  }

  void update(double) override
  {
    const sfs::Entity key;
#if SFS_COMPILE_FAIL_CASE == 0
    send(NewsEvent{});
    send(key, KeyedEvent{});
    send(FireDamageEvent{{5.0f}, 3.0f});
    m_search.request(key, SearchRequest{});
    m_search.cancel(key);
    (void)m_search.waiting(key);
    for (auto [entity, event] : m_keyed.readLatest())
      (void)event;
    sfs::EventBroadcast<NewsEvent> news = broadcast<NewsEvent>();
    sfs::EventBroadcast<KeyedEvent> keyed = broadcast<KeyedEvent>();
    news.send(NewsEvent{});
    keyed.send(key, KeyedEvent{});
    // A server answering later, by entity.
    if (m_searches.open(key))
    {
      m_searches.progress(key, StepResponse{});
      m_searches.respond(key, FoundResponse{});
      m_searches.fail(key, FailedResponse{});
    }
#elif SFS_COMPILE_FAIL_CASE == 5
    sfs::Responder<SearchRequest> responder;
    responder.respond(FailedResponse{});
#elif SFS_COMPILE_FAIL_CASE == 6
    send(key, FoundResponse{});
#elif SFS_COMPILE_FAIL_CASE == 7
    sfs::EventBroadcast<FoundResponse> found = broadcast<FoundResponse>();
#elif SFS_COMPILE_FAIL_CASE == 8
    send(Plain{});
#elif SFS_COMPILE_FAIL_CASE == 9
    send(KeyedEvent{});
#elif SFS_COMPILE_FAIL_CASE == 10
    send(key, NewsEvent{});
#elif SFS_COMPILE_FAIL_CASE == 11
    send(key, SearchRequest{});
#elif SFS_COMPILE_FAIL_CASE == 12
    for (const NewsEvent& news : m_news.readLatest())
      (void)news;
#elif SFS_COMPILE_FAIL_CASE == 13
    sfs::Responder<NewsEvent> responder;
#elif SFS_COMPILE_FAIL_CASE == 14
    sfs::EventBroadcast<SearchRequest> requests;
#elif SFS_COMPILE_FAIL_CASE == 15
    sfs::EventRequester<NewsEvent> requester;
#elif SFS_COMPILE_FAIL_CASE == 16
    sfs::Events events;
    events.cancel<NewsEvent>(key);
#elif SFS_COMPILE_FAIL_CASE == 17
    sfs::EventConsumer<Plain> plain;
#elif SFS_COMPILE_FAIL_CASE == 18
    m_news.respond(key, FoundResponse{});
#elif SFS_COMPILE_FAIL_CASE == 19
    m_searches.respond(key, NewsEvent{});
#elif SFS_COMPILE_FAIL_CASE == 23
    sfs::Responder<DoorRequest> responder;
    responder.fail(OpenedResponse{});
#elif SFS_COMPILE_FAIL_CASE == 24
    sfs::Responder<SearchRequest> responder;
    responder.progress(FoundResponse{});
#elif SFS_COMPILE_FAIL_CASE == 25
    m_searches.fail(key, StepResponse{});
#elif SFS_COMPILE_FAIL_CASE == 26
    sfs::Responder<DoorRequest> responder;
    responder.progress(OpenedResponse{});
#elif SFS_COMPILE_FAIL_CASE == 28
    sfs::EventConsumer<MoveRequest> moves;
    moves.respond(key, MovedResponse{});
#endif
  }

private:
  static void onAnyFound(const sfs::Entity&, const FoundResponse&) {}
  void onAllNews(sfs::EventRange<NewsEvent>) {}
  void onFailed(const sfs::Entity&, const FailedResponse&) {}
  void onFailures(sfs::ResponseRange<SearchRequest, FailedResponse>) const {}
  void onFound(const sfs::Entity&, const FoundResponse&) noexcept {}
  void onFounds(sfs::ResponseRange<SearchRequest, FoundResponse>) {}
  void onKeyed(const sfs::Entity&, const KeyedEvent&) const {}
  void onNewestKeyed(sfs::LatestEventRange<KeyedEvent>) {}
  void onNews(const NewsEvent&) {}
  void onSearch(const sfs::Entity&,
                const SearchRequest&,
                const sfs::Responder<SearchRequest>&) const noexcept
  {
  }
  void onStep(const sfs::Entity&, const StepResponse&) const {}
  void onSteps(sfs::ResponseRange<SearchRequest, StepResponse>) {}

  int m_count = 0;
  Position m_position;
  sfs::EventConsumer<NewsEvent> m_news;
  sfs::EventConsumer<KeyedEvent> m_keyed;
  sfs::EventConsumer<SearchRequest> m_searches;
  sfs::EventRequester<SearchRequest> m_search;
  sfs::EventRequester<SearchRequest> m_both;
  sfs::EventRequester<DoorRequest> m_door;
};

} // namespace

// Instantiated so its members are compiled.
void useCompileFailCase()
{
  sfs::Registry registry;
  registry.addSystem<Uses>();
}
