#include "../../testHarness.h"
#include "engine/core/ecs/ecs.h"
#include "engine/core/ecs/sceneData.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/reflection/registration.h"

#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Scene data (docs/core/ecs): types marked [[sfs::scene_data]], of which the
// registry holds exactly one each, apart from every entity: every type
// registered (reflect::types()) is made at its defaults with the registry.
// sfs-codegen writes their traits; these tests register two by hand, as its
// registration does.

using namespace sfs;

namespace
{

struct [[sfs::scene_data]] Scoreboard
{
  int home = 0;
  int away = 0;
};

struct [[sfs::scene_data]] MatchRules
{
  float minutes = 90.0f;
  std::string arena = "Park";
};

// Never registered. Shares a count with whoever keeps a copy of `alive`, to
// tell it's destroyed.
struct [[sfs::scene_data]] Tracked
{
  std::shared_ptr<int> alive = std::make_shared<int>(0);
};

struct Health
{
  int value = 0;
};

static_assert(detail::IS_SCENE_DATA<Scoreboard>);
static_assert(detail::IS_SCENE_DATA<const Scoreboard>);
static_assert(!detail::IS_SCENE_DATA<Health>);

// The errors logged while it lives.
struct Errors
{
  std::vector<std::string> lines;
  Logger::SinkId sink;

  Errors()
  {
    Logger::flush();
    sink = Logger::addSink(
        [this](Logger::Level level, const std::string& message)
        {
          if (level == Logger::Level::Error)
            lines.push_back(message);
        });
  }
  ~Errors()
  {
    Logger::removeSink(sink);
    Logger::flush();
  }
  Errors(const Errors&) = delete;
  Errors& operator=(const Errors&) = delete;

  int count(std::string_view part)
  {
    Logger::flush();
    int found = 0;

    for (const std::string& line : lines)
      found += line.find(part) != std::string::npos ? 1 : 0;

    return found;
  }
};

// Registers Scoreboard and MatchRules as scene data while it lives, as a
// module's registration (sfs-codegen's) does.
struct Registered
{
  Registered()
  {
    reflect::types().add(
        reflect::sceneDataType<Scoreboard>("Scoreboard", "Scoreboard", MODULE));
    reflect::types().add(reflect::sceneDataType<MatchRules>(
        "MatchRules", "Match Rules", MODULE));
  }
  ~Registered() { reflect::types().removeModule(MODULE); }
  Registered(const Registered&) = delete;
  Registered& operator=(const Registered&) = delete;

  static constexpr const char* MODULE = "sceneDataTests";
};

} // namespace

int main()
{
  TEST("a registry should hold every registered scene data type at its "
       "defaults")
  {
    const Registered registered;
    Errors errors;
    Registry reg;
    const Scoreboard& board = reg.requireSceneData<const Scoreboard>();
    CHECK(board.home == 0 && board.away == 0);
    const MatchRules& rules = reg.requireSceneData<const MatchRules>();
    CHECK(rules.minutes == 90.0f && rules.arena == "Park");
    CHECK(errors.count("requireSceneData") == 0);
    static_assert(
        std::is_same_v<decltype(reg.requireSceneData<const Scoreboard>()),
                       const Scoreboard&>);
    static_assert(std::is_same_v<decltype(reg.requireSceneData<Scoreboard>()),
                                 Scoreboard&>);
  }

  TEST("requireSceneData should give the one object, its owner writing it")
  {
    const Registered registered;
    Registry reg;
    reg.requireSceneData<Scoreboard>().home = 2;
    CHECK(reg.requireSceneData<const Scoreboard>().home == 2);
    CHECK(&reg.requireSceneData<const Scoreboard>() ==
          &reg.requireSceneData<Scoreboard>());
    // Another type has its own slot.
    CHECK(static_cast<const void*>(&reg.requireSceneData<const MatchRules>()) !=
          static_cast<const void*>(&reg.requireSceneData<const Scoreboard>()));
  }

  TEST("scene data should stay put as entities come and go")
  {
    const Registered registered;
    Registry reg;
    const Scoreboard* board = &reg.requireSceneData<const Scoreboard>();

    for (int i = 0; i < 100; ++i)
      reg.createEntity().addComponent<Health>(Health{i});

    reg.flushEntities();
    CHECK(&reg.requireSceneData<const Scoreboard>() == board);
    CHECK(reg.entities().size() == 100);
  }

  TEST("requireSceneData of a type the registry hasn't got should log an "
       "error once and make it at its defaults")
  {
    Registry reg;
    Errors errors;
    const Tracked& tracked = reg.requireSceneData<const Tracked>();
    CHECK(tracked.alive && *tracked.alive == 0);
    CHECK(&reg.requireSceneData<const Tracked>() == &tracked);
    CHECK(errors.count("requireSceneData<") == 1);
    CHECK(errors.count("Tracked>: the scene has none") == 1);
  }

  TEST("a type registered after the registry was made should be there once "
       "it's reset")
  {
    Registry reg;
    const Registered registered;
    Errors errors;
    reg.resetSceneData();
    CHECK(reg.requireSceneData<const MatchRules>().minutes == 90.0f);
    CHECK(errors.count("requireSceneData") == 0);
  }

  TEST("resetSceneData should set every one back to its defaults, afresh")
  {
    const Registered registered;
    Registry reg;
    reg.requireSceneData<Scoreboard>().home = 5;
    const std::shared_ptr<int> alive = reg.requireSceneData<Tracked>().alive;
    CHECK(alive.use_count() == 2);
    reg.resetSceneData();
    CHECK(reg.requireSceneData<const Scoreboard>().home == 0);
    // The unregistered one went, and isn't made again.
    CHECK(alive.use_count() == 1);
  }

  TEST("the registry should destroy its scene data with itself")
  {
    std::shared_ptr<int> alive;
    {
      Registry reg;
      Errors errors;
      alive = reg.requireSceneData<Tracked>().alive;
      CHECK(alive.use_count() == 2);
    }
    CHECK(alive.use_count() == 1);
  }

  return testing::report("sceneDataTests");
}
