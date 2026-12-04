#include "analysis.h"

#include "document.h"
#include "houseLints.h"
#include "lintConfig.h"
#include "lints.h"
#include "projectIndex.h"
#include "sfs/codegen/generator.h"
#include "sfs/codegen/model.h"
#include "sfs/codegen/parser.h"
#include "sfs/codegen/rules.h"
#include "sfs/codegen/suppressions.h"
#include "sfs/codegen/valueTypes.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string_view>
#include <tuple>
#include <utility>

namespace sfs::lsp
{

bool isCodegenHeader(const Document& document, const ProjectIndex& index)
{
  if (!isHeader(document.path))
    return false;

  if (index.isScriptHeader(document.path))
    return true;

  if (!document.tree)
    return false;

  constexpr std::string_view MARKER = "[[sfs::";
  const TSNode root = ts_tree_root_node(document.tree.get());

  for (std::size_t at = document.text.find(MARKER); at != std::string::npos;
       at = document.text.find(MARKER, at + MARKER.size()))
  {
    const auto byte = static_cast<uint32_t>(at);
    const TSNode node = ts_node_descendant_for_byte_range(root, byte, byte + 2);
    const char* type = ts_node_type(node);

    if (std::strcmp(type, "comment") != 0 &&
        std::strstr(type, "string") == nullptr)
      return true;
  }

  return false;
}

namespace
{

// Looks up the types of a codegen header's pending fields among the
// project's declarations and its own as typed, as the build does, adding
// what's wrong to its diagnostics.
void resolveTypes(codegen::ParseResult& result,
                  const std::filesystem::path& path,
                  const ProjectIndex& index)
{
  codegen::TypeTable table;
  index.addTypes(table, path);
  table.add(result.declarations);

  if (result.type)
    codegen::resolveFields(*result.type, table, result.diagnostics);

  for (codegen::TypeModel& type : result.components)
    codegen::resolveFields(type, table, result.diagnostics);

  for (codegen::TypeModel& type : result.valueStructs)
    codegen::resolveFields(type, table, result.diagnostics);

  // Its own structs' cycles and depth; the build sees those across headers.
  codegen::checkValueStructs(result.valueStructs, result.diagnostics);
}

} // namespace

void analyse(Document& document,
             TSParser* parser,
             Linter& linter,
             const ProjectIndex& index,
             const codegen::RuleSet& disabled,
             codegen::ParseResult* parsed,
             const FileReader* read)
{
  document.dirty = false;
  document.diagnostics.clear();
  document.suppressions = {};

  if (document.text.size() > kMaxAnalysedSize)
    return;

  reparse(document, parser);

  document.role = isCodegenHeader(document, index) ? FileRole::CodegenHeader
                  : isHeader(document.path)        ? FileRole::Header
                                                   : FileRole::Source;
  codegen::ParseResult result;

  if (document.role == FileRole::CodegenHeader)
  {
    result =
        codegen::parseHeader(document.text, document.path, document.tree.get());
    resolveTypes(result, document.path, index);

    // The build checks the event declarations across a target's headers;
    // the header's own are checked here as it's typed.
    if (!result.events.empty())
      codegen::generateEventTraits(
          result.events, result.plainTypes, result.diagnostics);

    document.diagnostics = std::move(result.diagnostics);
    document.suppressions = std::move(result.suppressions);
  }
  else
  {
    document.suppressions = codegen::findSuppressions(document.tree.get(),
                                                      document.text,
                                                      document.path,
                                                      document.diagnostics);

    // A source's event types, for the response types it declares.
    if (document.text.find("sfs::event_") != std::string::npos)
      result.events = codegen::parseHeader(
                          document.text, document.path, document.tree.get())
                          .events;
  }

  linter.run(document.text,
             document.tree.get(),
             document.path,
             index,
             document.diagnostics,
             read,
             &result.events);
  const LintConfig config = lintConfigFor(document.path);

  if (config.house)
    runHouseLints(document.text,
                  document.tree.get(),
                  document.path,
                  document.diagnostics);

  if (parsed && document.role == FileRole::CodegenHeader)
    *parsed = std::move(result);

  codegen::applySuppressions(document.suppressions, document.diagnostics);
  const codegen::RuleSet off = disabled | config.disabled;

  if (off.any())
    std::erase_if(document.diagnostics,
                  [&](const codegen::Diagnostic& diagnostic)
                  {
                    return codegen::canIgnore(diagnostic.rule) &&
                           off.test(static_cast<std::size_t>(diagnostic.rule));
                  });

  std::stable_sort(
      document.diagnostics.begin(),
      document.diagnostics.end(),
      [](const codegen::Diagnostic& a, const codegen::Diagnostic& b)
      {
        return std::tie(a.range.startRow, a.range.startColumn) <
               std::tie(b.range.startRow, b.range.startColumn);
      });
}

} // namespace sfs::lsp
