#include "../../testHarness.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/sceneData/wind.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/random.h"
#include "engine/runtime/facilities/jobs.h"
#include "engine/runtime/facilities/navigation.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/game/runOptions.h"
#include "engine/runtime/navigation/planScheduler.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/backend/nullRenderBackend.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scripting/scriptRegistry.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <any>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace sfs;

namespace
{

// Some real work, the time it takes varying with the thread's luck.
int busyWork(uint64_t seed)
{
  uint64_t x = seed + 1;

  for (uint64_t i = 0; i < 20000 + (seed % 7) * 5000; ++i)
    x = x * 6364136223846793005ull + 1442695040888963407ull;

  return static_cast<int>(x % 1000);
}

// A box's plan in progress: the scheduler's job for its next move.
struct WanderPlan
{
  nav::PlanScheduler::JobId job = 0;
};

// Moves every box by planned steps: each frame, a box with no plan asks the
// scheduler for one (a random goal, searched for a while), and one
// background job a frame adds a little height. A busy mix of jobs that
// arrive whenever the threads finish them, unless the run is in lockstep.
class Wander : public System
{
protected:
  void create() override
  {
    registerComponent<TransformComponent>();
    registerComponent<WanderPlan>();
    // Every box wanders: it gets its plan as it joins the scene.
    observe<TransformComponent>([](const Entity& box)
                                { box.addComponent<WanderPlan>(); });
  }

  void update(double) override
  {
    const std::shared_ptr<nav::PlanScheduler> scheduler =
        navigation().scheduler();

    if (!scheduler)
      return;

    std::size_t box = 0;

    for (auto [transform, plan] :
         getEntities<TransformComponent, WanderPlan>().components())
    {
      if (plan.job != 0)
      {
        for (const std::any& leg : scheduler->collect(plan.job).legs)
        {
          transform.position.x = std::any_cast<float>(leg);
          LOG_INFO("Box " + std::to_string(box) + " moved to " +
                   std::to_string(transform.position.x));
          plan.job = 0;
        }
      }

      if (plan.job == 0)
      {
        const uint64_t seed = random::next();
        plan.job = scheduler->submitOne(
            box + 1,
            "wander",
            nav::PlanScheduler::Deadline::in(0.2),
            [seed](const std::atomic<bool>&)
            { return std::any(static_cast<float>(busyWork(seed) % 100)); });
      }

      if (m_lift.valid() && m_lift.ready() && box == m_lifted)
        transform.position.z += static_cast<float>(m_lift.take()) * 0.001f;

      ++box;
    }

    if (box > 0 && (!m_lift.valid() || !m_lift.ready()))
    {
      m_lifted = static_cast<std::size_t>(random::next() % box);
      m_lift =
          jobs().submit([seed = random::next()] { return busyWork(seed); });
    }
  }

private:
  AsyncResult<int> m_lift;
  std::size_t m_lifted = 0;
};

// A game object script with a reflected speed: spins its entity.
class Spinner : public GameObject
{
public:
  static inline std::vector<float> speedsAtCreate;

  float speed = 1.0f;

protected:
  void onCreate(Scene&) override { speedsAtCreate.push_back(speed); }
};

// A game on the null backend that plays a scene file as its options say.
class RunGame : public Game
{
public:
  explicit RunGame(std::filesystem::path scene) : m_scene(std::move(scene)) {}

  using Game::sceneManager;

  bool played = false;
  // Quits, failed, after this many updates; 0: never.
  int quitAfter = 0;

protected:
  std::unique_ptr<IRenderBackend> makeRenderBackend() override
  {
    return std::make_unique<NullRenderBackend>();
  }

  void onDestroy() override {}

  void onSetup() override { played = playScene(m_scene); }

  void onUpdate(double) override
  {
    if (quitAfter > 0 && ++m_updates == quitAfter)
      quit(exitCodes::FAILED);
  }

private:
  std::filesystem::path m_scene;
  int m_updates = 0;
};

// What a run gave: its exit code, its log's lines and its trace.
struct Run
{
  int exitCode = -1;
  std::vector<std::string> log;
  std::string trace;
};

void registerScripts()
{
  scripts().add(ScriptType{.key = "Wander",
                           .module = "test",
                           .kind = ScriptType::Kind::System,
                           .addSystem = [](Scene& scene) -> System&
                           { return scene.addSystem<Wander>(); }});
  scripts().add(ScriptType{.key = "Spinner",
                           .module = "test",
                           .kind = ScriptType::Kind::GameObject,
                           .createObject = []() -> std::unique_ptr<GameObject>
                           { return std::make_unique<Spinner>(); }});

  reflect::TypeInfo spinner;
  spinner.key = "Spinner";
  spinner.module = "test";
  spinner.kind = reflect::TypeKind::GameObject;
  reflect::FieldInfo speed;
  speed.name = "speed";
  speed.kind = reflect::FieldKind::Float;
  speed.address = [](void* object) -> void*
  { return &static_cast<Spinner*>(object)->speed; };
  spinner.fields.push_back(speed);
  reflect::types().add(spinner);
}

// A sample scene: eight boxes the Wander system moves, one spinning.
std::filesystem::path writeSampleScene()
{
  const std::filesystem::path file =
      std::filesystem::temp_directory_path() / "sfs_run_sample.scene";
  std::ofstream out(file);
  out << R"({"formatVersion": 2, "systems": ["sfs::NavigationSystem", "Wander"],
    "sceneData": {"sfs::Wind": {"speed": 4.0}},
    "entities": [)";

  for (int i = 0; i < 8; ++i)
    out << R"({"sfs::NameComponent": {"name": "Box )" << i << R"("},
      "sfs::TransformComponent": {"position": [0, 0, 0], "scale": [2, 2, 2]}},)";

  out << R"({"sfs::NameComponent": {"name": "Top"},
      "sfs::TransformComponent": {"position": [0, 0, 5]},
      "sfs::ScriptComponent": {"script": "Spinner", "fields": {"speed": 1.0}}}]})";
  return file;
}

std::string readFile(const std::filesystem::path& file)
{
  std::ifstream in(file);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// Plays the sample scene with a command line.
Run play(const std::filesystem::path& scene, std::vector<std::string> arguments)
{
  const std::filesystem::path trace =
      std::filesystem::temp_directory_path() / "sfs_run_sample.trace";
  arguments.insert(arguments.end(), {"--trace", trace.string()});
  Run run;
  const Logger::SinkId sink =
      Logger::addSink([&run](Logger::Level, const std::string& line)
                      { run.log.push_back(line); });
  {
    const std::expected<RunOptions, std::string> options =
        RunOptions::parse(arguments);
    RunGame game(scene);

    if (options && game.init("test", 64, 64) && game.setRunOptions(*options))
    {
      game.setup();
      run.exitCode = game.played ? game.run() : exitCodes::COULD_NOT_START;
    }
  }
  Logger::removeSink(sink);
  run.trace = readFile(trace);
  std::filesystem::remove(trace);
  return run;
}

// A log's lines stamped with a frame (what the game logged as it played).
std::vector<std::string> framed(const std::vector<std::string>& log)
{
  std::vector<std::string> lines;

  for (const std::string& line : log)
    if (line.rfind("g ", 0) == 0)
      lines.push_back(line);

  return lines;
}

bool contains(const std::vector<std::string>& lines, const std::string& text)
{
  for (const std::string& line : lines)
    if (line.find(text) != std::string::npos)
      return true;

  return false;
}

} // namespace

int main()
{
  const testing::ScopedEnvironment noDialog("SFS_NO_ERROR_DIALOG", "1");
  debugFeatures::allow(true);
  registerScripts();
  const std::filesystem::path scene = writeSampleScene();

  TEST("a command line should be read into run options")
  {
    const std::expected<RunOptions, std::string> options =
        RunOptions::parse({"--headless",
                           "--deterministic",
                           "--seed",
                           "42",
                           "--seconds",
                           "600",
                           "--frames",
                           "10",
                           "--until",
                           "Box [0-9] moved",
                           "--fail-on",
                           "ERROR",
                           "--latency",
                           "estimate:2",
                           "--jitter",
                           "7:0.25",
                           "--plan-workers",
                           "3",
                           "--threads",
                           "8",
                           "--hash-every",
                           "5",
                           "--dump-at",
                           "1,2.5",
                           "--set",
                           "Box 0:sfs::TransformComponent.position=[1,2,3]",
                           "--",
                           "--level",
                           "3"});
    CHECK(options.has_value());
    CHECK(options->headless && options->deterministic);
    CHECK(options->seed == std::optional<uint64_t>(42));
    CHECK(options->seconds == 600.0 && options->frames == 10);
    CHECK(options->until == "Box [0-9] moved" && options->failOn == "ERROR");
    CHECK(options->lockstep.latency ==
          JobSystem::LockstepTiming::Latency::Estimate);
    CHECK(options->lockstep.scale == 2.0);
    CHECK(options->lockstep.seed == 7 && options->lockstep.jitter == 0.25);
    CHECK(options->lockstep.workers == 3 && options->threads == 8);
    CHECK(options->hashEvery == 5.0);
    CHECK(options->dumpAt == std::vector<double>({1.0, 2.5}));
    CHECK(options->overrides.size() == 1u);
    CHECK(options->overrides[0].target ==
          "Box 0:sfs::TransformComponent.position");
    CHECK(options->arguments == std::vector<std::string>({"--level", "3"}));
    CHECK(options->debugFlag() == "--dump-at");
  }

  TEST("a command line's wrong values should be errors")
  {
    CHECK(!RunOptions::parse({"--seconds", "soon"}));
    CHECK(!RunOptions::parse({"--threads", "0"}));
    CHECK(!RunOptions::parse({"--until", "(unclosed"}));
    CHECK(!RunOptions::parse({"--latency", "fast"}));
    CHECK(!RunOptions::parse({"--jitter", "1:2"}));
    CHECK(!RunOptions::parse(
        {"--set", "Box 0:sfs::TransformComponent.position"}));
    CHECK(!RunOptions::parse({"--set", "no target=1"}));
    CHECK(!RunOptions::parse({"--frames"}));
    CHECK(!RunOptions::parse({"--seconds", " 5"}));
    CHECK(!RunOptions::parse({"--seconds", "inf"}));
    CHECK(!RunOptions::parse({"--dump-at", "1,"}));
    CHECK(RunOptions::parse({}).has_value());
  }

  TEST("an argument the engine doesn't know should be an error before -- "
       "and the game's after it")
  {
    const std::expected<RunOptions, std::string> misspelt =
        RunOptions::parse({"--second", "600"});
    CHECK(!misspelt && misspelt.error().find("--second") != std::string::npos);
    const std::expected<RunOptions, std::string> own =
        RunOptions::parse({"--seconds", "600", "--", "--second", "600"});
    CHECK(own && own->seconds == 600.0);
    CHECK(own &&
          own->arguments == std::vector<std::string>({"--second", "600"}));
  }

  TEST("debug-feature flags should be named by the first one set")
  {
    CHECK(RunOptions::parse({"--seconds", "1"})->debugFlag().empty());
    CHECK(RunOptions::parse({"--trace", "t.txt"})->debugFlag() == "--trace");
    CHECK(
        RunOptions::parse({"--set", "scene:sfs::Wind.speed=1"})->debugFlag() ==
        "--set");
  }

  TEST("an overrides file's targets should be set in the file's order")
  {
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / "sfs_run_overrides.json";
    std::ofstream(file) << R"({"scene:sfs::Wind.speed": 9,
      "Box 1:sfs::TransformComponent.position": [4, 0, 0],
      "Box 1:sfs::TransformComponent.position.0": 5})";
    const std::expected<RunOptions, std::string> options =
        RunOptions::parse({"--overrides", file.string()});
    std::filesystem::remove(file);
    CHECK(options.has_value() && options->overrides.size() == 3u);
    CHECK(options->overrides[0].target == "scene:sfs::Wind.speed");
    CHECK(options->overrides[2].target ==
          "Box 1:sfs::TransformComponent.position.0");
  }

  TEST("overrides should set components, scripts and scene data before the "
       "scripts start")
  {
    const std::expected<RunOptions, std::string> options = RunOptions::parse(
        {"--set",
         "Box 0:sfs::TransformComponent.position=[1,2,3]",
         "--set",
         R"(Box 1:sfs::TransformComponent={"position": [7, 0, 0]})",
         "--set",
         "Box 2:sfs::TransformComponent.position.2=4",
         "--set",
         "Top:Spinner.speed=3.5",
         "--set",
         "scene:sfs::Wind.speed=12",
         "--set",
         R"(scene:sfs::Wind={"gustiness": 0.25})"});
    CHECK(options.has_value());
    RunGame game(scene);
    CHECK(game.init("test", 64, 64));
    CHECK(game.setRunOptions(*options));
    Spinner::speedsAtCreate.clear();
    game.setup();
    CHECK(game.played);
    Scene& played = *game.sceneManager().current();
    const auto position = [&played](const char* name)
    {
      return played.findEntity(name)
          .getComponent<const TransformComponent>()
          ->position;
    };
    CHECK(position("Box 0") == glm::vec3(1, 2, 3));
    CHECK(position("Box 1") == glm::vec3(7, 0, 0));
    // A merge keeps what it doesn't name.
    CHECK(played.findEntity("Box 1")
              .getComponent<const TransformComponent>()
              ->scale == glm::vec3(2, 2, 2));
    CHECK(position("Box 2") == glm::vec3(0, 0, 4));
    CHECK(Spinner::speedsAtCreate == std::vector<float>({3.5f}));
    const Wind& wind = played.requireSceneData<const Wind>();
    CHECK(wind.speed == 12.0f && wind.gustiness == 0.25f);
  }

  TEST("an override that names nothing should stop the scene being played")
  {
    for (const char* wrong : {"Nobody:sfs::TransformComponent.position=[1,2,3]",
                              "Box 0:sfs::TransformComponent.nothing=1",
                              "Box 0:Spinner.speed=2",
                              "Top:Spinner.nothing=2",
                              "scene:NoSuchData.speed=1"})
    {
      const std::expected<RunOptions, std::string> options =
          RunOptions::parse({"--set", wrong});
      CHECK(options.has_value());
      RunGame game(scene);
      CHECK(game.init("test", 64, 64));
      CHECK(game.setRunOptions(*options));
      game.setup();
      CHECK(!game.played);
    }
  }

  TEST("debug-feature flags should be refused where those aren't allowed")
  {
    debugFeatures::allow(false);

    for (const std::vector<std::string>& arguments :
         std::vector<std::vector<std::string>>{
             {"--set", "scene:sfs::Wind.speed=1"},
             {"--hash-every", "1"},
             {"--dump-at", "1"}})
    {
      const std::expected<RunOptions, std::string> options =
          RunOptions::parse(arguments);
      RunGame game(scene);
      CHECK(game.init("test", 64, 64));
      CHECK(!game.setRunOptions(*options));
    }

    debugFeatures::allow(true);
    RunGame game(scene);
    CHECK(game.init("test", 64, 64));
    CHECK(game.setRunOptions(*RunOptions::parse({"--seconds", "1"})));
  }

  TEST("a run should end with its exit code: timed out, passed, failed")
  {
    CHECK(play(scene, {"--deterministic", "--frames", "30"}).exitCode ==
          exitCodes::TIMED_OUT);
    const Run timed = play(scene, {"--deterministic", "--seconds", "1"});
    CHECK(timed.exitCode == exitCodes::TIMED_OUT);
    CHECK(contains(timed.log, "The run ends with exit code 3 (timed out)"));
    // A second is 60 frames of 1/60 s, however their sum rounds.
    CHECK(contains(timed.log, "after 60 frames"));
    CHECK(play(scene,
               {"--deterministic", "--seconds", "30", "--until", "Box 3 moved"})
              .exitCode == exitCodes::PASSED);
    CHECK(play(scene,
               {"--deterministic",
                "--seconds",
                "30",
                "--fail-on",
                "Box [0-9] moved"})
              .exitCode == exitCodes::FAILED);
    // Failing beats passing on the same line.
    CHECK(play(scene,
               {"--deterministic",
                "--seconds",
                "30",
                "--until",
                "moved",
                "--fail-on",
                "moved"})
              .exitCode == exitCodes::FAILED);
  }

  TEST("a game that quits itself should log how its run ends, and when")
  {
    std::vector<std::string> log;
    const Logger::SinkId sink =
        Logger::addSink([&log](Logger::Level, const std::string& line)
                        { log.push_back(line); });
    int exitCode = -1;
    {
      RunGame game(scene);
      game.quitAfter = 10;
      CHECK(game.init("test", 64, 64));
      CHECK(game.setRunOptions(*RunOptions::parse({"--deterministic"})));
      game.setup();
      exitCode = game.run();
    }
    Logger::removeSink(sink);
    CHECK(exitCode == exitCodes::FAILED);
    CHECK(contains(log,
                   "The run ends with exit code 1 (failed) after 10 "
                   "frames"));
  }

  TEST("a deterministic run should be the same every time and on 1 or 8 "
       "threads")
  {
    const std::vector<std::string> arguments = {"--deterministic",
                                                "--seconds",
                                                "4",
                                                "--hash-every",
                                                "0.25",
                                                "--latency",
                                                "estimate",
                                                "--jitter",
                                                "3",
                                                "--seed",
                                                "5"};
    std::vector<std::string> one = arguments;
    one.insert(one.end(), {"--threads", "1"});
    std::vector<std::string> eight = arguments;
    eight.insert(eight.end(), {"--threads", "8"});
    const Run first = play(scene, one);
    const Run again = play(scene, one);
    const Run wide = play(scene, eight);
    CHECK(first.exitCode == exitCodes::TIMED_OUT);
    CHECK(first.trace == again.trace);
    CHECK(first.trace == wide.trace);
    CHECK(framed(first.log) == framed(again.log));
    CHECK(framed(first.log) == framed(wide.log));
    CHECK(contains(framed(first.log), "Box 7 moved"));

    // Sixteen lines and the last, the state changing between them.
    std::istringstream lines(first.trace);
    std::vector<std::string> trace;

    for (std::string line; std::getline(lines, line);)
      trace.push_back(line.substr(line.find(" entities ")));

    CHECK(trace.size() == 17u);
    CHECK(trace.size() > 2 && trace[1] != trace[trace.size() - 2]);

    // Another seed plays another game.
    std::vector<std::string> reseeded = one;
    reseeded[reseeded.size() - 3] = "6";
    CHECK(play(scene, reseeded).trace != first.trace);
  }

  TEST("a dump should hold every entity's components and the scene data")
  {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "sfs_run_dumps";
    std::filesystem::remove_all(dir);
    play(scene,
         {"--deterministic",
          "--seconds",
          "1",
          "--dump-at",
          "0.5",
          "--dump-dir",
          dir.string()});
    const std::string dump = readFile(dir / "dump-0.5.json");
    CHECK(dump.find("\"sfs::TransformComponent\"") != std::string::npos);
    CHECK(dump.find("\"sfs::Wind\"") != std::string::npos);
    CHECK(dump.find("\"frame\"") != std::string::npos);
    std::filesystem::remove_all(dir);
  }

  TEST("a game should have its command line's own arguments")
  {
    RunGame game(scene);
    CHECK(game.init("test", 64, 64));
    CHECK(game.setRunOptions(*RunOptions::parse({"--", "--level", "3"})));
    CHECK(game.arguments() == std::vector<std::string>({"--level", "3"}));
  }

  std::filesystem::remove(scene);
  return testing::report("runTests");
}
