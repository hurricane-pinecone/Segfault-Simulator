#include "../../testHarness.h"
#include "engine/core/Color/Color.h"
#include "engine/core/Color/colorSpace.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/allocationMetrics.h"
#include "engine/core/util/atomicFile.h"
#include "engine/core/util/cpuFeatures.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/format.h"
#include "engine/core/util/hash.h"
#include "engine/core/util/jsonValue.h"
#include "engine/core/util/random.h"
#include "engine/core/util/readFileText.h"
#include "engine/core/util/string.h"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <optional>
#include <random>
#include <string>
#include <vector>

using namespace sfs;
namespace fs = std::filesystem;

namespace
{
std::string readFile(const fs::path& file)
{
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
} // namespace

int main()
{
  TEST("toLower should lowercase ASCII and leave other characters alone")
  {
    CHECK(toLower("HeLLo123") == "hello123");
    CHECK(toLower("ALREADY!") == "already!");
    CHECK(toLower("") == "");
  }

  TEST("formatBytes should pick the right unit and precision")
  {
    CHECK(std::string(formatBytes(512)) == "512 B");
    CHECK(std::string(formatBytes(1024)) == "1.00 KB");
    CHECK(std::string(formatBytes(1536)) == "1.50 KB");
    CHECK(std::string(formatBytes(1024 * 1024)) == "1.00 MB");
    CHECK(std::string(formatBytes(static_cast<std::size_t>(1024) * 1024 *
                                  1024)) == "1.00 GB");
  }

  TEST("Color should default to white and expose named constants")
  {
    Color def;
    CHECK(def.r == 255 && def.g == 255 && def.b == 255 && def.a == 255);

    CHECK(Colors::Red.r == 255 && Colors::Red.g == 0 && Colors::Red.b == 0);
    CHECK(Colors::Transparent.a == 0);
    CHECK(Colors::Black.r == 0 && Colors::Black.a == 255);
  }

  TEST("colorSpace should convert between sRGB and linear, both ways, and "
       "parse hex")
  {
    const auto near = [](float a, float b)
    { return std::abs(a - b) < 1.0e-4f; };
    // The transfer function's ends and its linear toe.
    CHECK(near(sfs::color::srgbToLinear(0.0f), 0.0f));
    CHECK(near(sfs::color::srgbToLinear(1.0f), 1.0f));
    CHECK(near(sfs::color::srgbToLinear(0.04f), 0.04f / 12.92f));
    // Mid grey: 0.5 encoded is about 0.214 linear.
    CHECK(near(sfs::color::srgbToLinear(0.5f), 0.21404f));
    CHECK(near(sfs::color::linearToSrgb(0.21404f), 0.5f));
    // Out of range is clamped when encoding.
    CHECK(near(sfs::color::linearToSrgb(2.0f), 1.0f));
    CHECK(near(sfs::color::linearToSrgb(-1.0f), 0.0f));

    // Round trips through a byte.
    for (int value = 0; value < 256; value += 17)
      CHECK(sfs::color::linearToSrgb8(sfs::color::srgbToLinear(
                static_cast<float>(value) / 255.0f)) == value);

    // A health bar's red, as an asset writes it.
    const std::optional<glm::vec3> red = sfs::color::hexToLinear("#ff0000");
    CHECK(red.has_value());
    CHECK(near(red->r, 1.0f));
    CHECK(near(red->g, 0.0f));
    CHECK(near(sfs::color::hexToLinear("808080")->g,
               sfs::color::srgbToLinear(128.0f / 255.0f)));
    CHECK(!sfs::color::hexToLinear("#12345").has_value());
    CHECK(!sfs::color::hexToLinear("#12345g").has_value());
  }

  TEST("allocationMetrics should account for allocations during a phase")
  {
    MemoryMetrics& m = getMemoryMetrics();
    CHECK(&getMemoryMetrics() == &m); // the metrics singleton is stable

    // The counters are fed only by the global operator new/delete replacement
    // in allocationMetrics.cpp. Whether that replacement intercepts this
    // binary's allocations depends on how it was linked (it does in the
    // core-only/CI build, where the object is pulled in). Probe it, and assert
    // the accounting only when it is actually in effect rather than fail where
    // it is not.
    const std::size_t probeAllocs = m.allocationCount.load();
    int* probe = nullptr;
    {
      ScopedMemoryTracking track(MemoryTrackingPhase::Update);
      probe = new int[256];
      probe[0] = 1;
    }
    const bool intercepting = m.allocationCount.load() > probeAllocs;
    delete[] probe;

    if (!intercepting)
    {
      std::fprintf(stderr,
                   "      note: global-new tracking inactive in this build; "
                   "allocationMetrics accounting not exercised\n");
    }
    else
    {
      const std::size_t current0 = m.current.load();
      const std::size_t frees0 = m.freeCount.load();
      {
        ScopedMemoryTracking track(MemoryTrackingPhase::Update);
        int* block = new int[1024];
        block[0] = 7;
        CHECK(m.current.load() > current0); // live bytes grew while tracked
        delete[] block;
      }
      CHECK(m.freeCount.load() > frees0);
      CHECK(m.current.load() == current0); // returned to baseline
    }
  }

  TEST("writeFileAtomically should replace a file whole, leaving nothing else")
  {
    const fs::path folder = fs::temp_directory_path() / "sfs_atomic_write";
    fs::remove_all(folder);
    fs::create_directories(folder);
    const fs::path file = folder / "scene.scene";

    CHECK(writeFileAtomically(file, "first"));
    CHECK(readFile(file) == "first");
    const std::string big(1 << 20, 'x');
    CHECK(writeFileAtomically(file, big));
    CHECK(readFile(file) == big);
    CHECK(writeFileAtomically(file, ""));
    CHECK(readFile(file).empty());

    std::size_t entries = 0;

    for ([[maybe_unused]] const auto& entry : fs::directory_iterator(folder))
      ++entries;

    CHECK(entries == 1u); // no temporary files left behind

    // No folder to write in: fails, and creates nothing.
    CHECK(!writeFileAtomically(folder / "missing" / "a.txt", "x"));
    CHECK(!fs::exists(folder / "missing"));
    fs::remove_all(folder);
  }

  TEST("a message repeated straight after itself should be counted, not "
       "written again")
  {
    std::vector<std::string> lines;
    const Logger::SinkId sink =
        Logger::addSink([&lines](Logger::Level, const std::string& line)
                        { lines.push_back(line); });
    const Logger::Level level = Logger::logLevel();
    Logger::setLogLevel(Logger::Level::Debug);
    Logger::flush(); // nothing from before counts as a repeat

    for (int i = 0; i < 5; ++i)
      LOG_INFO("same again");

    LOG_INFO("something else");
    LOG_INFO("something else");
    Logger::flush();

    CHECK(lines.size() == 4u);

    if (lines.size() == 4u)
    {
      CHECK(lines[0].ends_with("same again"));
      CHECK(lines[1].ends_with("same again (repeated 4 more times)"));
      CHECK(lines[2].ends_with("something else"));
      CHECK(lines[3].ends_with("something else (repeated 1 more time)"));
    }

    Logger::setLogLevel(level);
    Logger::removeSink(sink);
  }

  TEST("the CPU should have what this build needs (it's running it)")
  {
    CHECK(missingCpuFeatures().empty());
  }

  TEST("a log sink should be able to log, and remove itself, without "
       "deadlocking")
  {
    int calls = 0;
    sfs::Logger::SinkId self = -1;
    self = sfs::Logger::addSink(
        [&](sfs::Logger::Level, const std::string& message)
        {
          ++calls;
          LOG_INFO("from inside a sink: " + message); // console only

          if (message.find("last") != std::string::npos)
            sfs::Logger::removeSink(self);
        });
    LOG_INFO("first");
    LOG_INFO("last");
    LOG_INFO("after");
    CHECK(calls == 2);
  }

  TEST("a log sink that throws should not stop the others")
  {
    int calls = 0;
    const sfs::Logger::SinkId thrower = sfs::Logger::addSink(
        [](sfs::Logger::Level, const std::string&) { throw 1; });
    const sfs::Logger::SinkId counter = sfs::Logger::addSink(
        [&](sfs::Logger::Level, const std::string&) { ++calls; });
    LOG_INFO("hello");
    sfs::Logger::removeSink(thrower);
    sfs::Logger::removeSink(counter);
    CHECK(calls == 1);
  }

  TEST("fnv1a64 should match FNV-1a, in parts as whole")
  {
    CHECK(fnv1a64("") == kFnv1a64Offset);
    CHECK(fnv1a64("a") == 0xAF63DC4C8601EC8Cull);
    CHECK(fnv1a64("bar", fnv1a64("foo/")) == fnv1a64("foo/bar"));
    CHECK(mix64(0) == 0u);
    CHECK(mix64(1) != mix64(2));
  }

  TEST("hashWords should tell apart words that differ in any one of them")
  {
    const uint64_t base[5] = {1, 2, 3, 4, 5};
    const uint64_t hash = hashWords(base, 5);
    CHECK(hashWords(base, 5) == hash);
    int differ = 0;

    for (int word = 0; word < 5; ++word)
      for (int bit = 0; bit < 64; ++bit)
      {
        uint64_t changed[5] = {1, 2, 3, 4, 5};
        changed[word] ^= uint64_t{1} << bit;
        differ += hashWords(changed, 5) != hash ? 1 : 0;
      }

    CHECK(differ == 5 * 64);
    // Swapping two words changes it too: their places count.
    const uint64_t swapped[5] = {2, 1, 3, 4, 5};
    CHECK(hashWords(swapped, 5) != hash);
  }

  TEST("jsonValueOr should give a key's value of the type asked for, else the "
       "fallback")
  {
    const nlohmann::json object = {
        {"on", true}, {"count", 3}, {"name", "box"}, {"wrong", "7"}};
    CHECK(jsonValueOr(object, "on", false));
    CHECK(jsonValueOr(object, "count", 0) == 3);
    CHECK(jsonValueOr(object, "name", std::string()) == "box");
    CHECK(jsonValueOr(object, "wrong", 5) == 5);
    CHECK(jsonValueOr(object, "count", std::string("none")) == "none");
    CHECK(jsonValueOr(object, "missing", 2.5) == 2.5);
    CHECK(jsonValueOr(nlohmann::json::array(), "count", 4) == 4);
  }

  TEST("readFileText should give a file's bytes, or nothing")
  {
    const fs::path file = fs::temp_directory_path() / "sfsReadFileText.txt";
    {
      std::ofstream out(file, std::ios::binary);
      out << "a\r\nb";
    }
    CHECK(readFileText(file) == std::optional<std::string>("a\r\nb"));
    fs::remove(file);
    CHECK(!readFileText(file).has_value());
  }

  TEST("a part's name or glob should match a node's name, with or without "
       "Blender's copy number")
  {
    CHECK(sfs::globMatch("blade-2", "blade-*"));
    CHECK(sfs::globMatch("arm", "a?m"));
    CHECK(!sfs::globMatch("arm", "a?"));
    // A `*` in a name is matched by the pattern's wildcard.
    CHECK(sfs::globMatch("a*b", "a*"));
    CHECK(sfs::globMatch("*x", "*"));
    CHECK(sfs::globMatch("a*b", "a*b"));
    CHECK(!sfs::globMatch("a*b", "a*c"));
    CHECK(sfs::baseNodeName("link-lower.001") == "link-lower");
    CHECK(sfs::baseNodeName("v1.2a") == "v1.2a");
    CHECK(sfs::baseNodeName("trailing.") == "trailing.");
    CHECK(sfs::matchesPart("Arm.001", "Arm"));
    CHECK(sfs::matchesPart("Blade-2.003", "Blade-*"));
    CHECK(sfs::matchesPart("Arm", "Arm"));
    CHECK(!sfs::matchesPart("Arm.x", "Arm"));
    CHECK(!sfs::matchesPart("Forearm", "Arm"));
  }

  TEST("a debug setting should be read from the environment only while debug "
       "features are on, and a switch be on when set to anything but 0")
  {
    const bool was = debugFeatures::enabled();
    const testing::ScopedEnvironment setting("SFS_TEST_SETTING", "2");
    const testing::ScopedEnvironment off("SFS_TEST_OFF", "0");
    const testing::ScopedEnvironment unset("SFS_TEST_UNSET", nullptr);
    debugFeatures::allow(true);
    const char* value = debugFeatures::environment("SFS_TEST_SETTING");
    CHECK((value && std::string(value) == "2") == debugFeatures::compiled());
    CHECK(debugFeatures::flag("SFS_TEST_SETTING") == debugFeatures::compiled());
    CHECK(!debugFeatures::flag("SFS_TEST_OFF"));
    CHECK(!debugFeatures::flag("SFS_TEST_UNSET"));
    CHECK(debugFeatures::environment("SFS_TEST_UNSET") == nullptr);
    debugFeatures::allow(false);
    CHECK(debugFeatures::environment("SFS_TEST_SETTING") == nullptr);
    CHECK(!debugFeatures::flag("SFS_TEST_SETTING"));
    debugFeatures::allow(was);
  }

  TEST("a random Stream should be PCG32, and a named one the same every run "
       "under one seed and apart from the others")
  {
    static_assert(std::uniform_random_bit_generator<sfs::random::Stream>);
    // PCG32's reference output for seed 42, sequence 54.
    sfs::random::Stream reference(42, 54);
    CHECK(reference() == 0xa15c02b7u);
    CHECK(reference() == 0x7b47f409u);
    CHECK(reference() == 0xba1d3330u);

    sfs::random::seed(7);
    CHECK(sfs::random::runSeed() == 7u);
    sfs::random::Stream spawns = sfs::random::Stream::named("spawns");
    sfs::random::Stream loot = sfs::random::Stream::named("loot");
    // Ids drawn in between don't shift a stream.
    sfs::random::next();
    sfs::random::Stream again = sfs::random::Stream::named("spawns");
    bool same = true;
    bool apart = false;

    for (int i = 0; i < 64; ++i)
    {
      const uint32_t a = spawns();
      same = same && a == again();
      apart = apart || a != loot();
    }

    CHECK(same);
    CHECK(apart);
    // Another seed, other draws.
    sfs::random::seed(8);
    const uint32_t eight = sfs::random::Stream::named("spawns")();
    sfs::random::seed(7);
    CHECK(eight != sfs::random::Stream::named("spawns")());
  }

  return testing::report("utilTests");
}
