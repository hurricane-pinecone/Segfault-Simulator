#include "../../testHarness.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <typeinfo>
#include <vector>

using namespace sfs;
namespace fs = std::filesystem;

// Outside the anonymous namespace, so its profiled names read plainly.
class Spawner
{
public:
  void spawn() const { SFS_PROFILE_FUNCTION(); }
};

namespace
{

// The report's row of a name in a list ("scopes" or "counters"); null if
// it has none.
const nlohmann::json*
rowOf(const nlohmann::json& report, const char* list, const std::string& name)
{
  for (const nlohmann::json& row : report[list])
    if (row["name"] == name)
      return &row;

  return nullptr;
}

nlohmann::json readReport(const fs::path& file)
{
  std::ifstream in(file);
  return nlohmann::json::parse(in, nullptr, false);
}

} // namespace

int main()
{
  debugFeatures::allow(true);
  const fs::path folder = fs::temp_directory_path() / "sfs-profiling-tests";
  fs::create_directories(folder);

  TEST("scopes should do nothing before anything asks for times")
  {
    profiling::configure({});
    CHECK(!profiling::active());
  }

  TEST("a label should be one lasting copy per text")
  {
    const char* first = profiling::label("render/", std::string("Sky"));
    const char* again = profiling::label("render/", std::string("Sky"));
    CHECK(std::string(first) == "render/Sky");
    CHECK(first == again);
  }

  TEST("the report should hold each scope's totals, calls and share, sorted "
       "by time, and each counter's")
  {
    const fs::path file = folder / "report.json";
    profiling::configure({.report = file});
    CHECK(profiling::active());

    for (int frame = 0; frame < 3; ++frame)
    {
      {
        SFS_PROFILE_SCOPE("tests/outer");
        Spawner().spawn();
        Spawner().spawn();
        {
          SFS_PROFILE_SCOPE("tests/inner");
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        const profiling::Scope typed("update/", typeid(Spawner));
      }

      SFS_PROFILE_COUNT("tests/spawned", 2);
      profiling::endFrame();
    }

    profiling::finish();
    const nlohmann::json report = readReport(file);
    CHECK(report.is_object());
    CHECK(report["frames"] == 3);

    const nlohmann::json* outer = rowOf(report, "scopes", "tests/outer");
    const nlohmann::json* inner = rowOf(report, "scopes", "tests/inner");
    const nlohmann::json* spawn = rowOf(report, "scopes", "Spawner::spawn");
    const nlohmann::json* typed = rowOf(report, "scopes", "update/Spawner");
    const nlohmann::json* spawned = rowOf(report, "counters", "tests/spawned");
    CHECK(outer && inner && spawn && typed && spawned);

    if (outer && inner && spawn && typed && spawned)
    {
      CHECK((*outer)["calls"] == 3);
      CHECK((*spawn)["calls"] == 6);
      CHECK((*inner)["totalMs"].get<double>() >= 6.0);
      CHECK((*outer)["totalMs"].get<double>() >=
            (*inner)["totalMs"].get<double>());
      CHECK((*outer)["share"].get<double>() > 0.0);
      CHECK((*outer)["share"].get<double>() <= 1.0);
      CHECK((*spawned)["total"] == 6);
      CHECK((*spawned)["maxPerFrame"] == 2);
      CHECK(report["scopes"][0]["name"] == "tests/outer");
    }
  }

  TEST("a span timed elsewhere should add to its name's times as a scope "
       "would")
  {
    const fs::path file = folder / "added.json";
    profiling::configure({.report = file});
    const profiling::Marker* gpu = profiling::marker("tests/gpu pass");

    for (int frame = 0; frame < 4; ++frame)
    {
      profiling::addTime(gpu, 3'000'000); // 3 ms
      profiling::endFrame();
    }

    profiling::finish();
    const nlohmann::json report = readReport(file);
    const nlohmann::json* row = rowOf(report, "scopes", "tests/gpu pass");
    CHECK(row != nullptr);

    if (row)
    {
      CHECK((*row)["calls"] == 4);
      CHECK(std::abs((*row)["totalMs"].get<double>() - 12.0) < 1e-6);
      CHECK(std::abs((*row)["maxMsPerFrame"].get<double>() - 3.0) < 1e-6);
    }
  }

  TEST("scopes on other threads should add up under one name")
  {
    const fs::path file = folder / "threads.json";
    profiling::configure({.report = file});
    std::vector<std::thread> threads;

    for (int t = 0; t < 4; ++t)
      threads.emplace_back(
          []
          {
            for (int i = 0; i < 100; ++i)
            {
              SFS_PROFILE_SCOPE("tests/worker");
            }
          });

    for (std::thread& thread : threads)
      thread.join();

    profiling::endFrame();
    profiling::finish();
    const nlohmann::json report = readReport(file);
    const nlohmann::json* worker = rowOf(report, "scopes", "tests/worker");
    CHECK(worker && (*worker)["calls"] == 400);
  }

  TEST("SFS_PROFILE=1 should log the periodic lines every few frames when "
       "the host counts them in frames")
  {
    std::vector<std::string> lines;
    const Logger::SinkId sink =
        Logger::addSink([&lines](Logger::Level, const std::string& line)
                        { lines.push_back(line); });
#ifdef _WIN32
    _putenv_s("SFS_PROFILE", "1");
#else
    setenv("SFS_PROFILE", "1", 1);
#endif
    profiling::configure({.framesPerLog = 2});

    for (int frame = 0; frame < 5; ++frame)
    {
      {
        SFS_PROFILE_SCOPE("tests/periodic");
      }

      SFS_PROFILE_COUNT("tests/periodic count", 3);
      profiling::endFrame();
    }

    Logger::flush();
    Logger::removeSink(sink);
    int times = 0;
    int counts = 0;

    for (const std::string& line : lines)
    {
      if (line.find("CPU ms/frame over 2 frames") != std::string::npos &&
          line.find("tests/periodic") != std::string::npos)
        times += 1;

      if (line.find("CPU counts/frame over 2 frames") != std::string::npos &&
          line.find("tests/periodic count 3.0;") != std::string::npos)
        counts += 1;
    }

    CHECK(times == 2);
    CHECK(counts == 2);
#ifdef _WIN32
    _putenv_s("SFS_PROFILE", "");
#else
    unsetenv("SFS_PROFILE");
#endif
    profiling::configure({});
  }

  fs::remove_all(folder);
  return testing::report("profilingTests");
}
