#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/events/eventBroadcast.h"
#include "engine/core/events/events.h"
#include "engine/core/events/responder.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/logger/logger.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/facilities/jobs.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/sceneManager/scene.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace sfs;

namespace
{

struct [[sfs::event_news]] CountedEvent
{
  int value = 0;
};

struct [[sfs::event_response]] SumResponse
{
  int value = 0;
};

struct [[sfs::event_request(SumResponse)]] SumRequest
{
  int value = 0;
};

constexpr int ASKS = 16;

void sleepMs(int ms)
{
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// Answers each sum in a background job, which also tells of it and logs.
// Later sums take less time, so their jobs finish first.
class Summer : public Service
{
public:
  std::vector<AsyncResult<void>> results;

protected:
  void create() override
  {
    events().on<SumRequest>(this, &Summer::onSum);
    m_counted = broadcast<CountedEvent>();
  }

private:
  void onSum(const Entity&,
             const SumRequest& sum,
             const Responder<SumRequest>& responder)
  {
    results.push_back(jobs().submit(
        [responder, value = sum.value, counted = m_counted]
        {
          sleepMs((ASKS - value) % 4 * 3);
          counted.send(CountedEvent{value});
          LOG_INFO("summed " + std::to_string(value));
          responder.respond(SumResponse{value * 2});
        }));
  }

  EventBroadcast<CountedEvent> m_counted;
};

// Asks for its sums once, and keeps what comes back, and on which frame.
class Asker : public System
{
public:
  std::vector<Entity> keys;
  std::vector<int> counted;
  std::vector<int> summed;
  uint64_t answeredOn = 0;

protected:
  void create() override
  {
    m_sums = requester<SumRequest>().onResponse(&Asker::onSummed);
    events().on<CountedEvent>(this, &Asker::onCounted);
  }

  void update(double) override
  {
    if (m_asked)
      return;

    m_asked = true;

    for (int i = 0; i < ASKS; ++i)
      m_sums.request(keys[std::size_t(i)], SumRequest{i});
  }

private:
  void onCounted(const CountedEvent& event) { counted.push_back(event.value); }

  void onSummed(const Entity&, const SumResponse& response)
  {
    summed.push_back(response.value);
    answeredOn = time().frame();
  }

  bool m_asked = false;
  EventRequester<SumRequest> m_sums;
};

struct World
{
  // Whether its scene's jobs run in lockstep.
  bool lockstep = false;
  AssetStore store;
  Scene scene{
      0,
      SceneBackends{.assetStore = store,
                    .lockstep = lockstep
                                    ? std::optional(JobSystem::LockstepTiming{})
                                    : std::nullopt}};
  Summer& summer = scene.addService<Summer>();
  Asker& asker = scene.addSystem<Asker>();

  explicit World(bool lockstep = false) : lockstep(lockstep)
  {
    for (int i = 0; i < ASKS; ++i)
      asker.keys.push_back(scene.createEntity());
  }

  void frame() { scene.update(1.0 / 60.0); }

  bool jobsDone() const
  {
    return std::all_of(summer.results.begin(),
                       summer.results.end(),
                       [](const AsyncResult<void>& result)
                       { return result.ready(); });
  }
};

template <typename T>
bool inOrder(const std::vector<T>& values, T step)
{
  for (std::size_t i = 0; i < values.size(); ++i)
    if (values[i] != static_cast<T>(i) * step)
      return false;

  return true;
}

} // namespace

int main()
{
  std::vector<std::string> lines;
  const Logger::SinkId sink =
      Logger::addSink([&lines](Logger::Level, const std::string& line)
                      { lines.push_back(line); });

  TEST("in lockstep the jobs' responses, news and log lines should reach the "
       "game the frame after, in submission order")
  {
    World world(true);
    lines.clear();
    // Frame 1 asks; frame 2's service hears it and starts the jobs.
    world.frame();
    world.frame();
    CHECK(world.summer.results.size() == std::size_t(ASKS));
    // However long they've had, nothing reaches the game before frame 3.
    sleepMs(60);
    CHECK(!world.jobsDone());
    CHECK(lines.empty());
    CHECK(world.asker.summed.empty());
    world.frame();
    CHECK(world.jobsDone());
    CHECK(world.asker.answeredOn == 3u);
    CHECK(world.asker.summed.size() == std::size_t(ASKS));
    CHECK(inOrder(world.asker.summed, 2));
    CHECK(world.asker.counted.size() == std::size_t(ASKS));
    CHECK(inOrder(world.asker.counted, 1));
    CHECK(lines.size() == std::size_t(ASKS));
    bool logged = lines.size() == std::size_t(ASKS);

    for (std::size_t i = 0; logged && i < lines.size(); ++i)
      logged =
          lines[i].find("summed " + std::to_string(i)) != std::string::npos;

    CHECK(logged);
  }

  TEST("in a normal run the jobs' answers should come as they're done")
  {
    World world;
    world.frame();
    world.frame();

    // Done before the next frame, without one.
    for (int i = 0; i < 1000 && !world.jobsDone(); ++i)
      sleepMs(1);

    CHECK(world.jobsDone());
    world.frame();
    CHECK(world.asker.summed.size() == std::size_t(ASKS));
    std::vector<int> sorted = world.asker.summed;
    std::sort(sorted.begin(), sorted.end());
    CHECK(inOrder(sorted, 2));
    CHECK(world.asker.counted.size() == std::size_t(ASKS));
  }

  TEST("a registry with no scene should run a job at once, on the caller")
  {
    Registry registry;
    const std::thread::id caller = std::this_thread::get_id();
    AsyncResult<bool> here = facility::Jobs::in(&registry).submit(
        [caller] { return std::this_thread::get_id() == caller; });
    CHECK(here.ready());
    CHECK(here.get());
    AsyncResult<int> none =
        facility::Jobs::in(nullptr).submit([] { return 4; });
    CHECK(none.ready() && none.get() == 4);
  }

  TEST("a scene that ends with jobs still queued should drop them")
  {
    AsyncResult<int> queued;
    {
      World world;

      // More than its threads can start before the scene goes.
      for (int i = 0; i < 64; ++i)
        queued = world.scene.jobs().submit(
            []
            {
              sleepMs(20);
              return 1;
            });
    }
    CHECK(queued.ready());
    CHECK(queued.failed());
  }

  Logger::removeSink(sink);
  return testing::report("jobsTests");
}
