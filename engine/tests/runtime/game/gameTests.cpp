#include "../../testHarness.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/facilities/graphics.h"
#include "engine/runtime/facilities/jobs.h"
#include "engine/runtime/facilities/meshes.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/game/game.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/backend/nullRenderBackend.h"
#include "engine/runtime/rendering/modules/grassModule.h"
#include "engine/runtime/rendering/modules/uiModule.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/ui/layer.h"
#include "engine/runtime/ui/ui.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <SDL.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace sfs;

namespace
{

// What the scene saw of its frames.
struct Seen
{
  double gameTime = 0.0;
  uint64_t frames = 0;
  double pace = 0.0;
  double realTime = 0.0;
  double realNowSinceStart = 0.0;
  int steps = 0;
  double stepped = 0.0;
};

// Counts its steps and adds up their game time.
class StepCounter : public System
{
public:
  explicit StepCounter(Seen& seen) : m_seen(seen) {}

  void update(double deltaTime) override
  {
    ++m_seen.steps;
    m_seen.stepped += deltaTime;
  }

private:
  Seen& m_seen;
};

// Ends the game at a frame, with a code, or by throwing.
class Ender : public GameObject
{
public:
  Ender(Seen& seen, uint64_t lastFrame, int exitCode, bool crash)
      : m_crash(crash), m_exitCode(exitCode), m_lastFrame(lastFrame),
        m_seen(seen)
  {
  }

  void onUpdate(double) override
  {
    if (time().frame() == 1)
      m_start = time().realNow();

    if (time().frame() == 30)
      LOG_INFO("frame thirty");

    if (time().frame() < m_lastFrame)
      return;

    if (m_crash)
      throw std::runtime_error("a script's bug");

    m_seen.frames = time().frame();
    m_seen.gameTime = time().gameTime();
    m_seen.pace = time().pace();
    m_seen.realTime = time().realTime();
    m_seen.realNowSinceStart =
        std::chrono::duration<double>(time().realNow() - m_start).count();

    if (Game* game = scene().tryGame())
      game->quit(m_exitCode);
  }

private:
  bool m_crash = false;
  int m_exitCode = exitCodes::PASSED;
  uint64_t m_lastFrame = 0;
  Seen& m_seen;
  std::chrono::steady_clock::time_point m_start;
};

// Sets the scene's time scale and step cap as its first frame runs.
class Configurer : public System
{
public:
  Configurer(double timeScale, double maxTimeStep)
      : m_maxTimeStep(maxTimeStep), m_timeScale(timeScale)
  {
  }

  void update(double) override
  {
    if (m_done)
      return;

    registry->setTimeScale(m_timeScale);
    registry->setMaxTimeStep(m_maxTimeStep, 16);
    m_done = true;
  }

private:
  bool m_done = false;
  double m_maxTimeStep = 0.0;
  double m_timeScale = 1.0;
};

// A game on the null backend, its scene a step counter and an ender.
class TestGame : public Game
{
public:
  TestGame(uint64_t lastFrame, int exitCode, bool crash = false)
      : m_crash(crash), m_exitCode(exitCode), m_lastFrame(lastFrame)
  {
  }

  Seen seen;
  double maxTimeStep = 0.0;
  double timeScale = 1.0;

protected:
  std::unique_ptr<IRenderBackend> makeRenderBackend() override
  {
    return std::make_unique<NullRenderBackend>();
  }

  void onDestroy() override {}

  void onSetup() override
  {
    Scene* scene = sceneManager().createScene<Scene>();
    scene->addSystem<StepCounter>(seen);
    scene->addSystem<Configurer>(timeScale, maxTimeStep);
    scene->createObject<Ender>(seen, m_lastFrame, m_exitCode, m_crash);
  }

private:
  bool m_crash = false;
  int m_exitCode = exitCodes::PASSED;
  uint64_t m_lastFrame = 0;
};

// A heads-up display: a line of text in a panel.
class Hud : public ui::Layer
{
public:
  ui::View body() override
  {
    using namespace ui;
    return VStack{Text("Wave 1")}.padding().background(Panel());
  }
};

// What a headless scene had, seen from inside it on its last frame.
struct Headless
{
  bool cubeMeasured = false;
  bool grassMapped = false;
  bool graphicsHeadless = false;
  bool jobRan = false;
  bool uiLaidOut = false;
  glm::ivec2 viewport{0, 0};
};

// Looks at the scene's meshes, grass and UI on its last frame, then quits.
class Inspector : public GameObject
{
public:
  Inspector(Headless& seen, uint64_t lastFrame)
      : m_lastFrame(lastFrame), m_seen(seen)
  {
  }

  void onUpdate(double) override
  {
    if (!m_job.valid())
      m_job = jobs().submit([] { return 7; });

    if (time().frame() < m_lastFrame)
      return;

    // (Fixed frames run as fast as they can: the job's worker, below normal
    // priority, may not have had its turn yet. It's waited for, as a test
    // may.)
    m_job.wait();
    m_seen.jobRan = m_job.ready() && m_job.get() == 7;

    const facility::Meshes meshes = scene().meshes();
    const Aabb* cube = meshes.bounds(meshes.find("builtin:cube"));
    m_seen.cubeMeasured = cube && !cube->empty();
    const facility::Graphics graphics = scene().graphics();
    m_seen.graphicsHeadless = graphics.headless();
    GrassModule* grass = graphics.module<GrassModule>();
    const Entity lawn = scene().findEntity("Lawn");
    m_seen.grassMapped = grass && lawn.isValid() && grass->maps(lawn);
    UiModule* ui = graphics.module<UiModule>();
    m_seen.uiLaidOut = ui && !ui->hits().empty();
    Game* game = scene().tryGame();

    if (!game)
      return;

    m_seen.viewport = game->pixelSize();
    game->quit(exitCodes::PASSED);
  }

private:
  AsyncResult<int> m_job;
  uint64_t m_lastFrame = 0;
  Headless& m_seen;
};

// A game on the null backend that plays a scene file with a mesh and a lawn,
// a HUD and an inspector.
class HeadlessGame : public Game
{
public:
  HeadlessGame(std::filesystem::path scene, uint64_t lastFrame)
      : m_lastFrame(lastFrame), m_scene(std::move(scene))
  {
  }

  Headless seen;
  bool played = false;

  using Game::sceneBackends;

protected:
  std::unique_ptr<IRenderBackend> makeRenderBackend() override
  {
    return std::make_unique<NullRenderBackend>();
  }

  void onDestroy() override {}

  void onSetup() override
  {
    played = playScene(m_scene);

    if (!played)
      return;

    Scene& scene = *sceneManager().current();
    scene.createObject<Hud>();
    scene.createObject<Inspector>(seen, m_lastFrame);
  }

private:
  uint64_t m_lastFrame = 0;
  std::filesystem::path m_scene;
};

bool near(double a, double b) { return std::abs(a - b) < 1e-9; }
} // namespace

int main()
{
  const testing::ScopedEnvironment noDialog("SFS_NO_ERROR_DIALOG", "1");

  TEST("a fixed-frame game should run its frames to exact times and steps")
  {
    TestGame game(120, exitCodes::PASSED);
    game.timeScale = 2.0;
    game.maxTimeStep = 1.0 / 120.0;
    CHECK(game.init("test", 64, 64));
    game.setFixedFrameTime(1.0 / 60.0);
    game.setup();
    CHECK(game.run() == exitCodes::PASSED);
    CHECK(game.seen.frames == 120);
    CHECK(near(game.seen.realTime, 2.0));
    CHECK(near(game.seen.realNowSinceStart, 119.0 / 60.0));
    // The first frame ran unscaled, before the scale was set; the next 119
    // at twice the time, each in four steps of 1/120 s.
    CHECK(near(game.seen.gameTime, 1.0 / 60.0 + 119.0 / 30.0));
    CHECK(game.seen.steps == 1 + 119 * 4);
    CHECK(near(game.seen.stepped, game.seen.gameTime));
    CHECK(near(game.seen.pace, 2.0));
  }

  TEST("a fixed-frame game's log should be stamped with its game time and "
       "frame")
  {
    std::vector<std::string> lines;
    const Logger::SinkId sink =
        Logger::addSink([&lines](Logger::Level, const std::string& line)
                        { lines.push_back(line); });
    TestGame game(40, exitCodes::PASSED);
    CHECK(game.init("test", 64, 64));
    game.setFixedFrameTime(0.5);
    game.setup();
    game.run();
    Logger::removeSink(sink);
    bool stamped = false;

    for (const std::string& line : lines)
      stamped |= line.rfind("g 14.500 f 30 | frame thirty", 0) == 0;

    CHECK(stamped);
  }

  TEST("the code a game quits with should be what run() returns")
  {
    TestGame game(3, exitCodes::FAILED);
    CHECK(game.init("test", 64, 64));
    game.setFixedFrameTime(1.0 / 60.0);
    game.setup();
    CHECK(game.run() == exitCodes::FAILED);
    CHECK(game.exitCode() == exitCodes::FAILED);
  }

  TEST("a throw in a frame should end the game as crashed")
  {
    TestGame game(2, exitCodes::PASSED, true);
    CHECK(game.init("test", 64, 64));
    game.setFixedFrameTime(1.0 / 60.0);
    game.setup();
    CHECK(game.run() == exitCodes::CRASHED);
  }

  TEST("a game on measured frames should give its real time and pace")
  {
    TestGame game(3, exitCodes::PASSED);
    CHECK(game.init("test", 64, 64));
    game.setup();
    CHECK(game.run() == exitCodes::PASSED);
    CHECK(game.seen.frames == 3);
    CHECK(game.seen.realTime >= 0.0 && game.seen.realTime <= 0.3);
    CHECK(game.seen.pace > 0.0);
  }

  TEST("a headless game should play a scene with meshes and grass, with no "
       "video or audio, and lay out no UI, which is only drawn")
  {
    const std::filesystem::path file =
        std::filesystem::temp_directory_path() / "sfs_headless_play.scene";
    std::ofstream(file) << R"({"formatVersion": 2, "systems": [],
      "entities": [
        {"sfs::NameComponent": {"name": "Crate"},
         "sfs::TransformComponent": {"position": [0, 0, 0.5]},
         "sfs::MeshRendererComponent": {"mesh": "builtin:cube"}},
        {"sfs::NameComponent": {"name": "Lawn"},
         "sfs::TransformComponent": {"position": [0, 0, 0]},
         "sfs::MeshRendererComponent": {"mesh": "builtin:plane"},
         "sfs::GrassComponent": {"density": 20.0}},
        {"sfs::NameComponent": {"name": "Eye"},
         "sfs::TransformComponent": {"position": [0, -8, 4]},
         "sfs::CameraComponent": {}}]})";

    HeadlessGame game(file, 30);
    CHECK(game.init("test", 320, 180));
    CHECK(game.headless());
    CHECK(SDL_WasInit(SDL_INIT_VIDEO | SDL_INIT_AUDIO) == 0);
    game.setFixedFrameTime(1.0 / 60.0);
    game.setup();
    CHECK(game.played);
    CHECK(game.sceneBackends() && game.sceneBackends()->workers);
    CHECK(game.run() == exitCodes::PASSED);
    CHECK(game.seen.cubeMeasured);
    CHECK(game.seen.grassMapped);
    CHECK(!game.seen.uiLaidOut);
    CHECK(game.seen.graphicsHeadless);
    CHECK(game.seen.jobRan);
    CHECK(game.seen.viewport == glm::ivec2(320, 180));
    std::filesystem::remove(file);
  }

  return testing::report("gameTests");
}
