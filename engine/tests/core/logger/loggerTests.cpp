#include "../../testHarness.h"
#include "engine/core/logger/logger.h"

#include <cstddef>
#include <string>
#include <vector>

using namespace sfs;

namespace
{
std::size_t count(const std::vector<std::string>& lines,
                  const std::string& part)
{
  std::size_t found = 0;

  for (const std::string& line : lines)
    if (line.find(part) != std::string::npos)
      ++found;

  return found;
}
} // namespace

int main()
{
  double seconds = 0.0;
  int frame = 0;
  std::vector<std::string> lines;
  const Logger::SinkId sink =
      Logger::addSink([&lines](Logger::Level, const std::string& line)
                      { lines.push_back(line); });
  Logger::setClock(
      {.seconds = [&seconds] { return seconds; },
       .stamp = [&frame] { return "f " + std::to_string(frame); }});

  TEST("a line should carry the clock's stamp")
  {
    lines.clear();
    frame = 7;
    LOG_INFO("stamped");
    CHECK(lines.size() == 1);
    CHECK(!lines.empty() && lines.front().rfind("f 7 | stamped", 0) == 0);
  }

  TEST("repeats within a second of the clock should be held, then written "
       "as a count once the clock moves on, however little real time passed")
  {
    lines.clear();

    for (int i = 0; i < 5; ++i)
      LOG_INFO("again");

    CHECK(count(lines, "again") == 1);

    seconds += 0.5;
    Logger::update();
    CHECK(count(lines, "again") == 1);

    seconds += 0.6;
    Logger::update();
    CHECK(count(lines, "again (repeated 4 more times)") == 1);
  }

  TEST("the same line a clock second later should be written again")
  {
    lines.clear();
    LOG_INFO("later");
    seconds += 1.5;
    LOG_INFO("later");
    CHECK(count(lines, "later") == 2);
  }

  TEST("a line held as a repeat should be written before a different one")
  {
    lines.clear();
    LOG_INFO("first");
    LOG_INFO("first");
    LOG_INFO("second");
    CHECK(lines.size() == 3);
    CHECK(lines.size() == 3 &&
          lines[1].find("first (repeated 1 more time)") != std::string::npos);
  }

  TEST("an empty clock should stamp with the time of day again")
  {
    Logger::setClock({});
    lines.clear();
    frame = 99;
    LOG_INFO("wall");
    CHECK(lines.size() == 1);
    CHECK(!lines.empty() && lines.front().find("f 99") == std::string::npos);
  }

  Logger::flush();
  Logger::removeSink(sink);
  return testing::report("loggerTests");
}
