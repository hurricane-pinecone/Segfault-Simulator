#include "format.h"

#include "document.h"
#include "formatBlankLines.h"
#include "formatOrder.h"
#include "formatTernaries.h"
#include "lintSupport.h"
#include "runProcess.h"
#include "sfs/codegen/parser.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <system_error>

namespace sfs::lsp
{

namespace
{

// How long clang-format may take on one file before it's stopped.
constexpr std::chrono::milliseconds CLANG_FORMAT_LIMIT{20000};

using TreePtr = std::unique_ptr<TSTree, decltype(&ts_tree_delete)>;

// How long `clang-format --version` may take.
constexpr std::chrono::milliseconds VERSION_LIMIT{5000};

TreePtr parse(TSParser* parser, std::string_view text)
{
  return TreePtr(codegen::parseCpp(parser, text), &ts_tree_delete);
}

bool isSource(const std::filesystem::path& path)
{
  const std::string extension = path.extension().string();
  return extension == ".cpp" || extension == ".cc" || extension == ".cxx";
}

// A program on PATH, or empty.
std::string onPath(const std::string& name)
{
  const char* path = std::getenv("PATH");

  if (!path)
    return {};
#if defined(_WIN32)
  constexpr char SEPARATOR = ';';
  const std::string file = name.ends_with(".exe") ? name : name + ".exe";
#else
  constexpr char SEPARATOR = ':';
  const std::string& file = name;
#endif
  std::error_code error;

  for (std::string_view rest = path; !rest.empty();)
  {
    const std::size_t at = rest.find(SEPARATOR);
    const std::string_view folder = rest.substr(0, at);
    rest =
        at == std::string_view::npos ? std::string_view() : rest.substr(at + 1);

    if (folder.empty())
      continue;

    const std::filesystem::path candidate =
        std::filesystem::path(folder) / file;

    if (std::filesystem::is_regular_file(candidate, error))
      return candidate.string();
  }

  return {};
}

// A configured program: a path as given, or a name found on PATH.
std::string resolve(const std::string& program)
{
  if (program.find('/') != std::string::npos ||
      program.find('\\') != std::string::npos)
  {
    std::error_code error;
    return std::filesystem::is_regular_file(program, error) ? program
                                                            : std::string();
  }

  return onPath(program);
}

// A file's text, trimmed; empty when it can't be read.
std::string readTrimmed(const std::filesystem::path& file)
{
  std::ifstream in(file, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  return std::string(lint::trimmed(text.str()));
}

// The git folder shared by a repo's worktrees (where the pre-commit hook puts
// what it installs), for the repo holding `start`; empty outside a repo. In a
// worktree, `.git` is a file naming the worktree's own folder, whose
// `commondir` names the shared one.
std::filesystem::path gitCommonDir(const std::filesystem::path& start)
{
  std::error_code error;

  for (std::filesystem::path folder = start; !folder.empty();
       folder = folder.parent_path())
  {
    const std::filesystem::path dotGit = folder / ".git";

    if (std::filesystem::is_directory(dotGit, error))
      return dotGit;

    if (std::filesystem::is_regular_file(dotGit, error))
    {
      const std::string link = readTrimmed(dotGit);

      if (!link.starts_with("gitdir:"))
        return {};

      std::filesystem::path own =
          std::string(lint::trimmed(std::string_view(link).substr(7)));

      if (own.is_relative())
        own = folder / own;

      const std::filesystem::path common = own / "commondir";

      if (!std::filesystem::is_regular_file(common, error))
        return own.lexically_normal();

      std::filesystem::path shared = readTrimmed(common);
      return (shared.is_relative() ? own / shared : shared).lexically_normal();
    }

    if (folder == folder.parent_path())
      break;
  }

  return {};
}

// Whether `program` reports exactly `version`.
bool reportsVersion(const std::string& program, const std::string& version)
{
  const ProcessResult run =
      runProcess({program, "--version"}, "", VERSION_LIMIT);
  return run.started && !run.timedOut && run.exitCode == 0 &&
         isClangFormatVersion(run.output, version);
}

// The clang-format reporting exactly `version` for the tree at `root`, or
// empty. A found one is remembered, so a server checks it once; a missing one
// is looked for again next time, so installing it needs no restart.
std::string pinnedClangFormat(const std::string& version,
                              const std::filesystem::path& root)
{
  static std::mutex mutex;
  static std::map<std::string, std::string> found;

  std::vector<std::string> candidates;
  std::string key = version;

  if (const std::filesystem::path git = gitCommonDir(root); !git.empty())
  {
    const std::filesystem::path installed = git / ("clang-format-" + version);
#if defined(_WIN32)
    candidates.push_back((installed / "Scripts" / "clang-format.exe").string());
#else
    candidates.push_back((installed / "bin" / "clang-format").string());
#endif
    key += "|" + git.string();
  }

  {
    const std::lock_guard lock(mutex);

    if (const auto known = found.find(key); known != found.end())
      return known->second;
  }

  const std::string major = version.substr(0, version.find('.'));

  for (const std::string& name :
       {std::string("clang-format"), "clang-format-" + major})
    if (std::string onThePath = onPath(name); !onThePath.empty())
      candidates.push_back(std::move(onThePath));

  for (const std::string& candidate : candidates)
  {
    std::error_code error;

    if (!std::filesystem::is_regular_file(candidate, error) ||
        !reportsVersion(candidate, version))
      continue;

    const std::lock_guard lock(mutex);
    found[key] = candidate;
    return candidate;
  }

  return {};
}

// The first line of a program's error output, for a note.
std::string firstLine(std::string_view errors)
{
  errors = lint::trimmed(errors);
  return std::string(errors.substr(0, errors.find('\n')));
}

std::vector<std::string_view> splitLines(std::string_view text)
{
  std::vector<std::string_view> lines;

  for (std::size_t start = 0; start < text.size();)
  {
    std::size_t end = text.find('\n', start);
    end = end == std::string_view::npos ? text.size() : end + 1;
    lines.push_back(text.substr(start, end - start));
    start = end;
  }

  return lines;
}

// The lines that count for sameLines(), sorted.
std::vector<std::string_view> countedLines(std::string_view text)
{
  std::vector<std::string_view> counted;

  for (std::string_view line : splitLines(text))
  {
    while (!line.empty() && lint::isSpace(line.back()))
      line.remove_suffix(1);

    const std::string_view bare = lint::trimmed(line);

    if (bare.empty() || bare == "public:" || bare == "protected:" ||
        bare == "private:")
      continue;

    counted.push_back(line);
  }

  std::sort(counted.begin(), counted.end());
  return counted;
}

// Runs clang-format on `input` as the file `path`, with `extra` arguments.
ProcessResult callClangFormat(const std::string& program,
                              const std::filesystem::path& path,
                              std::vector<std::string> extra,
                              const std::string& input)
{
  std::vector<std::string> args = {
      program, "--assume-filename=" + path.string(), "--fallback-style=none"};
  args.insert(args.end(),
              std::make_move_iterator(extra.begin()),
              std::make_move_iterator(extra.end()));
  return runProcess(args, input, CLANG_FORMAT_LIMIT);
}

bool succeeded(const ProcessResult& run)
{
  return run.started && !run.timedOut && run.exitCode == 0;
}

// Reads the ColumnLimit and IndentWidth clang-format uses for `path`; false
// when it can't, or when the file isn't formatted at all.
bool readClangFormatSettings(const std::string& program,
                             const std::filesystem::path& path,
                             uint32_t& columnLimit,
                             uint32_t& indentWidth)
{
  const ProcessResult run =
      callClangFormat(program, path, {"--dump-config"}, "");

  if (!succeeded(run))
    return false;

  bool foundLimit = false;
  bool foundIndent = false;
  std::istringstream lines(run.output);

  for (std::string line; std::getline(lines, line);)
  {
    const std::size_t colon = line.find(':');

    if (colon == std::string::npos)
      continue;

    const std::string_view key =
        lint::trimmed(std::string_view(line).substr(0, colon));
    const std::string value(
        lint::trimmed(std::string_view(line).substr(colon + 1)));

    if (key == "DisableFormat" && value == "true")
      return false;

    const bool isLimit = key == "ColumnLimit";

    if (!isLimit && key != "IndentWidth")
      continue;

    char* end = nullptr;
    const auto number =
        static_cast<uint32_t>(std::strtoul(value.c_str(), &end, 10));

    if (value.empty() || *end != '\0')
      return false;

    if (isLimit)
    {
      columnLimit = number;
      foundLimit = true;
    }
    else
    {
      indentWidth = number;
      foundIndent = true;
    }
  }

  return foundLimit && foundIndent;
}

// How many line breaks a text has.
int64_t lineCount(std::string_view text)
{
  return static_cast<int64_t>(std::count(text.begin(), text.end(), '\n'));
}

// The 0-based last row of a range request in `text`, which clang-format and
// the passes may have made longer or shorter than the request's text.
int64_t lastRangeRow(const FormatRequest& request, std::string_view text)
{
  return static_cast<int64_t>(request.lastLine) - 1 + lineCount(text) -
         lineCount(request.text);
}

// The ternary pass over a formatted text, with clang-format run as the
// request's file; only in the request's range when it has one.
std::string withTernariesBroken(const std::string& text,
                                const FormatRequest& request,
                                const std::string& clangFormat,
                                TSParser* parser,
                                bool ranged,
                                std::vector<std::string>& notes)
{
  std::string lined = text;
  const bool addedBreak = !lined.empty() && lined.back() != '\n';

  if (addedBreak)
    lined += '\n';

  const TreePtr tree = parse(parser, lined);

  if (!tree)
    return text;

  const TernaryFormatting formatting{
      [&](uint32_t& columnLimit, uint32_t& indentWidth)
      {
        return readClangFormatSettings(
            clangFormat, request.path, columnLimit, indentWidth);
      },
      [&](const std::string& input, uint32_t columnLimit, std::string& out)
      {
        const ProcessResult run = callClangFormat(
            clangFormat,
            request.path,
            {"--style={BasedOnStyle: InheritParentConfig, ColumnLimit: " +
             std::to_string(columnLimit) + "}"},
            input);

        if (!succeeded(run))
          return false;

        out = run.output;
        return true;
      }};
  const uint32_t first = ranged ? request.firstLine - 1 : 0;
  const uint32_t last = ranged ? static_cast<uint32_t>(std::max<int64_t>(
                                     lastRangeRow(request, lined), first))
                               : UINT32_MAX;
  std::string out =
      breakTernaries(lined, tree.get(), formatting, notes, first, last);

  if (addedBreak && !out.empty() && out.back() == '\n')
    out.pop_back();

  return out;
}

// Reads a `true` or `false` value into `flag`, or notes that it's neither.
void readFlag(std::string_view key,
              std::string_view value,
              bool& flag,
              std::vector<std::string>& problems)
{
  if (value == "true" || value == "false")
    flag = value == "true";
  else
    problems.push_back(std::string(key) + " is true or false, not '" +
                       std::string(value) + "'");
}

} // namespace

HouseStyle parseHouseStyle(std::string_view text)
{
  HouseStyle style;
  style.on = true;
  std::istringstream lines{std::string(text)};

  for (std::string line; std::getline(lines, line);)
  {
    const std::string_view bare = lint::trimmed(line);

    if (bare.empty() || bare.front() == '#')
      continue;

    const std::size_t colon = bare.find(':');

    if (colon == std::string_view::npos)
    {
      style.problems.push_back("a line isn't 'key: value': " +
                               std::string(bare));
      continue;
    }

    const std::string_view key = lint::trimmed(bare.substr(0, colon));
    const std::string_view value = lint::trimmed(bare.substr(colon + 1));

    if (key == "sort-fields")
      readFlag(key, value, style.sortFields, style.problems);
    else if (key == "break-ternaries")
      readFlag(key, value, style.breakTernaries, style.problems);
    else if (key == "clang-format")
    {
      if (!value.empty() &&
          value.find_first_not_of("0123456789.") == std::string_view::npos)
        style.clangFormatVersion = std::string(value);
      else
        style.problems.push_back("clang-format: '" + std::string(value) +
                                 "' isn't a version (such as 17.0.6)");
    }
    else if (key == "exclude")
    {
      for (const std::string_view item : lint::splitTerms(value))
      {
        std::string folder(item);
        std::replace(folder.begin(), folder.end(), '\\', '/');

        while (!folder.empty() && folder.back() == '/')
          folder.pop_back();

        if (!folder.empty())
          style.exclude.push_back(std::move(folder));
      }
    }
    else
      style.problems.push_back("unknown key '" + std::string(key) + "'");
  }

  return style;
}

HouseStyle houseStyleFor(const std::filesystem::path& file)
{
  std::error_code error;

  for (std::filesystem::path folder = file.parent_path(); !folder.empty();
       folder = folder.parent_path())
  {
    const std::filesystem::path config = folder / ".sfs-format";

    if (std::filesystem::is_regular_file(config, error))
    {
      std::ifstream in(config, std::ios::binary);
      std::stringstream text;
      text << in.rdbuf();
      HouseStyle style = parseHouseStyle(text.str());
      style.root = folder;
      return style;
    }

    if (folder == folder.parent_path())
      break;
  }

  return {};
}

bool isExcluded(const HouseStyle& style, const std::filesystem::path& file)
{
  if (!style.on || style.exclude.empty())
    return false;

  const std::string relative =
      file.lexically_normal()
          .lexically_relative(style.root.lexically_normal())
          .generic_string();

  if (relative.empty() || relative.starts_with(".."))
    return false;

  for (const std::string& folder : style.exclude)
    if (relative == folder || relative.starts_with(folder + "/"))
      return true;

  return false;
}

std::string findClangFormat(const std::string& configured,
                            const std::string& pinnedVersion,
                            const std::filesystem::path& root)
{
  if (!configured.empty())
    return resolve(configured);

  if (const char* variable = std::getenv("SFS_CLANG_FORMAT");
      variable && *variable)
    return resolve(variable);

  if (!pinnedVersion.empty())
    return pinnedClangFormat(pinnedVersion, root);

  for (const char* name : {"clang-format", "clang-format-17"})
    if (std::string found = onPath(name); !found.empty())
      return found;

  return {};
}

bool isClangFormatVersion(std::string_view versionOutput,
                          std::string_view version)
{
  const std::string wanted = "version " + std::string(version);

  for (std::size_t at = versionOutput.find(wanted);
       at != std::string_view::npos;
       at = versionOutput.find(wanted, at + 1))
  {
    const std::size_t end = at + wanted.size();

    if (end == versionOutput.size() ||
        (!std::isdigit(static_cast<unsigned char>(versionOutput[end])) &&
         versionOutput[end] != '.'))
      return true;
  }

  return false;
}

std::string missingPinnedClangFormat(const std::string& version)
{
  return "clang-format " + version +
         ", which .sfs-format pins, wasn't found, and another version would "
         "lay code out differently. A commit with the pre-commit hook installs "
         "it into the repo's .git/clang-format-" +
         version + "; or install it (pip install clang-format==" + version +
         "), or name one with --clang-format or SFS_CLANG_FORMAT.";
}

FormatResult formatSource(const FormatRequest& request, TSParser* parser)
{
  FormatResult result;
  result.text = std::string(request.text);
  const HouseStyle style = houseStyleFor(request.path);

  for (const std::string& problem : style.problems)
    result.notes.push_back(".sfs-format: " + problem);

  if (isExcluded(style, request.path))
  {
    result.excluded = true;
    return result;
  }

  const bool ranged = request.firstLine > 0;

  const std::string clangFormat = findClangFormat(
      request.clangFormat, style.clangFormatVersion, style.root);
  result.noClangFormat = clangFormat.empty();

  if (result.noClangFormat && !style.clangFormatVersion.empty())
  {
    // The house passes alone would lay the file out unlike the pinned
    // clang-format, so it's left as it is.
    result.pinnedClangFormat = style.clangFormatVersion;
    result.notes.push_back(missingPinnedClangFormat(style.clangFormatVersion));
    return result;
  }

  const auto runClangFormat = [&](const std::string& input, std::string& output)
  {
    std::vector<std::string> args;

    if (ranged)
      args.push_back(
          "--lines=" + std::to_string(request.firstLine) + ":" +
          std::to_string(std::max(request.firstLine, request.lastLine)));

    const ProcessResult run =
        callClangFormat(clangFormat, request.path, std::move(args), input);

    if (succeeded(run))
    {
      output = run.output;
      return true;
    }

    result.clangFormatFailed = true;

    if (!run.started)
      result.notes.push_back("clang-format (" + clangFormat +
                             ") couldn't be started");
    else if (run.timedOut)
      result.notes.push_back("clang-format took too long and was stopped");
    else
      result.notes.push_back("clang-format failed: " + firstLine(run.errors));

    return false;
  };

  if (!result.noClangFormat)
    runClangFormat(result.text, result.text);

  if (!style.on)
    return result;

  // The passes work on whole lines: a last line without a break gets one
  // while they run.
  std::string house = result.text;
  const bool addedBreak = !house.empty() && house.back() != '\n';

  if (addedBreak)
    house += '\n';

  TreePtr tree = parse(parser, house);

  if (!tree)
    return result;

  bool reordered = false;

  if (ranged)
  {
    // clang-format may have changed the range's line count.
    const int64_t last = lastRangeRow(request, house);
    // A blank line below the range's last line is the range's too.
    house = addControlBlankLines(
        house,
        tree.get(),
        request.firstLine - 1,
        static_cast<uint32_t>(std::max<int64_t>(last + 1, request.firstLine)));
  }
  else
  {
    std::string ordered;

    if (isHeader(request.path))
      ordered =
          orderClassBodies(house, tree.get(), style.sortFields, result.notes);
    else if (isSource(request.path))
      ordered = orderDefinitions(
          house,
          tree.get(),
          request.path,
          parser,
          request.read ? *request.read
                       : FileReader([](const std::filesystem::path& path)
                                    { return codegen::readFile(path); }),
          result.notes);

    if (!ordered.empty() && ordered != house)
    {
      house = std::move(ordered);
      tree = parse(parser, house);
      reordered = true;

      if (!tree)
        return result;
    }

    house = addControlBlankLines(house, tree.get());
  }

  if (addedBreak && !house.empty() && house.back() == '\n')
    house.pop_back();

  const bool changed = house != result.text;

  if (changed && !sameLines(result.text, house))
  {
    result.refused = true;
    result.notes.push_back(
        "the house passes would have lost or added a line, so only "
        "clang-format's changes were kept (a bug in sfs-lsp: please report "
        "it with the file)");
  }
  else if (changed)
  {
    result.text = std::move(house);

    // Moved lines may need their trailing comments aligned again.
    if (reordered && !result.noClangFormat && !result.clangFormatFailed)
      runClangFormat(result.text, result.text);
  }

  // Last, since it starts from clang-format's layout and clang-format would
  // undo it.
  if (style.breakTernaries && !result.noClangFormat &&
      !result.clangFormatFailed)
    result.text = withTernariesBroken(
        result.text, request, clangFormat, parser, ranged, result.notes);

  return result;
}

bool sameLines(std::string_view before, std::string_view after)
{
  return countedLines(before) == countedLines(after);
}

std::vector<LineEdit> lineEdits(std::string_view before, std::string_view after)
{
  const std::vector<std::string_view> a = splitLines(before);
  const std::vector<std::string_view> b = splitLines(after);
  std::vector<uint32_t> offsets;
  offsets.reserve(a.size() + 1);
  {
    uint32_t at = 0;

    for (const std::string_view line : a)
    {
      offsets.push_back(at);
      at += static_cast<uint32_t>(line.size());
    }

    offsets.push_back(at);
  }

  std::size_t prefix = 0;

  while (prefix < a.size() && prefix < b.size() && a[prefix] == b[prefix])
    ++prefix;

  std::size_t suffix = 0;

  while (suffix < a.size() - prefix && suffix < b.size() - prefix &&
         a[a.size() - 1 - suffix] == b[b.size() - 1 - suffix])
    ++suffix;

  const int n = static_cast<int>(a.size() - prefix - suffix);
  const int m = static_cast<int>(b.size() - prefix - suffix);

  if (n == 0 && m == 0)
    return {};

  const auto lineA = [&](int i)
  { return a[prefix + static_cast<std::size_t>(i)]; };
  const auto lineB = [&](int j)
  { return b[prefix + static_cast<std::size_t>(j)]; };
  const auto joined = [&](int from, int to)
  {
    std::string text;

    for (int j = from; j < to; ++j)
      text += lineB(j);

    return text;
  };

  // Myers' greedy diff, keeping each step's furthest reaches to walk back.
  constexpr int MOST_EDITS = 1000;
  const int most = std::min(n + m, MOST_EDITS);
  const int offset = most + 1;
  std::vector<int> reach(static_cast<std::size_t>(2 * most + 3), 0);
  std::vector<std::vector<int>> trace;
  int found = -1;

  for (int d = 0; d <= most && found < 0; ++d)
  {
    trace.push_back(reach);

    for (int k = -d; k <= d; k += 2)
    {
      int x =
          (k == -d || (k != d && reach[offset + k - 1] < reach[offset + k + 1]))
              ? reach[offset + k + 1]
              : reach[offset + k - 1] + 1;
      int y = x - k;

      while (x < n && y < m && lineA(x) == lineB(y))
      {
        ++x;
        ++y;
      }

      reach[offset + k] = x;

      if (x >= n && y >= m)
      {
        found = d;
        break;
      }
    }
  }

  if (found < 0)
    return {LineEdit{offsets[prefix], offsets[prefix + n], joined(0, m)}};

  // The lines kept, walking back from the end.
  std::vector<std::pair<int, int>> kept;
  int x = n;
  int y = m;

  for (int d = found; d > 0; --d)
  {
    const std::vector<int>& previous = trace[static_cast<std::size_t>(d)];
    const int k = x - y;
    const int fromK = (k == -d || (k != d && previous[offset + k - 1] <
                                                 previous[offset + k + 1]))
                          ? k + 1
                          : k - 1;
    const int fromX = previous[offset + fromK];
    const int fromY = fromX - fromK;

    while (x > fromX && y > fromY)
      kept.emplace_back(--x, --y);

    x = fromX;
    y = fromY;
  }

  while (x > 0 && y > 0)
    kept.emplace_back(--x, --y);

  std::reverse(kept.begin(), kept.end());

  std::vector<LineEdit> edits;
  int i = 0;
  int j = 0;
  const auto hunk = [&](int toI, int toJ)
  {
    if (toI > i || toJ > j)
      edits.push_back({offsets[prefix + static_cast<std::size_t>(i)],
                       offsets[prefix + static_cast<std::size_t>(toI)],
                       joined(j, toJ)});
  };

  for (const auto& [keptI, keptJ] : kept)
  {
    hunk(keptI, keptJ);
    i = keptI + 1;
    j = keptJ + 1;
  }

  hunk(n, m);
  return edits;
}

} // namespace sfs::lsp
