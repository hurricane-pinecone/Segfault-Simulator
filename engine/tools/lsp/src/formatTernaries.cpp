#include "formatTernaries.h"

#include "formatLines.h"
#include "lintSupport.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs::lsp
{

namespace
{

using format::field;
using format::firstRow;
using format::isType;
using format::lastRow;
using format::LineIndex;
using format::nodeText;
using format::parsesBadly;

// The column limit clang-format gets when it's asked to put each statement on
// one line, so the pass can read the spacing it gives every token.
constexpr uint32_t JOINED_COLUMN_LIMIT = 10000;

// The least room a branch is wrapped into; with less it's left as it was.
constexpr uint32_t NARROWEST_BRANCH = 8;

// A ternary to lay out, and the statement it's the whole value of.
struct Ternary
{
  TSNode statement;
  TSNode condition;
  TSNode whenTrue;
  TSNode whenFalse;
};

// What laying out one ternary needs.
struct Layout
{
  std::string_view text;
  const LineIndex& lines;
  const TernaryFormatting& formatting;
  std::string_view lineBreak;
  uint32_t columnLimit = 0;
  uint32_t indentWidth = 0;
};

// Reads clang-format's spacing of tokens from its formatting of the same text
// with every statement on one line: the text's non-space characters and the
// wide text's are the same, in order, so each is found in the other by its
// rank among them.
class Joiner
{
public:
  Joiner(std::string_view text, std::string_view wide) : m_wide(wide)
  {
    const auto collect = [](std::string_view from, std::vector<uint32_t>& at)
    {
      for (uint32_t i = 0; i < from.size(); ++i)
        if (!lint::isSpace(from[i]))
          at.push_back(i);
    };
    collect(text, m_textAt);
    collect(wide, m_wideAt);
    m_valid = m_textAt.size() == m_wideAt.size();

    for (std::size_t i = 0; m_valid && i < m_textAt.size(); ++i)
      m_valid = text[m_textAt[i]] == wide[m_wideAt[i]];
  }

  // The bytes [from, to) of the text, each end a non-space character, as
  // clang-format spaces them on one line; none when it keeps a break in them.
  std::optional<std::string_view> joined(uint32_t from, uint32_t to) const
  {
    if (from >= to)
      return std::string_view();

    return wideBetween(m_wideAt[rank(from)], m_wideAt[rank(to - 1)] + 1);
  }

  // What follows byte `after - 1` up to byte `to`, as joined() gives it: the
  // space clang-format puts after a token, and the tokens up to `to`.
  std::optional<std::string_view> following(uint32_t after, uint32_t to) const
  {
    if (after >= to)
      return std::string_view();

    return wideBetween(
        m_wideAt[rank(after - 1)] + 1, m_wideAt[rank(to - 1)] + 1);
  }

  bool valid() const { return m_valid; }

private:
  // The index of the non-space character at byte `at` of the text.
  std::size_t rank(uint32_t at) const
  {
    return static_cast<std::size_t>(
        std::lower_bound(m_textAt.begin(), m_textAt.end(), at) -
        m_textAt.begin());
  }

  std::optional<std::string_view> wideBetween(uint32_t from, uint32_t to) const
  {
    const std::string_view part = m_wide.substr(from, to - from);

    if (part.find('\n') != std::string_view::npos)
      return std::nullopt;

    return part;
  }

  std::vector<uint32_t> m_textAt; // each non-space character's byte
  std::vector<uint32_t> m_wideAt; // the same in the wide text
  std::string_view m_wide;
  bool m_valid = false;
};

// The width of a text in columns: one per UTF-8 code point.
uint32_t columns(std::string_view text)
{
  uint32_t count = 0;

  for (const char c : text)
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80)
      ++count;

  return count;
}

// How many declarators a declaration has (`int a = 1, b = 2;` has two).
uint32_t declaratorCount(TSNode declaration)
{
  uint32_t count = 0;
  const uint32_t children = ts_node_child_count(declaration);

  for (uint32_t i = 0; i < children; ++i)
    if (const char* name = ts_node_field_name_for_child(declaration, i);
        name && std::string_view(name) == "declarator")
      ++count;

  return count;
}

// The statement a ternary is the whole value of: an assignment's, a single
// declarator's or a member's initial value, or what a `return` returns. Null
// when it's none of those.
TSNode statementOf(TSNode ternary)
{
  const TSNode parent = ts_node_parent(ternary);
  const TSNode grandparent = ts_node_parent(parent);

  if (isType(parent, "return_statement") ||
      isType(parent, "co_return_statement"))
    return parent;

  if (isType(parent, "field_declaration") &&
      lint::same(field(parent, "default_value"), ternary) &&
      declaratorCount(parent) == 1)
    return parent;

  if (isType(parent, "assignment_expression") &&
      lint::same(field(parent, "right"), ternary) &&
      isType(grandparent, "expression_statement"))
    return grandparent;

  if (isType(parent, "init_declarator") &&
      lint::same(field(parent, "value"), ternary) &&
      isType(grandparent, "declaration") && declaratorCount(grandparent) == 1)
    return grandparent;

  return {};
}

// Whether a statement holds what the pass leaves to clang-format: another
// ternary, a comment, a lambda or other block, a preprocessor line, a raw
// string, or a token over several lines.
bool leftAlone(TSNode statement, TSNode ternary)
{
  if (parsesBadly(statement, true))
    return true;

  bool found = false;
  lint::walkTree(
      statement,
      [&](TSNode node)
      {
        const std::string_view type = ts_node_type(node);

        if ((type == "conditional_expression" && !lint::same(node, ternary)) ||
            type == "comment" || type == "lambda_expression" ||
            type == "compound_statement" || type == "raw_string_literal" ||
            type.starts_with("preproc_") ||
            (ts_node_child_count(node) == 0 &&
             ts_node_start_point(node).row != ts_node_end_point(node).row))
        {
          found = true;
          return lint::Next::Stop;
        }

        return lint::Next::Descend;
      });
  return found;
}

// The ternaries to lay out: those whose statements start their lines in the
// rows given, run over several lines and end their last.
std::vector<Ternary> ternariesIn(const TSTree* tree,
                                 const LineIndex& lines,
                                 uint32_t first,
                                 uint32_t last)
{
  std::vector<Ternary> found;
  lint::walkTree(
      ts_tree_root_node(tree),
      [&](TSNode node)
      {
        if (!isType(node, "conditional_expression"))
          return lint::Next::Descend;

        const TSNode statement = statementOf(node);
        const TSNode whenTrue = field(node, "consequence");

        if (ts_node_is_null(statement) || ts_node_is_null(whenTrue))
          return lint::Next::Descend;

        const uint32_t top = firstRow(statement);
        const uint32_t bottom = lastRow(statement);
        const uint32_t endColumn = ts_node_end_point(statement).column;

        if (top == bottom || top < first || top > last ||
            !lines.startsAt(top, ts_node_start_point(statement).column) ||
            !lint::trimmed(lines.line(bottom).substr(endColumn)).empty() ||
            leftAlone(statement, node))
          return lint::Next::Descend;

        found.push_back({statement,
                         field(node, "condition"),
                         whenTrue,
                         field(node, "alternative")});
        return lint::Next::Descend;
      });
  return found;
}

// A branch wrapped by clang-format as it would be at `column`: its lines, the
// first without indent and the rest indented for their place. Empty when it
// can't be.
std::vector<std::string>
wrapped(std::string_view branch, uint32_t column, const Layout& layout)
{
  if (column + NARROWEST_BRANCH > layout.columnLimit)
    return {};

  // A call's argument, in a function: an expression in the same place as the
  // branch, its operands aligned and its continuations indented as clang-format
  // does them, with the room it has there.
  const std::string snippet =
      "void f()\n{\nf(" + std::string(branch) + ");\n}\n";
  std::string formatted;

  if (!layout.formatting.format(
          snippet,
          layout.columnLimit - column + layout.indentWidth + 2,
          formatted))
    return {};

  const std::size_t open = formatted.find('{');
  const std::size_t call =
      open == std::string::npos ? open : formatted.find("f(", open);
  const std::size_t close = formatted.rfind(");");

  if (call == std::string::npos || close == std::string::npos ||
      close < call + 2)
    return {};

  const std::string_view body =
      std::string_view(formatted).substr(call + 2, close - call - 2);

  if (!lint::sameSpelling(body, branch))
    return {};

  const std::size_t lineStart = formatted.rfind('\n', call);
  const std::size_t from = lineStart == std::string::npos ? 0 : lineStart + 1;
  const uint32_t bodyColumn =
      columns(std::string_view(formatted).substr(from, call + 2 - from));
  std::vector<std::string> out;

  for (std::size_t at = 0; at <= body.size();)
  {
    std::size_t end = body.find('\n', at);
    end = end == std::string_view::npos ? body.size() : end;
    std::string_view line = body.substr(at, end - at);
    at = end + 1;

    while (!line.empty() && lint::isSpace(line.back()))
      line.remove_suffix(1);

    if (out.empty())
    {
      if (line.empty())
        return {};

      out.emplace_back(line);
      continue;
    }

    const std::string_view content = lint::trimmed(line);

    if (content.empty())
      continue;

    const uint32_t indent =
        columns(line.substr(0, line.size() - content.size()));
    const uint32_t shifted =
        column + (indent > bodyColumn ? indent - bodyColumn : 0);
    out.push_back(std::string(shifted, ' ') + std::string(content));
  }

  return out;
}

// Appends a branch's lines: `marker` and the branch, then `after` (what ends
// the statement). False when it can't be laid out.
bool addBranch(TSNode branch,
               std::string_view marker,
               std::string_view after,
               std::string_view inner,
               const Joiner& joiner,
               const Layout& layout,
               std::string& out)
{
  const uint32_t column = columns(inner) + columns(marker);
  const std::optional<std::string_view> joined =
      joiner.joined(ts_node_start_byte(branch), ts_node_end_byte(branch));

  std::vector<std::string> lines;

  if (joined &&
      column + columns(*joined) + columns(after) <= layout.columnLimit)
    lines.emplace_back(*joined);
  else
    lines = wrapped(nodeText(branch, layout.text), column, layout);

  // A branch that can't be wrapped, a long name or string, overruns.
  if (lines.empty() && joined)
    lines.emplace_back(*joined);

  if (lines.empty())
    return false;

  lines.back() += after;

  for (std::size_t i = 0; i < lines.size(); ++i)
  {
    if (i == 0)
    {
      out += inner;
      out += marker;
    }

    out += lines[i];
    out += layout.lineBreak;
  }

  return true;
}

// A ternary's statement laid out, as whole lines; none when it can't be.
std::optional<std::string>
layOut(const Ternary& ternary, const Joiner& joiner, const Layout& layout)
{
  const std::string_view indent =
      layout.lines.indent(firstRow(ternary.statement));
  const std::optional<std::string_view> head =
      joiner.joined(ts_node_start_byte(ternary.statement),
                    ts_node_end_byte(ternary.condition));

  if (!head || columns(indent) + columns(*head) > layout.columnLimit)
    return std::nullopt;

  const std::optional<std::string_view> after = joiner.following(
      ts_node_end_byte(ternary.whenFalse), ts_node_end_byte(ternary.statement));

  if (!after)
    return std::nullopt;

  const std::string inner = std::string(indent) + "  ";
  std::string out = std::string(indent) + std::string(*head);
  out += layout.lineBreak;

  if (!addBranch(ternary.whenTrue, "? ", "", inner, joiner, layout, out) ||
      !addBranch(ternary.whenFalse, ": ", *after, inner, joiner, layout, out))
    return std::nullopt;

  return out;
}

} // namespace

std::string breakTernaries(std::string_view text,
                           const TSTree* tree,
                           const TernaryFormatting& formatting,
                           std::vector<std::string>& notes,
                           uint32_t firstRow,
                           uint32_t lastRow)
{
  const LineIndex lines(text);
  const std::vector<Ternary> ternaries =
      ternariesIn(tree, lines, firstRow, lastRow);

  if (ternaries.empty())
    return std::string(text);

  Layout layout{text, lines, formatting, format::lineBreakOf(text)};

  if (!formatting.settings(layout.columnLimit, layout.indentWidth))
  {
    notes.push_back("ternaries kept clang-format's layout: its ColumnLimit "
                    "couldn't be read");
    return std::string(text);
  }

  // No column limit: nothing is too long, so every ternary fits.
  if (layout.columnLimit == 0)
    return std::string(text);

  std::string wide;

  if (!formatting.format(std::string(text), JOINED_COLUMN_LIMIT, wide))
  {
    notes.push_back("ternaries kept clang-format's layout: clang-format "
                    "couldn't join their lines");
    return std::string(text);
  }

  const Joiner joiner(text, wide);

  if (!joiner.valid())
  {
    notes.push_back("ternaries kept clang-format's layout: joining their "
                    "lines changed more than whitespace");
    return std::string(text);
  }

  format::Rewrite rewrite(lines);

  for (const Ternary& ternary : ternaries)
    if (std::optional<std::string> laid = layOut(ternary, joiner, layout))
      rewrite.replace(format::firstRow(ternary.statement),
                      format::lastRow(ternary.statement),
                      std::move(*laid));

  if (!rewrite.changed())
    return std::string(text);

  std::string out;
  out.reserve(text.size());
  rewrite.render(0, lines.count() - 1, out);

  if (!lint::sameSpelling(out, text))
  {
    notes.push_back("the ternary pass would have changed more than "
                    "whitespace, so it was dropped (a bug in sfs-lsp: please "
                    "report it with the file)");
    return std::string(text);
  }

  return out;
}

} // namespace sfs::lsp
