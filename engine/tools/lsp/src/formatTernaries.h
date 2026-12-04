#pragma once

#include <tree_sitter/api.h>

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The formatter's ternary pass (docs/editor/sfs-lsp, "Formatting").
namespace sfs::lsp
{

/** What the ternary pass asks of clang-format. */
struct TernaryFormatting
{
  /**
   * Reads the file's `ColumnLimit` and `IndentWidth`; false when they can't be
   * read or the file isn't formatted at all. Called only when there is a
   * ternary to lay out.
   */
  std::function<bool(uint32_t& columnLimit, uint32_t& indentWidth)> settings;
  /**
   * Formats a text as the file, with its `ColumnLimit` set to `columnLimit`;
   * false when clang-format fails.
   */
  std::function<
      bool(const std::string& text, uint32_t columnLimit, std::string& out)>
      format;
};

/**
 * Lays out each ternary that clang-format spread over several lines, and that
 * is the whole value of an assignment, an initialisation or a `return`, as
 * the statement and its condition on one line, then `? whenTrue` and
 * `: whenFalse` each on a line of its own, two spaces in from the statement.
 * A branch too long for its line keeps clang-format's wrapping of it. Left to
 * clang-format: a ternary in a call's arguments or inside a larger
 * expression, one nested in another or holding one, one with a comment or a
 * lambda in its statement, and one whose statement and condition don't fit on
 * one line. Only whitespace between tokens changes: a result that differs in
 * anything else is dropped.
 *
 * @param text the clang-formatted file, ending in a line break
 * @param tree its syntax tree
 * @param formatting how to reach clang-format
 * @param notes gains why the pass couldn't run, when it couldn't
 * @param firstRow the first row a statement laid out may start on (0-based)
 * @param lastRow the last row it may start on
 * @return the new text (equal to `text` when nothing changed)
 */
std::string breakTernaries(std::string_view text,
                           const TSTree* tree,
                           const TernaryFormatting& formatting,
                           std::vector<std::string>& notes,
                           uint32_t firstRow = 0,
                           uint32_t lastRow = UINT32_MAX);

} // namespace sfs::lsp
