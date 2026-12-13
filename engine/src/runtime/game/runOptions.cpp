#include "engine/runtime/game/runOptions.h"

#include "engine/core/jobs/jobSystem.h"
#include "engine/runtime/serialization/sceneOverride.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace sfs
{

// How much `--jitter SEED` varies each task's time when it names no amount.
constexpr double DEFAULT_JITTER = 0.5;
// How far short of a time a sum of frame times may fall and still count as
// at it: far above the rounding, far below a frame.
constexpr double TIME_TOLERANCE = 1e-6;

const RunOptions::Flag RunOptions::FLAGS[] = {
    {.name = "--deterministic",
     .read = [](RunOptions& options, std::string_view, std::string_view)
     {
       options.deterministic = true;
       return std::string();
     },
     .valued = false},
    {.given = [](const RunOptions& options) { return !options.dumpAt.empty(); },
     .name = "--dump-at",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     { return options.readDumpAt(value); }},
    {.given = [](const RunOptions& options)
     { return !options.dumpDir.empty(); },
     .name = "--dump-dir",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.dumpDir = value;
       return std::string();
     }},
    {.name = "--fail-on",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     { return readRegex(flag, value, options.failOn); }},
    {.name = "--fixed-fps",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     { return readNumber(flag, value, options.fixedFrameRate); }},
    {.name = "--frames",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     { return readCount(flag, value, 1, options.frames); }},
    {.name = "--game",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.game = value;
       return std::string();
     }},
    {.given = [](const RunOptions& options) { return options.hashEvery > 0.0; },
     .name = "--hash-every",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     { return readNumber(flag, value, options.hashEvery); }},
    {.name = "--headless",
     .read = [](RunOptions& options, std::string_view, std::string_view)
     {
       options.headless = true;
       return std::string();
     },
     .valued = false},
    {.name = "--jitter",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     { return options.readJitter(value); }},
    {.name = "--latency",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     { return options.readLatency(value); }},
    {.name = "--log",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.log = value;
       return std::string();
     }},
    {.name = "--module",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.module = value;
       return std::string();
     }},
    {.name = "--overrides",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     { return options.readOverrides(value); }},
    {.name = "--plan-workers",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     {
       uint64_t workers = 0;
       std::string wrong = readCount(flag, value, 1, workers);
       options.lockstep.workers = static_cast<unsigned>(workers);
       return wrong;
     }},
    {.given = [](const RunOptions& options)
     { return !options.profile.empty(); },
     .name = "--profile",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.profile = value;
       return std::string();
     }},
    {.name = "--save-dir",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.saveDir = value;
       return std::string();
     }},
    {.name = "--scene",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.scene = value;
       return std::string();
     }},
    {.name = "--seconds",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     { return readNumber(flag, value, options.seconds); }},
    {.name = "--seed",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     {
       uint64_t seed = 0;
       std::string wrong = readCount(flag, value, 0, seed);
       options.seed = seed;
       return wrong;
     }},
    {.given = [](const RunOptions& options)
     { return !options.overrides.empty(); },
     .name = "--set",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     { return options.readSet(value); }},
    {.name = "--threads",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     {
       uint64_t threads = 0;
       std::string wrong = readCount(flag, value, 1, threads);
       options.threads = static_cast<unsigned>(threads);
       return wrong;
     }},
    {.given = [](const RunOptions& options) { return !options.trace.empty(); },
     .name = "--trace",
     .read = [](RunOptions& options, std::string_view, std::string_view value)
     {
       options.trace = value;
       return std::string();
     }},
    {.name = "--until",
     .read = [](RunOptions& options,
                std::string_view flag,
                std::string_view value)
     { return readRegex(flag, value, options.until); }}};

std::string_view RunOptions::debugFlag() const
{
  for (const Flag& flag : FLAGS)
    if (flag.given && flag.given(*this))
      return flag.name;

  return {};
}

std::expected<RunOptions, std::string>
RunOptions::parse(const std::vector<std::string>& arguments)
{
  RunOptions options;

  for (std::size_t i = 0; i < arguments.size(); ++i)
  {
    const std::string& name = arguments[i];

    if (name == "--")
    {
      options.arguments.assign(
          arguments.begin() + static_cast<std::ptrdiff_t>(i) + 1,
          arguments.end());
      break;
    }

    const Flag* flag =
        std::find_if(std::begin(FLAGS),
                     std::end(FLAGS),
                     [&name](const Flag& known) { return known.name == name; });

    if (flag == std::end(FLAGS))
      return std::unexpected("There's no " + name +
                             " option; the game's own arguments go after --.");

    if (flag->valued && i + 1 >= arguments.size())
      return std::unexpected(name + " needs a value after it.");

    const std::string_view value =
        flag->valued ? std::string_view(arguments[++i]) : std::string_view();

    if (const std::string wrong = flag->read(options, flag->name, value);
        !wrong.empty())
      return std::unexpected(wrong);
  }

  return options;
}

bool RunOptions::reached(double gameTime, double at)
{
  return gameTime >= at - TIME_TOLERANCE;
}

std::optional<uint64_t> RunOptions::count(std::string_view text, uint64_t least)
{
  uint64_t value = 0;
  const char* end = text.data() + text.size();
  const auto [stop, error] = std::from_chars(text.data(), end, value);

  if (error != std::errc() || stop != end || value < least)
    return std::nullopt;

  return value;
}

std::optional<double> RunOptions::number(std::string_view text, bool zero)
{
  double value = 0.0;
  const char* end = text.data() + text.size();
  const auto [stop, error] = std::from_chars(text.data(), end, value);

  if (error != std::errc() || stop != end || !std::isfinite(value) ||
      value < 0.0 || (value == 0.0 && !zero))
    return std::nullopt;

  return value;
}

std::string RunOptions::readCount(std::string_view flag,
                                  std::string_view value,
                                  uint64_t least,
                                  uint64_t& into)
{
  const std::optional<uint64_t> whole = count(value, least);

  if (!whole)
    return std::string(flag) + " takes a whole number" +
           (least > 0 ? " above 0" : "") + ", not '" + std::string(value) +
           "'.";

  into = *whole;
  return {};
}

std::string RunOptions::readDumpAt(std::string_view value)
{
  for (std::size_t at = 0; at <= value.size();)
  {
    const std::size_t comma = std::min(value.find(',', at), value.size());
    const std::optional<double> seconds =
        number(value.substr(at, comma - at), true);

    if (!seconds)
      return "--dump-at takes game seconds, separated by commas, not '" +
             std::string(value) + "'.";

    dumpAt.push_back(*seconds);
    at = comma + 1;
  }

  return {};
}

std::string RunOptions::readJitter(std::string_view value)
{
  const std::size_t colon = value.find(':');
  const std::optional<uint64_t> seeded = count(value.substr(0, colon), 0);
  const std::optional<double> amount =
      colon == std::string_view::npos ? std::optional(DEFAULT_JITTER)
                                      : number(value.substr(colon + 1), true);

  if (!seeded || !amount || *amount > 1.0)
    return "--jitter takes a seed and an amount from 0 to 1 (SEED[:AMOUNT]), "
           "not '" +
           std::string(value) + "'.";

  lockstep.seed = *seeded;
  lockstep.jitter = *amount;
  return {};
}

std::string RunOptions::readLatency(std::string_view value)
{
  const std::size_t colon = value.find(':');
  const std::string_view model = value.substr(0, colon);
  const std::optional<double> scale =
      colon == std::string_view::npos ? std::optional(1.0)
                                      : number(value.substr(colon + 1), true);

  if (model == "zero" && colon == std::string_view::npos)
  {
    lockstep.latency = JobSystem::LockstepTiming::Latency::Zero;
    return {};
  }

  if (model != "estimate" || !scale)
    return "--latency takes zero or estimate[:scale], not '" +
           std::string(value) + "'.";

  lockstep.latency = JobSystem::LockstepTiming::Latency::Estimate;
  lockstep.scale = *scale;
  return {};
}

std::string RunOptions::readNumber(std::string_view flag,
                                   std::string_view value,
                                   double& into)
{
  const std::optional<double> read = number(value, false);

  if (!read)
    return std::string(flag) + " takes a number above 0, not '" +
           std::string(value) + "'.";

  into = *read;
  return {};
}

std::string RunOptions::readOverrides(const std::filesystem::path& file)
{
  // In the order the file has them, as --set's are in the command line's.
  std::ifstream in(file);
  const nlohmann::ordered_json written =
      in ? nlohmann::ordered_json::parse(in, nullptr, false)
         : nlohmann::ordered_json();

  if (!written.is_object())
    return "--overrides takes a JSON file of an object, its keys targets and "
           "its values what's set there; '" +
           file.string() + "' isn't one.";

  for (const auto& [target, value] : written.items())
  {
    std::expected<SceneOverride, std::string> parsed =
        SceneOverride::parse(target + "=" + value.dump());

    if (!parsed)
      return "--overrides: " + parsed.error() + ".";

    overrides.push_back(std::move(*parsed));
  }

  return {};
}

std::string RunOptions::readRegex(std::string_view flag,
                                  std::string_view value,
                                  std::string& into)
{
  try
  {
    const std::regex compiled(value.begin(), value.end());
  }
  catch (const std::regex_error&)
  {
    return std::string(flag) + " takes a regular expression, not '" +
           std::string(value) + "'.";
  }

  into = value;
  return {};
}

std::string RunOptions::readSet(std::string_view value)
{
  std::expected<SceneOverride, std::string> parsed =
      SceneOverride::parse(value);

  if (!parsed)
    return "--set: " + parsed.error() + ".";

  overrides.push_back(std::move(*parsed));
  return {};
}

} // namespace sfs
