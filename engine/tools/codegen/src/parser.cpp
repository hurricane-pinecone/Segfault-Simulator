#include "sfs/codegen/parser.h"

#include "sfs/codegen/attributes.h"
#include "sfs/codegen/model.h"
#include "sfs/codegen/rules.h"
#include "sfs/codegen/suppressions.h"
#include "sfs/codegen/valueTypes.h"

#include <tree_sitter/api.h>
#include <tree_sitter/tree-sitter-cpp.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs::codegen
{

namespace
{

// Field types the editor can edit, by their (normalised) spelling.
const std::map<std::string, std::string, std::less<>>& fieldKinds()
{
  static const std::map<std::string, std::string, std::less<>> kinds = {
      {"bool", "Bool"},
      {"int", "Int"},
      {"int32_t", "Int"},
      {"std::int32_t", "Int"},
      {"unsigned", "UInt"},
      {"unsigned int", "UInt"},
      {"uint32_t", "UInt"},
      {"std::uint32_t", "UInt"},
      {"float", "Float"},
      {"std::string", "String"},
      {"glm::vec2", "Vec2"},
      {"glm::vec3", "Vec3"},
      {"glm::vec4", "Vec4"},
      {"glm::quat", "Quat"},
      {"MeshHandle", "Mesh"},
      {"sfs::MeshHandle", "Mesh"},
      {"nlohmann::json", "Json"},
      {"sfs::Entity", "Entity"},
      {"std::vector<sfs::Entity>", "EntityList"},
      {"sfs::PrefabRef", "Prefab"},
  };
  return kinds;
}

// Spellings of the kinds that name an sfs type unqualified only inside
// namespace sfs (elsewhere `Entity` may be anything).
const std::map<std::string, std::string, std::less<>>& sfsFieldKinds()
{
  static const std::map<std::string, std::string, std::less<>> kinds = {
      {"Entity", "Entity"},
      {"std::vector<Entity>", "EntityList"},
      {"PrefabRef", "Prefab"},
  };
  return kinds;
}

std::string lowercase(std::string_view text)
{
  std::string out(text);
  std::transform(out.begin(),
                 out.end(),
                 out.begin(),
                 [](unsigned char c)
                 { return static_cast<char>(std::tolower(c)); });
  return out;
}

// Collapse runs of whitespace to one space and drop spaces around "::".
// T, for a (normalised) "sfs::<wrapper><T>" or "<wrapper><T>" (wrapper:
// "AssetRef", "AssetRefList").
std::optional<std::string> assetRefType(std::string_view type,
                                        std::string_view wrapper)
{
  if (type.starts_with("sfs::"))
    type.remove_prefix(5);

  if (!type.starts_with(wrapper))
    return std::nullopt;

  type.remove_prefix(wrapper.size());
  constexpr std::string_view OPEN = "<";

  if (!type.starts_with(OPEN) || !type.ends_with('>'))
    return std::nullopt;

  std::string inner(type.substr(OPEN.size(), type.size() - OPEN.size() - 1));

  while (!inner.empty() && inner.front() == ' ')
    inner.erase(inner.begin());

  while (!inner.empty() && inner.back() == ' ')
    inner.pop_back();

  return inner.empty() ? std::nullopt : std::optional(inner);
}

// The last byte of the string or character literal starting at `at` (its
// closing quote; the text's end when it isn't closed). A raw string
// (R"x(...)x") runs to its delimiter.
std::size_t skipLiteral(std::string_view source, std::size_t at)
{
  const char quote = source[at];

  if (quote == '"' && at > 0 && source[at - 1] == 'R')
  {
    const std::size_t open = source.find('(', at);

    if (open == std::string_view::npos)
      return source.size();

    const std::string close =
        ")" + std::string(source.substr(at + 1, open - at - 1)) + "\"";
    const std::size_t end = source.find(close, open);
    return end == std::string_view::npos ? source.size()
                                         : end + close.size() - 1;
  }

  for (++at; at < source.size() && source[at] != quote; ++at)
    if (source[at] == '\\')
      ++at;

  return at;
}

} // namespace

std::optional<std::pair<std::string, std::string>>
arrayArguments(std::string_view type)
{
  const std::optional<std::string> inner = templateArgument(type, "std::array");

  if (!inner)
    return std::nullopt;

  // The last comma outside any brackets: the item type may hold commas of its
  // own (a template's arguments).
  int depth = 0;
  std::size_t comma = std::string::npos;

  for (std::size_t i = 0; i < inner->size(); ++i)
  {
    const char c = (*inner)[i];

    if (c == '<' || c == '(' || c == '[' || c == '{')
      ++depth;
    else if (c == '>' || c == ')' || c == ']' || c == '}')
      --depth;
    else if (c == ',' && depth == 0)
      comma = i;
  }

  if (comma == std::string::npos)
    return std::nullopt;

  std::string item = normaliseType(std::string_view(*inner).substr(0, comma));
  std::string length =
      normaliseType(std::string_view(*inner).substr(comma + 1));

  if (item.empty() || length.empty())
    return std::nullopt;

  return std::pair(std::move(item), std::move(length));
}

std::optional<std::string> templateArgument(std::string_view type,
                                            std::string_view name)
{
  if (!type.starts_with(name) || type.size() < name.size() + 2 ||
      type[name.size()] != '<' || !type.ends_with('>'))
    return std::nullopt;

  const std::string inner = normaliseType(
      type.substr(name.size() + 1, type.size() - name.size() - 2));
  return inner.empty() ? std::nullopt : std::optional(inner);
}

std::string normaliseType(std::string_view text)
{
  std::string out;
  bool pendingSpace = false;

  for (const char c : text)
  {
    if (std::isspace(static_cast<unsigned char>(c)))
    {
      pendingSpace = !out.empty();
      continue;
    }

    if (pendingSpace && c != ':' && (out.empty() || out.back() != ':'))
      out += ' ';

    pendingSpace = false;
    out += c;
  }

  return out;
}

void readUsingName(TSNode node,
                   std::string_view source,
                   const std::filesystem::path& file,
                   std::vector<std::string> scopes,
                   std::vector<UsingName>& out)
{
  const std::string_view kind =
      ts_node_is_null(node) ? std::string_view{} : ts_node_type(node);
  UsingName found{
      file, {}, {}, false, std::move(scopes), ts_node_start_byte(node)};

  if (kind == "alias_declaration" || kind == "type_definition")
  {
    found.name = nodeText(
        source,
        childField(node, kind == "alias_declaration" ? "name" : "declarator"));
    found.target = normaliseType(nodeText(source, childField(node, "type")));
  }
  else if (kind == "namespace_alias_definition")
  {
    const uint32_t count = ts_node_named_child_count(node);

    if (count < 2)
      return;

    found.name = nodeText(source, childField(node, "name"));
    found.target =
        normaliseType(nodeText(source, ts_node_named_child(node, count - 1)));
    found.isNamespace = true;
  }
  else if (kind == "using_declaration")
  {
    if (ts_node_named_child_count(node) != 1)
      return;

    found.target =
        normaliseType(nodeText(source, ts_node_named_child(node, 0)));
    found.isNamespace =
        normaliseType(nodeText(source, node)).starts_with("using namespace");

    if (!found.isNamespace)
    {
      const std::size_t colons = found.target.rfind("::");
      found.name = colons == std::string::npos
                       ? found.target
                       : found.target.substr(colons + 2);
    }
  }
  else
    return;

  if (found.target.empty() || (found.name.empty() && !found.isNamespace))
    return;

  // In a block (a function body), it's seen only to the block's end.
  for (TSNode at = ts_node_parent(node); !ts_node_is_null(at);
       at = ts_node_parent(at))
    if (std::string_view(ts_node_type(at)) == "compound_statement")
    {
      found.end = ts_node_end_byte(at);
      break;
    }

  out.push_back(std::move(found));
}

namespace
{

// How deep a walk of the tree has gone. Declarations never nest deeply; only
// generated or hostile code (an expression of thousands of terms) does, and
// following it down would overflow the stack. Below the limit the walk stops,
// which loses nothing codegen reads.
class NestingLimit
{
public:
  static constexpr int MAX_DEPTH = 256;

  // Goes a level down: false at the limit (logged once per file).
  bool enter(const std::filesystem::path& path)
  {
    if (m_depth >= MAX_DEPTH)
    {
      if (!m_logged)
        std::fprintf(stderr,
                     "sfs-codegen: %s: code nested over %d levels deep is "
                     "skipped\n",
                     path.string().c_str(),
                     MAX_DEPTH);

      m_logged = true;
      return false;
    }

    ++m_depth;
    return true;
  }

  void leave() { --m_depth; }

private:
  int m_depth = 0;
  bool m_logged = false;
};

// An attribute's arguments, read by its shape: MinMax both, BoolField the
// field ("!" first when negated), String the unescaped text.
struct AttributeValue
{
  std::string first;
  std::string second;
  // Roles: a request's response types, as written; empty when not named.
  std::string success;
  std::string progress;
  std::string failure;
  // Options: each option's name and value (empty for a flag), as written.
  std::vector<std::pair<std::string, std::string>> options;
};

// A field's [[sfs::...]] attribute, read but waiting for the field's kind.
struct FieldAttribute
{
  const AttributeInfo* info;
  TSNode node;
  AttributeValue value;
};

// Walks one header's syntax tree.
class HeaderParser
{
public:
  HeaderParser(std::string_view source, const std::filesystem::path& path)
      : m_source(source), m_path(path),
        m_target(lowercase(path.stem().string()))
  {
  }

  ParseResult run(const TSTree* tree)
  {
    visit(ts_tree_root_node(tree));

    if (!m_result.type && !m_events && !m_values && !m_marked &&
        m_result.components.empty())
      reportNothingRegistered();

    m_result.suppressions =
        findSuppressions(tree, m_source, m_path, m_result.diagnostics);
    applySuppressions(m_result.suppressions, m_result.diagnostics);
    return std::move(m_result);
  }

private:
  std::string text(TSNode node) const
  {
    return std::string(nodeText(m_source, node));
  }

  static std::string type(TSNode node) { return ts_node_type(node); }

  static TSNode field(TSNode node, const char* name)
  {
    return childField(node, name);
  }

  // A diagnostic of `rule` about `node`; its severity is the rule's.
  void report(RuleId rule,
              TSNode node,
              std::string message,
              std::string fixTitle = {},
              std::vector<TextEdit> fix = {})
  {
    m_result.diagnostics.push_back({rule,
                                    m_path,
                                    rangeOf(node),
                                    std::move(message),
                                    std::move(fixTitle),
                                    std::move(fix)});
  }

  // A diagnostic of `rule` about a range of the header.
  void report(RuleId rule, const SourceRange& range, std::string message)
  {
    m_result.diagnostics.push_back({rule, m_path, range, std::move(message)});
  }

  // Depth-first over declarations, tracking the enclosing namespaces.
  void visit(TSNode node)
  {
    const std::string kind = type(node);

    if (kind == "namespace_definition")
    {
      const TSNode name = field(node, "name");
      const std::size_t depth = m_namespaces.size();

      if (!ts_node_is_null(name))
        m_namespaces.push_back(text(name)); // "a" or nested "a::b"

      m_scopes.push_back(ts_node_is_null(name) ? std::string() : text(name));
      const bool inlined = isInlineNamespace(node);
      m_inlineDepth += inlined ? 1 : 0;
      visitChildren(node);
      m_inlineDepth -= inlined ? 1 : 0;
      m_namespaces.resize(depth);
      m_scopes.pop_back();
      return;
    }

    if (kind == "enum_specifier")
    {
      parseEnum(node);
      return;
    }

    if (kind == "union_specifier")
    {
      if (typeMarks(node).events != 0)
        report(RuleId::EventDeclaration,
               node,
               "An event attribute goes on a struct, not a union. Make the "
               "event a struct.");

      visitChildren(node);
      return;
    }

    if ((kind == "class_specifier" || kind == "struct_specifier") &&
        !ts_node_is_null(field(node, "body")))
    {
      const TSNode name = field(node, "name");
      const TypeMarks marks = typeMarks(node);
      const bool marked = marks.component || marks.tag || marks.sceneData ||
                          marks.relation.marked;
      m_marked = m_marked || marked;

      if (marks.events != 0)
      {
        // An event is sent and read, never registered: no component, no
        // reflection, and it may be named after its header.
        m_events = true;

        if (marks.component || marks.tag)
          report(RuleId::EventAndComponent,
                 node,
                 "The event " + text(name) +
                     " can't be a component too, since a component is state "
                     "and an event is what one system tells another. Remove " +
                     componentMarker(marks) + " or the event attribute.");

        if (marks.sceneData)
          report(RuleId::SceneDataDeclaration,
                 node,
                 "The event " + text(name) +
                     " can't be [[sfs::scene_data]] too, since scene data is "
                     "state the scene holds and an event is what one system "
                     "tells another. Remove [[sfs::scene_data]] or the event "
                     "attribute.");

        if (marks.relation.marked)
          report(RuleId::RelationshipDeclaration,
                 node,
                 "The event " + text(name) +
                     " can't be a [[sfs::relationship]] too, since a "
                     "relationship is a link one entity keeps to another and "
                     "an event is what one system tells another. Remove "
                     "[[sfs::relationship]] or the event attribute.");

        if (marks.reflect)
          report(RuleId::ValueTypeDeclaration,
                 node,
                 "The event " + text(name) +
                     " can't be [[sfs::reflect]] too, since an event is what "
                     "one system tells another, never data a field holds. "
                     "Remove [[sfs::reflect]] or the event attribute.");

        parseEvent(node, marks);
      }
      else if (marks.reflect)
        parseValueStruct(node, marks);
      else if (unmarkedCandidate(node, name, marks))
      {
        const bool fileType = lowercase(text(name)) == m_target;
        m_unmarked.push_back({node, name, fileType});

        // A class with no engine base named after its file is a helper the
        // header is for, so the header needs no warning.
        if (fileType && kind == "class_specifier")
          m_helper = true;
      }
      else if (m_classDepth == 0 && !ts_node_is_null(name) &&
               lowercase(text(name)) == m_target)
      {
        const bool traits = marks.sceneData || marks.relation.marked;

        if (m_result.type)
          report(RuleId::DuplicateType,
                 node,
                 "More than one type is named " + text(name) +
                     ". Give each type a name of its own.");
        else if (!traits || !misplacedTraitsType(node, name, marks))
          parseType(node, kind == "struct_specifier", marks);
      }
      else if (marks.sceneData || marks.relation.marked)
      {
        if (!misplacedTraitsType(node, name, marks))
          parseType(node, kind == "struct_specifier", marks);
      }
      else if (marked && ts_node_is_null(name))
        report(RuleId::ComponentNotRegistered,
               node,
               "An unnamed type can't be registered as a component. Give it "
               "a name, or remove " +
                   componentMarker(marks) + ".");
      else if (marked && (m_classDepth > 0 || m_localDepth > 0))
        report(RuleId::ComponentNotRegistered,
               node,
               "The component " + text(name) +
                   " is nested or a template, so it isn't registered. Declare "
                   "it as a plain type at namespace scope.");
      else if (marked)
        parseType(node, kind == "struct_specifier", marks);

      if (marks.events == 0 && !ts_node_is_null(name) && m_classDepth == 0 &&
          m_localDepth == 0)
        m_result.plainTypes.push_back(qualified(text(name)));

      if (!marks.reflect)
        declareStruct(node, marks);

      // Nested types are never registered, but a marked one is warned about.
      ++m_classDepth;
      m_classes.push_back(ts_node_is_null(name) ? std::string() : text(name));
      visitChildren(field(node, "body"));
      m_classes.pop_back();
      --m_classDepth;
      return;
    }

    if (kind == "using_declaration" || kind == "alias_declaration" ||
        kind == "type_definition" || kind == "namespace_alias_definition")
      readUsingName(node, m_source, m_path, m_scopes, m_usings);

    if (kind == "alias_declaration" || kind == "type_definition")
      declareAlias(node);

    if (kind == "using_declaration")
    {
      const std::string written = normaliseType(text(node));

      if (written.starts_with("using namespace sfs;"))
        m_usingSfs = true;
      else if (written.starts_with("using sfs::"))
        m_usingSfsNames.push_back(written.substr(11, written.size() - 12));
    }
    // `using X = ...;` and `typedef ... X;` alike.
    else if (kind == "alias_declaration" || kind == "type_definition")
    {
      const TSNode name =
          field(node, kind == "alias_declaration" ? "name" : "declarator");

      if (!ts_node_is_null(name) &&
          holdsEventHandle(normaliseType(text(field(node, "type")))))
        m_handleAliases.push_back(text(name));
    }

    // Types in a template or a function aren't at namespace scope.
    if (kind == "template_declaration" || kind == "function_definition")
    {
      ++m_localDepth;
      visitChildren(node);
      --m_localDepth;
      return;
    }

    visitChildren(node);
  }

  // The type attributes a class specifier carries.
  struct TypeMarks
  {
    bool component = false; // [[sfs::component]]
    bool tag = false;       // [[sfs::tag]]
    // Where [[sfs::component]]'s and [[sfs::tag]]'s names are written, for
    // the fixes that switch one to the other.
    SourceRange componentName;
    SourceRange tagName;
    bool reflect = false;   // [[sfs::reflect]]
    bool sceneData = false; // [[sfs::scene_data]]
    RelationModel relation; // [[sfs::relationship(...)]] and its options
    int events = 0;         // event attributes ([[sfs::event_news]], ...)
    EventKind event = EventKind::News; // the first one's kind
    // [[sfs::event_request(S, progress = P, failure = F)]]'s roles.
    std::string success;
    std::string progress;
    std::string failure;
  };

  // Which of [[sfs::component]], [[sfs::tag]], [[sfs::scene_data]],
  // [[sfs::relationship]] and the event attributes a class specifier carries;
  // warns about any other [[sfs::...]] attribute on it.
  TypeMarks typeMarks(TSNode node)
  {
    TypeMarks marks;
    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode declaration = ts_node_named_child(node, i);

      if (type(declaration) != "attribute_declaration")
        continue;

      const uint32_t attributes = ts_node_named_child_count(declaration);

      for (uint32_t a = 0; a < attributes; ++a)
      {
        const TSNode attribute = ts_node_named_child(declaration, a);
        const AttributeInfo* info = sfsAttribute(attribute);

        if (!info)
          continue;

        if (info->target != AttributeTarget::Type)
        {
          wrongTarget(*info, attribute);
          continue;
        }

        AttributeValue value;

        if (!attributeArguments(*info, attribute, value))
          continue;

        if (info->id == AttributeId::Component)
        {
          marks.component = true;
          marks.componentName = rangeOf(field(attribute, "name"));
          continue;
        }

        if (info->id == AttributeId::Tag)
        {
          marks.tag = true;
          marks.tagName = rangeOf(field(attribute, "name"));
          continue;
        }

        if (info->id == AttributeId::SceneData)
        {
          marks.sceneData = true;
          continue;
        }

        if (info->id == AttributeId::Reflect)
        {
          marks.reflect = true;
          continue;
        }

        if (info->id == AttributeId::Relationship)
        {
          if (marks.relation.marked)
            report(RuleId::RelationshipDeclaration,
                   attribute,
                   "A type takes one [[sfs::relationship]], so this one is a "
                   "second. Write its options in one.");
          else
            readRelation(attribute, value, marks.relation);

          continue;
        }

        EventKind event = EventKind::News;

        if (info->id == AttributeId::EventEntityNews)
          event = EventKind::EntityNews;
        else if (info->id == AttributeId::EventRequest)
          event = EventKind::Request;
        else if (info->id == AttributeId::EventResponse)
          event = EventKind::Response;
        else if (info->id != AttributeId::EventNews)
          continue;

        if (++marks.events == 2)
          report(RuleId::EventDeclaration,
                 attribute,
                 "A type takes one event attribute, so this one is a second. "
                 "Keep the one that says what the event is.");

        if (marks.events == 1)
        {
          marks.event = event;
          marks.success = std::move(value.success);
          marks.progress = std::move(value.progress);
          marks.failure = std::move(value.failure);
        }
      }
    }

    return marks;
  }

  // The table entry of an [[sfs::...]] attribute; null for someone else's
  // attribute, or (with a warning) an unknown one.
  const AttributeInfo* sfsAttribute(TSNode attribute)
  {
    const TSNode prefix = field(attribute, "prefix");

    if (ts_node_is_null(prefix) || text(prefix) != "sfs")
      return nullptr;

    const TSNode nameNode = field(attribute, "name");
    const std::string name = text(nameNode);

    if (const AttributeInfo* info = findAttribute(name))
      return info;

    std::string message = "There is no attribute [[sfs::" + name + "]].";

    if (const AttributeInfo* closest = closestAttribute(name))
    {
      const std::string fixed = "[[sfs::" + std::string(closest->name) + "]]";
      message += " Use " + fixed + " if that's what you meant.";
      report(RuleId::UnknownSfsAttribute,
             attribute,
             std::move(message),
             "Change to " + fixed,
             {{rangeOf(nameNode), std::string(closest->name)}});
    }
    else
      report(RuleId::UnknownSfsAttribute, attribute, std::move(message));

    return nullptr;
  }

  void wrongTarget(const AttributeInfo& info, TSNode attribute)
  {
    if (isEventAttribute(info.id))
    {
      report(RuleId::EventDeclaration,
             attribute,
             "The attribute [[sfs::" + std::string(info.name) +
                 "]] goes on a struct, not a field. Move it to the struct.");
      return;
    }

    const bool onType = info.target == AttributeTarget::Type;
    report(RuleId::AttributeTarget,
           attribute,
           "The attribute [[sfs::" + std::string(info.name) + "]] goes on " +
               (onType ? "a type, not a field" : "a field, not a type") +
               ", so it's ignored here. Move it to " +
               (onType ? "the type." : "a field."));
  }

  // Whether a node names a type: `A`, `ns::A`.
  static bool isTypeName(TSNode node)
  {
    const std::string kind = type(node);
    return kind == "identifier" || kind == "qualified_identifier" ||
           kind == "type_identifier";
  }

  // A request's roles, `(Success, progress = P, failure = F)`, into `value`;
  // false, with an event-declaration error, when they're malformed.
  bool readRoles(const AttributeInfo& info,
                 TSNode attribute,
                 TSNode arguments,
                 AttributeValue& value)
  {
    const std::string form = "Write [[sfs::" + std::string(info.name) +
                             std::string(info.arguments) + "]].";
    const auto fail = [&](TSNode at, std::string message)
    {
      report(RuleId::EventDeclaration, at, message + " " + form);
      return false;
    };
    const uint32_t count =
        ts_node_is_null(arguments) ? 0 : ts_node_named_child_count(arguments);

    if (count == 0)
      return fail(attribute, "A request names its success response first.");

    // A stray comma, colon or missing type leaves the list broken: say so
    // rather than describe the pieces the parser recovered.
    if (ts_node_has_error(arguments))
      return fail(arguments,
                  "A request's arguments are its success response type, then "
                  "roles written role = Type, but " +
                      text(arguments) + " isn't that.");

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode argument = ts_node_named_child(arguments, i);

      if (isTypeName(argument))
      {
        if (i > 0)
          return fail(argument,
                      "A request has one success response, named first; " +
                          text(argument) +
                          " needs a role (progress = or failure =).");

        value.success = normaliseType(text(argument));
        continue;
      }

      const TSNode left = field(argument, "left");
      const TSNode right = field(argument, "right");

      if (type(argument) != "assignment_expression" ||
          type(left) != "identifier" || !isTypeName(right) ||
          text(field(argument, "operator")) != "=")
        return fail(argument,
                    "A request's arguments are its success response type, "
                    "then roles written role = Type, but " +
                        text(argument) + " is neither.");

      const std::string role = text(left);

      if (role == "success")
        return fail(argument,
                    "A request's success response is written bare, first: (" +
                        text(right) + ", ...), not " + text(argument) + ".");

      if (i == 0)
        return fail(argument,
                    "A request names its success response first, before " +
                        text(argument) + ".");

      std::string* slot = nullptr;

      if (role == "progress")
        slot = &value.progress;
      else if (role == "failure")
        slot = &value.failure;

      if (!slot)
      {
        std::string message = "A request has no role " + role +
                              "; its roles are progress and failure.";

        // "fail" is the server's word for the failure role.
        for (const std::string_view known : {"progress", "failure"})
          if (editDistance(role, known) <= 2 ||
              (role.size() >= 4 && known.starts_with(role)))
            message +=
                " Use " + std::string(known) + " if that's what you meant.";

        return fail(left, message);
      }

      if (!slot->empty())
        return fail(argument,
                    "The request names its " + role +
                        " response twice. Name each role once.");

      *slot = normaliseType(text(right));
    }

    return true;
  }

  // A part's `("glob")`, `(Component)` or both, in either order: the name
  // into `value.first`, the component type into `value.second`; false, with
  // an attribute-arguments warning, for anything else.
  bool readPart(const AttributeInfo& info,
                TSNode attribute,
                TSNode arguments,
                AttributeValue& value)
  {
    const uint32_t count =
        ts_node_is_null(arguments) ? 0 : ts_node_named_child_count(arguments);
    bool fits = count >= 1 && count <= 2 && !ts_node_has_error(arguments);

    for (uint32_t i = 0; fits && i < count; ++i)
    {
      const TSNode argument = ts_node_named_child(arguments, i);

      if (type(argument) == "string_literal" && value.first.empty())
      {
        value.first = unquote(text(argument));
        fits = !value.first.empty();
      }
      else if (isTypeName(argument) && value.second.empty())
        value.second = normaliseType(text(argument));
      else
        fits = false;
    }

    if (fits)
      return true;

    report(RuleId::AttributeArguments,
           attribute,
           "The attribute [[sfs::" + std::string(info.name) +
               "]] takes a node name, a component type or both. Write "
               "[[sfs::part(\"blade-*\")]], [[sfs::part(GunComponent)]] or "
               "[[sfs::part(\"blade-*\", GunComponent)]].");
    return false;
  }

  // A string literal's text, without its quotes and escapes; empty for one
  // that isn't a plain "..." literal.
  static std::string unquote(std::string_view literal)
  {
    std::string out;

    if (literal.size() < 2 || literal.front() != '"' || literal.back() != '"')
      return out;

    for (std::size_t i = 1; i + 1 < literal.size(); ++i)
    {
      if (literal[i] == '\\' && i + 2 < literal.size() &&
          (literal[i + 1] == '"' || literal[i + 1] == '\\'))
        ++i;

      out += literal[i];
    }

    return out;
  }

  // `(name, name = value, ...)`, any order, into `value`'s options; false,
  // with a relationship-declaration error, when the list is malformed. Read
  // from the text, as an option's value may be a keyword (`delete`).
  bool readOptions(const AttributeInfo& info,
                   TSNode attribute,
                   AttributeValue& value)
  {
    // The attribute's own text, as a keyword value can break the grammar's
    // argument list.
    const std::string whole = text(attribute);
    const std::size_t open = whole.find('(');
    const std::size_t close = whole.rfind(')');

    if (open == std::string::npos || close == std::string::npos ||
        close <= open)
      return true;

    std::string_view list =
        std::string_view(whole).substr(open + 1, close - open - 1);

    // Empty parentheses: no options.
    if (list.find_first_not_of(" \t\r\n") == std::string_view::npos)
      return true;

    const auto trim = [](std::string_view part)
    {
      while (!part.empty() &&
             std::isspace(static_cast<unsigned char>(part.front())))
        part.remove_prefix(1);

      while (!part.empty() &&
             std::isspace(static_cast<unsigned char>(part.back())))
        part.remove_suffix(1);

      return part;
    };
    const auto isName = [](std::string_view part)
    {
      return !part.empty() &&
             std::all_of(part.begin(),
                         part.end(),
                         [](char c) {
                           return std::isalnum(static_cast<unsigned char>(c)) ||
                                  c == '_';
                         });
    };

    while (true)
    {
      const std::size_t comma = list.find(',');
      const std::string_view option = trim(list.substr(0, comma));
      const std::size_t equals = option.find('=');
      const std::string_view name = trim(option.substr(0, equals));
      const std::string_view setting = equals == std::string_view::npos
                                           ? std::string_view()
                                           : trim(option.substr(equals + 1));

      if (!isName(name) ||
          (equals != std::string_view::npos && !isName(setting)))
      {
        report(RuleId::RelationshipDeclaration,
               attribute,
               "The options of [[sfs::" + std::string(info.name) +
                   "]] are names and name = value pairs, but " +
                   std::string(option.empty() ? "an empty one" : option) +
                   " isn't. Write [[sfs::" + std::string(info.name) +
                   std::string(info.arguments) +
                   "]], with the options you "
                   "need.");
        return false;
      }

      value.options.emplace_back(name, setting);

      if (comma == std::string_view::npos)
        return true;

      list.remove_prefix(comma + 1);
    }
  }

  // A relationship's options, from its attribute's, into `relation`: unknown
  // ones, bad values and repeats are relationship-declaration errors.
  void readRelation(TSNode attribute,
                    const AttributeValue& value,
                    RelationModel& relation)
  {
    relation.marked = true;
    std::vector<std::string_view> seen;
    static constexpr std::string_view NAMES[] = {
        "on_delete_target", "one_to_one", "hidden"};

    for (const auto& [name, setting] : value.options)
    {
      if (std::find(seen.begin(), seen.end(), name) != seen.end())
      {
        report(RuleId::RelationshipDeclaration,
               attribute,
               "The relationship names its option " + name +
                   " twice. Name each option once.");
        continue;
      }

      seen.push_back(name);

      if (name == "on_delete_target")
      {
        if (setting == "remove" || setting == "delete")
          relation.deleteSources = setting == "delete";
        else
          report(RuleId::RelationshipDeclaration,
                 attribute,
                 "on_delete_target is remove (each source loses the "
                 "relationship) or delete (each source is destroyed), not " +
                     (setting.empty() ? std::string("missing") : setting) +
                     ". Write on_delete_target = remove or on_delete_target "
                     "= delete.");

        continue;
      }

      if ((name == "one_to_one" || name == "hidden") && !setting.empty())
      {
        report(RuleId::RelationshipDeclaration,
               attribute,
               "The option " + name + " takes no value. Write " + name +
                   " alone.");
        continue;
      }

      if (name == "one_to_one")
      {
        relation.oneToOne = true;
        continue;
      }

      if (name == "hidden")
      {
        relation.hidden = true;
        continue;
      }

      std::string message = "A relationship has no option " + name +
                            "; its options are on_delete_target, one_to_one "
                            "and hidden.";

      for (const std::string_view known : NAMES)
        if (editDistance(name, known) <= 2)
          message +=
              " Use " + std::string(known) + " if that's what you meant.";

      report(RuleId::RelationshipDeclaration, attribute, message);
    }
  }

  static TSNode argumentList(TSNode attribute)
  {
    const uint32_t count = ts_node_named_child_count(attribute);

    for (uint32_t i = 0; i < count; ++i)
      if (type(ts_node_named_child(attribute, i)) == "argument_list")
        return ts_node_named_child(attribute, i);

    return TSNode{};
  }

  // Reads an attribute's arguments by its table shape into `value`; false,
  // with a warning, when they don't fit it.
  bool attributeArguments(const AttributeInfo& info,
                          TSNode attribute,
                          AttributeValue& value)
  {
    const TSNode arguments = argumentList(attribute);
    const uint32_t count =
        ts_node_is_null(arguments) ? 0 : ts_node_named_child_count(arguments);
    const TSNode argument =
        count == 1 ? ts_node_named_child(arguments, 0) : TSNode{};
    const std::string written = "[[sfs::" + std::string(info.name) + "]]";

    switch (info.args)
    {
    case AttributeArgs::None:
      // Still applied: the arguments are only noise.
      if (!ts_node_is_null(arguments))
        report(RuleId::AttributeArguments,
               attribute,
               "The attribute " + written +
                   " takes no arguments. Remove the parentheses.");

      return true;
    case AttributeArgs::MinMax:
      if (count != 2)
        break;

      value.first = text(ts_node_named_child(arguments, 0));
      value.second = text(ts_node_named_child(arguments, 1));
      return true;
    case AttributeArgs::BoolField:
    {
      // (field), or (!field) to show it while the field is off.
      const bool negated =
          !ts_node_is_null(argument) && type(argument) == "unary_expression" &&
          ts_node_named_child_count(argument) == 1 &&
          text(argument).starts_with("!") &&
          type(ts_node_named_child(argument, 0)) == "identifier";

      if (ts_node_is_null(argument) ||
          (type(argument) != "identifier" && !negated))
      {
        report(
            RuleId::AttributeArguments,
            attribute,
            "The attribute " + written +
                " needs the name of a bool field. Write (field), or (!field) "
                "for while it's off.");
        return false;
      }

      value.first = negated ? "!" + text(ts_node_named_child(argument, 0))
                            : text(argument);
      return true;
    }
    case AttributeArgs::Roles:
      return readRoles(info, attribute, arguments, value);
    case AttributeArgs::Part:
      return readPart(info, attribute, arguments, value);
    case AttributeArgs::Options:
      return readOptions(info, attribute, value);
    case AttributeArgs::String:
    {
      const std::string literal =
          ts_node_is_null(argument) || type(argument) != "string_literal"
              ? std::string()
              : unquote(text(argument));

      if (literal.empty())
      {
        report(RuleId::AttributeArguments,
               attribute,
               "The attribute " + written +
                   " needs one non-empty string. Write " +
                   std::string(info.arguments) + ".");
        return false;
      }

      value.first = literal;
      return true;
    }
    }

    report(RuleId::AttributeArguments,
           attribute,
           "The attribute " + written + " needs two arguments. Write " +
               std::string(info.arguments) + ".");
    return false;
  }

  void visitChildren(TSNode node)
  {
    if (!m_depth.enter(m_path))
      return;

    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
      visit(ts_node_named_child(node, i));

    m_depth.leave();
  }

  // Registers a class specifier: the file's type, or (marked) one of the
  // header's [[sfs::component]], [[sfs::tag]], [[sfs::scene_data]] or
  // [[sfs::relationship]] types.
  void parseType(TSNode node, bool isStruct, const TypeMarks& marks)
  {
    const bool marked = marks.component || marks.tag || marks.sceneData ||
                        marks.relation.marked;
    TypeModel model;
    model.name = text(field(node, "name"));
    model.nameRange = rangeOf(field(node, "name"));
    model.header = m_path;
    model.line = ts_node_start_point(node).row + 1;

    for (const std::string& ns : m_namespaces)
      model.qualifiedName += ns + "::";

    model.qualifiedName += model.name;
    model.scopes = m_scopes;
    model.classKey = isStruct ? "struct" : "class";
    model.kind = classify(node, model);

    const bool fileType = lowercase(model.name) == m_target;

    if (!tagFits(node, model, marks) || !traitsTypeFits(node, model, marks))
      return;

    if (marks.relation.marked)
      model.relation = marks.relation;

    if (marks.sceneData)
      model.kind = TypeKind::SceneData;
    else if (marked && model.kind != TypeKind::Component)
    {
      report(RuleId::ComponentBase,
             node,
             "A component can't derive from another type, but " + model.name +
                 " derives from " + baseOf(node) + ". Give " + model.name +
                 " the fields itself, or put the shared data in a component "
                 "of its own.");
      return;
    }

    if (!fileType && registered(model.name))
    {
      report(RuleId::DuplicateType,
             node,
             "More than one type is named " + model.name +
                 ". Give each type a name of its own.");
      return;
    }

    // A type with no engine base is a component only when it's marked.
    if (!marked && model.kind == TypeKind::Component)
      return;

    parseFields(node, isStruct, model);

    if (fileType)
      m_result.type = std::move(model);
    else
      m_result.components.push_back(std::move(model));
  }

  // Whether a class specifier could be a component written without its
  // marker: a named class or struct at namespace scope with no base and no
  // [[sfs::...]] type attribute.
  bool unmarkedCandidate(TSNode node, TSNode name, const TypeMarks& marks) const
  {
    return !ts_node_is_null(name) && m_classDepth == 0 && m_localDepth == 0 &&
           !marks.component && !marks.tag && !marks.sceneData &&
           !marks.relation.marked && !marks.reflect && marks.events == 0 &&
           basesOf(node).empty();
  }

  // Whether the header is in a folder named `components`, where every type
  // is expected to be a component.
  bool inComponentsFolder() const
  {
    for (const std::filesystem::path& part : m_path.parent_path())
      if (lowercase(part.string()) == "components")
        return true;

    return false;
  }

  // The marker an unmarked type would take: [[sfs::tag]] for one with no
  // data members, else [[sfs::component]].
  std::string_view markerFor(TSNode node) const
  {
    return hasDataMembers(node) ? "[[sfs::component]]" : "[[sfs::tag]]";
  }

  // The fix that marks an unmarked type with `marker`, before its name.
  static std::vector<TextEdit> markFix(TSNode name, std::string_view marker)
  {
    const TSPoint at = ts_node_start_point(name);
    return {
        {{at.row, at.column, at.row, at.column}, std::string(marker) + " "}};
  }

  // The component marker a type carries, for messages.
  static std::string componentMarker(const TypeMarks& marks)
  {
    return marks.tag ? "[[sfs::tag]]" : "[[sfs::component]]";
  }

  // Whether a class specifier declares a data member that isn't static:
  // what makes it more than a tag, whether reflected or hidden.
  bool hasDataMembers(TSNode node) const
  {
    const TSNode body = field(node, "body");
    const uint32_t count = ts_node_named_child_count(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode member = ts_node_named_child(body, i);

      if (type(member) != "field_declaration")
        continue;

      bool isStatic = false;

      for (uint32_t c = 0; c < ts_node_named_child_count(member); ++c)
      {
        const TSNode child = ts_node_named_child(member, c);
        isStatic = isStatic || (type(child) == "storage_class_specifier" &&
                                text(child) == "static");
      }

      TSNode declarator = field(member, "declarator");

      while (!ts_node_is_null(declarator) &&
             (type(declarator) == "pointer_declarator" ||
              type(declarator) == "reference_declarator"))
        declarator = field(declarator, "declarator");

      if (!isStatic && !ts_node_is_null(declarator) &&
          type(declarator) != "function_declarator")
        return true;
    }

    return false;
  }

  // Whether a [[sfs::tag]] is a plain empty component marked once; else a
  // tag-declaration error. A [[sfs::component]] with no data members (not a
  // relationship, whose target is its point) gets empty-component.
  bool tagFits(TSNode node, const TypeModel& model, const TypeMarks& marks)
  {
    if (!marks.tag)
    {
      if (marks.component && !marks.relation.marked && !marks.sceneData &&
          model.kind == TypeKind::Component && !hasDataMembers(node))
        report(RuleId::EmptyComponent,
               field(node, "name"),
               model.name + " has no data members, so it's a tag. Mark it "
                            "[[sfs::tag]] instead of [[sfs::component]].",
               "Mark " + model.name + " [[sfs::tag]]",
               {{marks.componentName, "tag"}});

      return true;
    }

    std::string other;

    if (marks.component)
      other = "[[sfs::component]]";
    else if (marks.relation.marked)
      other = "[[sfs::relationship]]";
    else if (marks.sceneData)
      other = "[[sfs::scene_data]]";

    if (!other.empty())
    {
      report(RuleId::TagDeclaration,
             node,
             model.name + " can't be both [[sfs::tag]] and " + other +
                 ": a tag is a component with no data that marks an entity. "
                 "Remove one.");
      return false;
    }

    if (model.kind != TypeKind::Component)
    {
      report(RuleId::TagDeclaration,
             node,
             "A tag has no base, but " + model.name + " derives from " +
                 baseOf(node) + ". Remove the base.");
      return false;
    }

    if (hasDataMembers(node))
    {
      report(RuleId::TagDeclaration,
             field(node, "name"),
             "A tag has no data, but " + model.name +
                 " has data members. Mark it [[sfs::component]] instead, or "
                 "remove the members.",
             "Mark " + model.name + " [[sfs::component]]",
             {{marks.tagName, "component"}});
      return false;
    }

    return true;
  }

  // For a header nothing of which is registered: unmarked-component on each
  // unmarked candidate in a components folder; else no-script-type, at the
  // struct named after the file when there is one, with the fix that marks
  // it.
  void reportNothingRegistered()
  {
    if (!m_unmarked.empty() && inComponentsFolder())
    {
      for (const Unmarked& unmarked : m_unmarked)
      {
        const std::string name = text(unmarked.name);
        const std::string marker(markerFor(unmarked.node));
        report(RuleId::UnmarkedComponent,
               unmarked.name,
               name + " is in a components folder but isn't marked " + marker +
                   ", so it isn't registered: the editor and scene files "
                   "don't know it. Mark it " +
                   marker +
                   ", or mark a plain-data header with "
                   "sfs-ignore-file(unmarked-component).",
               "Mark " + name + " " + marker,
               markFix(unmarked.name, marker));
      }

      return;
    }

    if (m_helper)
      return;

    for (const Unmarked& unmarked : m_unmarked)
    {
      if (!unmarked.fileType)
        continue;

      const std::string name = text(unmarked.name);
      const std::string marker(markerFor(unmarked.node));
      report(RuleId::NoScriptType,
             unmarked.name,
             name +
                 " is named after its header but isn't marked, so nothing in "
                 "this header is registered. Mark a component " +
                 marker +
                 ", or mark a helper header with "
                 "sfs-ignore-file(no-script-type).",
             "Mark " + name + " " + marker,
             markFix(unmarked.name, marker));
      return;
    }

    // On the first line, so an editor doesn't underline the whole file.
    const std::size_t lineEnd = m_source.find_first_of("\r\n");
    const auto width = static_cast<unsigned>(
        lineEnd == std::string_view::npos ? m_source.size() : lineEnd);
    report(RuleId::NoScriptType,
           SourceRange{0, 0, 0, width},
           "Nothing in this header is registered: no system, service, game "
           "object, mesh source or scriptable object named after the file "
           "(" +
               m_path.stem().string() +
               "), and nothing marked [[sfs::component]], [[sfs::tag]], "
               "[[sfs::scene_data]], [[sfs::reflect]] or as an event. Mark "
               "what codegen should read, or mark a helper header with "
               "sfs-ignore-file(no-script-type).");
  }

  // A [[sfs::scene_data]] or [[sfs::relationship]] type the codegen can't
  // write traits for (unnamed, nested, a template, in an inline namespace):
  // an error under its attribute's rule. False when it's placed well.
  bool misplacedTraitsType(TSNode node, TSNode name, const TypeMarks& marks)
  {
    const bool relation = marks.relation.marked;
    const RuleId rule = relation ? RuleId::RelationshipDeclaration
                                 : RuleId::SceneDataDeclaration;
    const std::string attribute =
        relation ? "[[sfs::relationship]]" : "[[sfs::scene_data]]";
    const std::string what = relation ? "relationship" : "scene data type";

    if (ts_node_is_null(name))
    {
      report(rule,
             node,
             "An unnamed type can't be " + attribute +
                 ", since its traits name it. Give it a name, or remove " +
                 attribute + ".");
      return true;
    }

    if (m_classDepth > 0 || m_localDepth > 0 || m_inlineDepth > 0)
    {
      report(rule,
             node,
             "The " + what + " " + text(name) +
                 " is nested, a template or in an inline namespace, so it "
                 "isn't registered. Declare it as a plain type at namespace "
                 "scope.");
      return true;
    }

    return false;
  }

  // Whether a [[sfs::scene_data]] or [[sfs::relationship]] type is a plain
  // type with no base and marked as one kind only; else an error under its
  // attribute's rule.
  bool
  traitsTypeFits(TSNode node, const TypeModel& model, const TypeMarks& marks)
  {
    if (!marks.sceneData && !marks.relation.marked)
      return true;

    const bool relation = marks.relation.marked;
    const RuleId rule = relation ? RuleId::RelationshipDeclaration
                                 : RuleId::SceneDataDeclaration;
    const std::string attribute =
        relation ? "[[sfs::relationship]]" : "[[sfs::scene_data]]";

    if (marks.sceneData && (relation || marks.component))
    {
      const std::string other =
          relation ? "[[sfs::relationship]]" : "[[sfs::component]]";
      report(rule,
             node,
             model.name + " can't be both [[sfs::scene_data]] and " + other +
                 ": scene data is held by the scene, " +
                 (relation ? "a relationship by the entity that points"
                           : "a component by an entity") +
                 ". Remove one.");
      return false;
    }

    if (model.kind != TypeKind::Component)
    {
      report(rule,
             node,
             model.name + " derives from " + baseOf(node) + ", but " +
                 (relation ? "a relationship is a plain component"
                           : "scene data is a plain type") +
                 " with no base. Give " + model.name +
                 " the fields itself, or remove " + attribute + ".");
      return false;
    }

    return true;
  }

  // Whether the header already registers a type with this (unqualified) name.
  bool registered(std::string_view name) const
  {
    if (m_result.type && m_result.type->name == name)
      return true;

    return std::any_of(m_result.components.begin(),
                       m_result.components.end(),
                       [&](const TypeModel& type)
                       { return type.name == name; });
  }

  // A class specifier's base types, as written, and which are virtual.
  std::vector<EventBase> basesOf(TSNode node) const
  {
    std::vector<EventBase> bases;
    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode clause = ts_node_named_child(node, i);

      if (type(clause) != "base_class_clause")
        continue;

      // `virtual` is an unnamed token before its base, up to the next comma.
      bool isVirtual = false;
      const uint32_t children = ts_node_child_count(clause);

      for (uint32_t c = 0; c < children; ++c)
      {
        const TSNode base = ts_node_child(clause, c);
        const std::string kind = type(base);

        if (kind == "virtual")
          isVirtual = true;
        else if (kind == ",")
          isVirtual = false;
        else if (ts_node_is_named(base) && kind != "access_specifier")
          bases.push_back({normaliseType(text(base)), isVirtual});
      }
    }

    return bases;
  }

  // Its first base type, as written; empty with none.
  std::string baseOf(TSNode node) const
  {
    std::vector<EventBase> bases = basesOf(node);
    return bases.empty() ? std::string() : std::move(bases.front().name);
  }

  // `name` with the enclosing named namespaces.
  std::string qualified(const std::string& name) const
  {
    std::string out;

    for (const std::string& ns : m_namespaces)
      out += ns + "::";

    return out + name;
  }

  // Whether a namespace definition is inline: `inline namespace v1`, or an
  // inline part of a nested one, `namespace a::inline v1`.
  bool isInlineNamespace(TSNode node) const
  {
    const TSNode first = ts_node_child(node, 0);

    if (!ts_node_is_null(first) && type(first) == "inline")
      return true;

    const TSNode name = field(node, "name");
    return !ts_node_is_null(name) &&
           type(name) == "nested_namespace_specifier" &&
           text(name).find("inline ") != std::string::npos;
  }

  // Records a struct marked [[sfs::reflect]]: a value struct, with its
  // fields, when it's fit to be one (a named plain struct outside functions
  // and templates); else a value-type-declaration error.
  void parseValueStruct(TSNode node, const TypeMarks& marks)
  {
    const TSNode name = field(node, "name");
    const auto refuse = [&](std::string why)
    {
      report(RuleId::ValueTypeDeclaration, node, std::move(why));
      declareStruct(node, marks);
    };

    if (ts_node_is_null(name))
      return refuse("An unnamed type can't be [[sfs::reflect]], since a "
                    "field names the type it holds. Give it a name.");

    const std::string named = text(name);

    if (m_localDepth > 0 || unnamedClass())
      return refuse("The struct " + named +
                    " is in a function, a template or an unnamed class, so "
                    "the generated code can't name it. Declare it at "
                    "namespace scope or in a named class.");

    if (hiddenInClass(node))
      return refuse("The struct " + named +
                    " is declared in a private or protected section of its "
                    "class, so the generated code can't name it. Declare it "
                    "public.");

    if (marks.component || marks.tag || marks.sceneData ||
        marks.relation.marked)
      return refuse(named +
                    " can't be both [[sfs::reflect]] and a component or "
                    "scene data: a reflected struct is data a field holds, a "
                    "component an entity's and scene data the scene's. "
                    "Remove one mark.");

    if (!basesOf(node).empty())
      return refuse("A reflected struct is plain data with no base, but " +
                    named + " derives from " + baseOf(node) + ". Give " +
                    named + " the fields itself.");

    TypeModel model;
    model.name = named;
    model.nameRange = rangeOf(name);
    model.header = m_path;
    model.line = ts_node_start_point(node).row + 1;
    model.scopes = m_scopes;
    model.classes = m_classes;
    model.qualifiedName = qualifiedPath(named);
    model.classKey = type(node) == "struct_specifier" ? "struct" : "class";
    model.kind = TypeKind::Struct;
    parseFields(node, type(node) == "struct_specifier", model);
    m_values = true;

    TypeDeclaration declaration =
        declarationOf(name, TypeDeclaration::Kind::Struct);
    declaration.marked = true;
    m_result.declarations.push_back(std::move(declaration));
    m_result.valueStructs.push_back(std::move(model));
  }

  // Records a class or struct that isn't a value struct, so a field holding
  // it is told what it is: a script type, an event or plain.
  void declareStruct(TSNode node, const TypeMarks& marks)
  {
    const TSNode name = field(node, "name");

    if (ts_node_is_null(name) || m_localDepth > 0 || unnamedClass())
      return;

    TypeDeclaration declaration =
        declarationOf(name, TypeDeclaration::Kind::Struct);
    declaration.based = !basesOf(node).empty();
    declaration.empty = !hasDataMembers(node);

    if (marks.events != 0)
      declaration.role = "an event";
    else if (marks.sceneData)
      declaration.role = "scene data";
    else if (marks.component || marks.tag || marks.relation.marked)
      declaration.role = "a component";
    else if (m_result.type && m_result.type->header == m_path &&
             m_result.type->nameRange.startRow == rangeOf(name).startRow &&
             m_result.type->nameRange.startColumn == rangeOf(name).startColumn)
      declaration.role = roleOf(m_result.type->kind);
    else
      declaration.role = roleOfBase(baseOf(node));

    m_result.declarations.push_back(std::move(declaration));
  }

  // Records a type alias (`using A = B;`, `typedef B A;`) outside functions
  // and templates, which a field's type may be looked up through.
  void declareAlias(TSNode node)
  {
    const bool isUsing = type(node) == "alias_declaration";
    const TSNode name = field(node, isUsing ? "name" : "declarator");
    const TSNode target = field(node, "type");

    if (ts_node_is_null(name) || ts_node_is_null(target) || m_localDepth > 0 ||
        unnamedClass() ||
        (type(name) != "type_identifier" && type(name) != "identifier") ||
        !ts_node_is_null(field(target, "body")))
      return;

    TypeDeclaration declaration =
        declarationOf(name, TypeDeclaration::Kind::Alias);
    declaration.target = normaliseType(text(target));
    m_result.declarations.push_back(std::move(declaration));
  }

  // Records an enum with a body, reading the attributes after its key from
  // the text (parseCpp() hid them from the tree): [[sfs::reflect]] marks it.
  void parseEnum(TSNode node)
  {
    const TSNode name = field(node, "name");
    const TSNode body = field(node, "body");

    if (ts_node_is_null(body))
      return;

    const uint32_t start = ts_node_start_byte(node);
    const uint32_t keyEnd =
        ts_node_start_byte(ts_node_is_null(name) ? body : name);
    const bool reflect = readEnumAttributes(start, keyEnd);
    const auto refuse = [&](std::string why)
    {
      if (reflect)
        report(RuleId::ValueTypeDeclaration, node, std::move(why));
    };

    if (ts_node_is_null(name))
      return refuse("An unnamed enum can't be [[sfs::reflect]], since a field "
                    "names the type it holds. Give it a name.");

    if (type(name) != "type_identifier")
      return refuse("The enum " + text(name) +
                    " is defined away from its declaration. Mark the "
                    "declaration in its class or namespace.");

    if (m_localDepth > 0 || unnamedClass())
      return refuse("The enum " + text(name) +
                    " is in a function, a template or an unnamed class, so "
                    "the generated code can't name it. Declare it at "
                    "namespace scope or in a named class.");

    if (reflect && hiddenInClass(node))
      return refuse("The enum " + text(name) +
                    " is declared in a private or protected section of its "
                    "class, so the generated code can't name it. Declare it "
                    "public.");

    TypeDeclaration declaration =
        declarationOf(name, TypeDeclaration::Kind::Enum);
    declaration.marked = reflect;
    const uint32_t count = ts_node_named_child_count(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode enumerator = ts_node_named_child(body, i);

      if (type(enumerator) == "enumerator")
        declaration.enumerators.push_back(text(field(enumerator, "name")));
    }

    m_values |= reflect;
    m_result.declarations.push_back(std::move(declaration));
  }

  // Checks the attributes written between an enum's key and its name (bytes
  // `from` to `to`), and whether [[sfs::reflect]] is one of them.
  bool readEnumAttributes(uint32_t from, uint32_t to)
  {
    bool reflect = false;
    const std::string_view key = m_source.substr(from, to - from);

    for (const auto& [open, close] : enumAttributeRanges(key))
    {
      // Each attribute of [[a, b(c)]], split at the commas between them.
      std::size_t at = from + open + 2;
      const std::size_t end = from + close - 2;
      int depth = 0;

      for (std::size_t i = at; i <= end; ++i)
      {
        const char c = i < end ? m_source[i] : ',';

        if (c == '(')
          ++depth;
        else if (c == ')')
          --depth;

        if (c != ',' || depth > 0)
          continue;

        reflect |= readEnumAttribute(
            static_cast<uint32_t>(at), static_cast<uint32_t>(i));
        at = i + 1;
      }
    }

    return reflect;
  }

  // One attribute on an enum, at bytes `from` to `to`: whether it's
  // [[sfs::reflect]]; any other sfs attribute is warned about (an event's is
  // an error), and others are left alone.
  bool readEnumAttribute(uint32_t from, uint32_t to)
  {
    std::string_view written = m_source.substr(from, to - from);

    while (!written.empty() &&
           std::isspace(static_cast<unsigned char>(written.front())))
    {
      written.remove_prefix(1);
      ++from;
    }

    const std::string normal = normaliseType(written);

    if (!normal.starts_with("sfs::"))
      return false;

    const std::size_t open = normal.find('(');
    std::string name = normal.substr(
        5, open == std::string::npos ? std::string::npos : open - 5);

    while (!name.empty() && name.back() == ' ')
      name.pop_back();

    const std::size_t nameStart = written.find("sfs") + 3;
    const std::size_t nameAt = written.find(name, nameStart);
    const SourceRange whole = byteRange(from, from + written.size());
    const SourceRange nameRange =
        nameAt == std::string_view::npos
            ? whole
            : byteRange(from + nameAt, from + nameAt + name.size());
    const AttributeInfo* info = findAttribute(name);

    if (!info)
    {
      std::string message = "There is no attribute [[sfs::" + name + "]].";
      const AttributeInfo* closest = closestAttribute(name);

      if (!closest)
      {
        report(RuleId::UnknownSfsAttribute, whole, std::move(message));
        return false;
      }

      const std::string fixed = "[[sfs::" + std::string(closest->name) + "]]";
      m_result.diagnostics.push_back(
          {RuleId::UnknownSfsAttribute,
           m_path,
           whole,
           message + " Use " + fixed + " if that's what you meant.",
           "Change to " + fixed,
           {{nameRange, std::string(closest->name)}}});
      return false;
    }

    if (isEventAttribute(info->id))
    {
      report(RuleId::EventDeclaration,
             whole,
             "An event attribute goes on a struct, not an enum. Make the "
             "event a struct.");
      return false;
    }

    if (info->id != AttributeId::Reflect)
    {
      const bool onType = info->target == AttributeTarget::Type;
      report(RuleId::AttributeTarget,
             whole,
             "The attribute [[sfs::" + name + "]] goes on " +
                 (onType ? "a struct" : "a field") +
                 ", not an enum, so it's ignored here.");
      return false;
    }

    if (open != std::string::npos)
      report(RuleId::AttributeArguments,
             whole,
             "The attribute [[sfs::reflect]] takes no arguments. Remove the "
             "parentheses.");

    return true;
  }

  // A declaration of `kind` named by `name`, where the walk is.
  TypeDeclaration declarationOf(TSNode name, TypeDeclaration::Kind kind) const
  {
    TypeDeclaration declaration;
    declaration.kind = kind;
    declaration.qualifiedName = qualifiedPath(text(name));
    declaration.scopes = m_namespaces;
    declaration.scopes.insert(
        declaration.scopes.end(), m_classes.begin(), m_classes.end());

    for (const std::string& owner : m_classes)
      declaration.name += owner + "::";

    declaration.name += text(name);
    declaration.header = m_path;
    declaration.nameRange = rangeOf(name);
    return declaration;
  }

  // `name` with the enclosing namespaces and classes.
  std::string qualifiedPath(const std::string& name) const
  {
    std::string out;

    for (const std::string& ns : m_namespaces)
      out += ns + "::";

    for (const std::string& owner : m_classes)
      out += owner + "::";

    return out + name;
  }

  // Whether a type is declared in a private or protected section of a
  // class, or in a class that is, so code outside the class can't name it.
  bool hiddenInClass(TSNode node) const
  {
    TSNode member = node;

    for (TSNode list = ts_node_parent(node); !ts_node_is_null(list);
         member = list, list = ts_node_parent(list))
    {
      if (type(list) != "field_declaration_list")
        continue;

      const TSNode owner = ts_node_parent(list);
      bool open = ts_node_is_null(owner) || type(owner) != "class_specifier";
      const uint32_t count = ts_node_child_count(list);

      for (uint32_t i = 0; i < count; ++i)
      {
        const TSNode child = ts_node_child(list, i);

        if (ts_node_start_byte(child) >= ts_node_start_byte(member))
          break;

        if (type(child) == "access_specifier")
          open = text(child).starts_with("public");
      }

      if (!open)
        return true;
    }

    return false;
  }

  // Whether the walk is inside an unnamed class, whose types nothing can
  // name.
  bool unnamedClass() const
  {
    return std::any_of(m_classes.begin(),
                       m_classes.end(),
                       [](const std::string& name) { return name.empty(); });
  }

  // What a script type is, for messages: "a component", "a system".
  static std::string roleOf(TypeKind kind)
  {
    switch (kind)
    {
    case TypeKind::Component:
      return "a component";
    case TypeKind::System:
      return "a system";
    case TypeKind::Service:
      return "a service";
    case TypeKind::GameObject:
      return "a game object";
    case TypeKind::MeshSource:
      return "a mesh source";
    case TypeKind::ScriptableObject:
    case TypeKind::Derived:
      return "a scriptable object";
    case TypeKind::SceneData:
      return "scene data";
    case TypeKind::Struct:
      break;
    }

    return {};
  }

  // What deriving from an engine base makes a type, for messages ("a
  // system"); empty for any other base, or none.
  static std::string roleOfBase(std::string_view base)
  {
    if (base.starts_with("sfs::"))
      base.remove_prefix(5);

    if (base == "GameObject" || base == "ui::Layer")
      return "a game object";

    if (base == "System")
      return "a system";

    if (base == "Service")
      return "a service";

    if (base == "MeshSource")
      return "a mesh source";

    if (base == "ScriptableObject")
      return "a scriptable object";

    return {};
  }

  // The source range of bytes `from` to `to`.
  SourceRange byteRange(std::size_t from, std::size_t to) const
  {
    const auto point = [&](std::size_t byte)
    {
      const std::size_t lineStart =
          byte == 0 ? std::string_view::npos : m_source.rfind('\n', byte - 1);
      const std::size_t column =
          lineStart == std::string_view::npos ? byte : byte - lineStart - 1;
      const auto row = static_cast<unsigned>(
          std::count(m_source.begin(),
                     m_source.begin() + static_cast<std::ptrdiff_t>(byte),
                     '\n'));
      return std::pair(row, static_cast<unsigned>(column));
    };
    const auto [startRow, startColumn] = point(from);
    const auto [endRow, endColumn] = point(to);
    return {startRow, startColumn, endRow, endColumn};
  }

  // Records an event type, which must be a named struct at namespace scope.
  void parseEvent(TSNode node, const TypeMarks& marks)
  {
    const TSNode name = field(node, "name");

    if (ts_node_is_null(name) || m_classDepth > 0 || m_localDepth > 0)
    {
      report(RuleId::EventDeclaration,
             node,
             "An event is a named struct at namespace scope, not nested in a "
             "class, a function or a template, so the compiler can be told "
             "what it is. Move it out and name it.");
      return;
    }

    // The traits header declares each event before naming it, and a
    // declaration outside the inline namespace would be another type.
    if (m_inlineDepth > 0)
    {
      report(RuleId::EventDeclaration,
             name,
             "The event " + text(name) +
                 " is in an inline namespace, which its traits can't name. "
                 "Declare it in a plain namespace.");
      return;
    }

    EventModel event;
    event.name = text(name);
    event.qualifiedName = qualified(event.name);
    event.scopes = m_scopes;
    event.kind = marks.event;
    event.classKey = type(node) == "class_specifier" ? "class" : "struct";
    event.success = marks.success;
    event.progress = marks.progress;
    event.failure = marks.failure;
    event.bases = basesOf(node);
    event.header = m_path;
    event.nameRange = rangeOf(name);
    event.offset = ts_node_start_byte(name);

    // Those written before it; lookUpName() tells which it sees.
    for (const UsingName& using_ : m_usings)
      if (using_.offset < event.offset)
        event.usings.push_back(using_);

    m_result.events.push_back(std::move(event));
  }

  TypeKind classify(TSNode node, TypeModel& model)
  {
    TypeKind kind = TypeKind::Component;
    int bases = 0;
    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = ts_node_named_child(node, i);

      if (type(child) != "base_class_clause")
        continue;

      const uint32_t baseCount = ts_node_named_child_count(child);

      for (uint32_t b = 0; b < baseCount; ++b)
      {
        const TSNode base = ts_node_named_child(child, b);

        if (type(base) == "access_specifier" || type(base) == "virtual")
          continue;

        const std::string name = normaliseType(text(base));

        if (++bases > 1)
        {
          report(RuleId::ScriptBase,
                 base,
                 "A script type has one base, so " + name +
                     " can't be another. Derive from one engine base or one "
                     "reflected type.");
          continue;
        }

        // A UI layer is a game object (drawn as UI).
        if (name == "GameObject" || name == "sfs::GameObject")
          kind = TypeKind::GameObject;
        else if (name == "ui::Layer" || name == "sfs::ui::Layer")
        {
          kind = TypeKind::GameObject;
          model.uiLayer = true;
        }
        else if (name == "System" || name == "sfs::System")
          kind = TypeKind::System;
        else if (name == "Service" || name == "sfs::Service")
          kind = TypeKind::Service;
        else if (name == "MeshSource" || name == "sfs::MeshSource")
          kind = TypeKind::MeshSource;
        else if (name == "ScriptableObject" || name == "sfs::ScriptableObject")
          kind = TypeKind::ScriptableObject;
        else if (name.find_first_of("<>(") == std::string::npos)
        {
          // Another reflected type (sfs::VehicleSpec, game::ItemDef): its
          // fields come first; the compiler checks what it is.
          kind = TypeKind::Derived;
          const std::size_t colons = name.rfind("::");
          model.base =
              colons == std::string::npos ? name : name.substr(colons + 2);
        }
        else
          report(RuleId::ScriptBase,
                 base,
                 name + " isn't a base a script type can have. Derive from "
                        "sfs::GameObject, sfs::ui::Layer, sfs::System, "
                        "sfs::Service, sfs::MeshSource, "
                        "sfs::ScriptableObject or another reflected type, or "
                        "from nothing for a component.");
      }
    }

    return kind;
  }

  // A class specifier's fields, as `model`'s: its public data members and
  // those marked [[sfs::show]], minus [[sfs::hide]] ones.
  void parseFields(TSNode node, bool isStruct, TypeModel& model)
  {
    m_showIfs.clear();
    // struct members default to public, class members to private.
    bool isPublic = isStruct;
    const TSNode body = field(node, "body");
    const uint32_t count = ts_node_named_child_count(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode member = ts_node_named_child(body, i);
      const std::string memberKind = type(member);

      if (memberKind == "access_specifier")
        isPublic = text(member) == "public";
      else if (memberKind == "field_declaration")
        parseField(member, isPublic, model);
    }

    checkShowIfs(model);
  }

  void parseField(TSNode node, bool isPublic, TypeModel& model)
  {
    bool hide = false;
    bool show = false;
    FieldModel base;
    base.isPublic = isPublic;
    m_fieldAttributes.clear();

    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = ts_node_named_child(node, i);
      const std::string childKind = type(child);

      if (childKind == "storage_class_specifier" && text(child) == "static")
        return; // static members aren't per-object state

      if (childKind == "type_qualifier" && text(child) == "const")
        return; // nothing to edit

      if (childKind == "attribute_declaration")
        parseAttributes(child, hide, show);
    }

    // Methods declared without a body are field_declarations too, the
    // function declarator inside any pointer or reference to what they
    // return (`Thing* find();`).
    TSNode declarator = field(node, "declarator");

    while (!ts_node_is_null(declarator) &&
           (type(declarator) == "pointer_declarator" ||
            type(declarator) == "reference_declarator"))
    {
      const TSNode inner = field(declarator, "declarator");
      declarator =
          ts_node_is_null(inner) && ts_node_named_child_count(declarator) > 0
              ? ts_node_named_child(
                    declarator, ts_node_named_child_count(declarator) - 1)
              : inner;
    }

    if (ts_node_is_null(declarator) ||
        type(declarator) == "function_declarator")
      return;

    if (hide || (!isPublic && !show))
      return;

    base.type = normaliseType(spelling(field(node, "type")));

    // A system's or object's event handles are kept as members on purpose:
    // they're never edited, and not worth a warning.
    if (holdsEventHandle(base.type))
      return;

    for (const FieldAttribute& attribute : m_fieldAttributes)
    {
      if (attribute.info->id == AttributeId::ShowIf)
        m_showIfs.push_back({rangeOf(attribute.node), attribute.value.first});

      base.pendingAttributes.push_back({attribute.info->id,
                                        rangeOf(attribute.node),
                                        attribute.value.first,
                                        attribute.value.second});
    }

    // A type named by itself is known now; an enum's, a struct's or an
    // alias's waits for the run's declarations (resolveFields()).
    const std::string kindName = fieldKindOf(base.type, insideSfs());
    base.pending = kindName.empty();

    if (!base.pending)
    {
      setFieldKind(base, kindName);

      if (kindName == "AssetRef" || kindName == "AssetRefList")
        base.assetType = *assetRefType(base.type, kindName);

      // The attributes take effect once the field's kind is known.
      for (const PendingAttribute& attribute : base.pendingAttributes)
        applyFieldAttribute(attribute, base, m_path, m_result.diagnostics);

      base.pendingAttributes.clear();

      if (!fieldFits(base, model, rangeOf(node), m_path, m_result.diagnostics))
        return;
    }

    // Every declarator: `float a, b;` declares two fields.
    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = ts_node_named_child(node, i);
      const char* fieldName = ts_node_field_name_for_named_child(node, i);

      if (!fieldName || std::string_view(fieldName) != "declarator")
        continue;

      if (type(child) != "field_identifier")
      {
        report(RuleId::FieldType,
               child,
               "The editor can't edit pointer, reference or C array fields, "
               "so the field " +
                   text(child) +
                   " is skipped. Store a value it can edit instead, such as an "
                   "sfs::Entity, an asset reference or a std::array.");
        continue;
      }

      FieldModel fieldModel = base;
      fieldModel.name = text(child);
      fieldModel.nameRange = rangeOf(child);
      model.fields.push_back(std::move(fieldModel));
    }
  }

  // A field's type as written: an enum or struct declared in place
  // (`enum class Mode { A, B } mode;`) by its name.
  std::string spelling(TSNode typeNode) const
  {
    const std::string kind = type(typeNode);

    if ((kind == "enum_specifier" || kind == "struct_specifier" ||
         kind == "class_specifier") &&
        !ts_node_is_null(field(typeNode, "name")))
      return text(field(typeNode, "name"));

    return text(typeNode);
  }

  // Reads a field's [[sfs::...]] attributes: hide and show at once, the
  // rest into m_fieldAttributes for parseField().
  void parseAttributes(TSNode declaration, bool& hide, bool& show)
  {
    const uint32_t count = ts_node_named_child_count(declaration);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode attribute = ts_node_named_child(declaration, i);
      const AttributeInfo* info = sfsAttribute(attribute);

      if (!info)
        continue;

      if (info->target != AttributeTarget::Field)
      {
        wrongTarget(*info, attribute);
        continue;
      }

      AttributeValue value;

      if (!attributeArguments(*info, attribute, value))
        continue;

      if (info->id == AttributeId::Hide)
        hide = true;
      else if (info->id == AttributeId::Show)
        show = true;
      else
        m_fieldAttributes.push_back({info, attribute, std::move(value)});
    }
  }

  // Warns about showIf attributes naming no reflected bool field of `model`.
  // A derived type's switch may be its base's field, so it isn't checked.
  void checkShowIfs(const TypeModel& model)
  {
    if (model.kind == TypeKind::Derived)
      return;

    for (const auto& [range, written] : m_showIfs)
    {
      const std::string_view target =
          std::string_view(written).substr(written.starts_with('!') ? 1 : 0);
      const bool found =
          std::any_of(model.fields.begin(),
                      model.fields.end(),
                      [&](const FieldModel& field)
                      { return field.name == target && field.kind == "Bool"; });

      if (!found)
        report(RuleId::ShowIfTarget,
               range,
               "The attribute [[sfs::showIf(" + written + ")]] names " +
                   std::string(target) + ", but " + model.name +
                   " has no reflected bool field by that name. Name one of " +
                   model.name + "'s bool fields.");
    }
  }

  // Whether a field type holds one of SFS's event handles, perhaps in a
  // container: `sfs::EventConsumer<E>`, `std::vector<sfs::Responder<R>>`,
  // unqualified where SFS's names are visible, or an alias this header
  // declares for one.
  bool holdsEventHandle(std::string_view type) const
  {
    // Whether the name at `at` stands alone: not part of a longer name, and
    // either qualified by sfs:: or, unqualified, where it's visible.
    const auto alone = [&](std::size_t at, std::size_t size, bool visible)
    {
      const auto part = [](char c)
      { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };

      if (at + size < type.size() && part(type[at + size]))
        return false;

      const std::string_view before = type.substr(0, at);

      if (before.ends_with("sfs::"))
        return before.size() == 5 || !part(before[before.size() - 6]);

      return visible &&
             (before.empty() || (!part(before.back()) && before.back() != ':'));
    };

    for (const std::string_view handle : kEventHandleTypes)
    {
      const bool visible =
          insideSfs() || m_usingSfs ||
          std::find(m_usingSfsNames.begin(), m_usingSfsNames.end(), handle) !=
              m_usingSfsNames.end();

      for (std::size_t at = type.find(handle); at != std::string_view::npos;
           at = type.find(handle, at + 1))
        if (alone(at, handle.size(), visible))
          return true;
    }

    for (const std::string& alias : m_handleAliases)
      for (std::size_t at = type.find(alias); at != std::string_view::npos;
           at = type.find(alias, at + 1))
        if (alone(at, alias.size(), true))
          return true;

    return false;
  }

  // Whether the declarations being read are inside namespace sfs.
  bool insideSfs() const
  {
    return !m_namespaces.empty() && isSfsNamespace(m_namespaces.front());
  }

  std::string_view m_source;
  std::filesystem::path m_path;
  std::string m_target;
  std::vector<std::string> m_namespaces;
  ParseResult m_result;
  bool m_helper = false; // the file's class is a helper (no type, no warning)
  // A class or struct that may be a component written without its marker
  // (unmarkedCandidate()), and whether it's named after the file.
  struct Unmarked
  {
    TSNode node;
    TSNode name;
    bool fileType;
  };
  std::vector<Unmarked> m_unmarked; // in the order declared
  bool m_events = false;            // the header declares event types
  bool m_marked = false;   // it marks a component, tag, scene data or relation
  bool m_values = false;   // it declares [[sfs::reflect]] structs or enums
  int m_inlineDepth = 0;   // how many inline namespaces the walk is in
  bool m_usingSfs = false; // the header says `using namespace sfs;`
  std::vector<std::string> m_handleAliases; // its aliases of handle types
  std::vector<std::string> m_usingSfsNames; // `using sfs::X;`'s X
  std::vector<UsingName> m_usings; // every using name, in the order written
  std::vector<FieldAttribute> m_fieldAttributes; // the field being read's
  // The showIf attributes of the type being read, with their argument.
  std::vector<std::pair<SourceRange, std::string>> m_showIfs;
  // The enclosing namespaces, "" for an unnamed one: where events live.
  std::vector<std::string> m_scopes;
  int m_classDepth = 0; // class bodies entered
  // The classes the walk is in, outermost first; "" for an unnamed one.
  std::vector<std::string> m_classes;
  int m_localDepth = 0; // templates and function bodies entered
  NestingLimit m_depth;
};

// Walks a UI header's syntax tree for its structs (see parseUiHeader).
class UiHeaderParser
{
public:
  UiHeaderParser(std::string_view source, const std::filesystem::path& path)
      : m_source(source), m_path(path)
  {
  }

  UiParseResult run()
  {
    const std::unique_ptr<TSParser, decltype(&ts_parser_delete)> parser(
        ts_parser_new(), &ts_parser_delete);
    ts_parser_set_language(parser.get(), tree_sitter_cpp());

    const std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(
        parseCpp(parser.get(), m_source), &ts_tree_delete);

    visit(ts_tree_root_node(tree.get()));
    return std::move(m_result);
  }

private:
  std::string text(TSNode node) const
  {
    return std::string(nodeText(m_source, node));
  }

  static std::string type(TSNode node) { return ts_node_type(node); }

  static TSNode field(TSNode node, const char* name)
  {
    return childField(node, name);
  }

  void visit(TSNode node)
  {
    const std::string kind = type(node);

    if (kind == "namespace_definition")
    {
      const TSNode name = field(node, "name");
      const std::size_t depth = m_namespaces.size();

      if (!ts_node_is_null(name))
        m_namespaces.push_back(text(name));

      visitChildren(node);
      m_namespaces.resize(depth);
      return;
    }

    // Templates can't be made without arguments; nothing inside a function
    // is the header's.
    if (kind == "template_declaration" || kind == "function_definition")
      return;

    if ((kind == "class_specifier" || kind == "struct_specifier") &&
        !ts_node_is_null(field(node, "body")))
    {
      if (!ts_node_is_null(field(node, "name")))
        parseType(node, kind == "struct_specifier");

      return; // nested types are left out
    }

    visitChildren(node);
  }

  void visitChildren(TSNode node)
  {
    if (!m_depth.enter(m_path))
      return;

    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
      visit(ts_node_named_child(node, i));

    m_depth.leave();
  }

  void parseType(TSNode node, bool isStruct)
  {
    UiTypeModel model;
    model.name = text(field(node, "name"));
    model.header = m_path;

    for (const std::string& ns : m_namespaces)
      model.qualifiedName += ns + "::";

    model.qualifiedName += model.name;

    bool isPublic = isStruct;
    const TSNode body = field(node, "body");
    const uint32_t count = ts_node_named_child_count(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode member = ts_node_named_child(body, i);
      const std::string memberKind = type(member);

      if (memberKind == "access_specifier")
        isPublic = text(member) == "public";
      else if (memberKind == "field_declaration" ||
               memberKind == "function_definition")
        parseMember(member, isPublic, model);
    }

    m_result.types.push_back(std::move(model));
  }

  // A data member's names, or a method (body() makes the type a view).
  void parseMember(TSNode node, bool isPublic, UiTypeModel& model)
  {
    const uint32_t count = ts_node_named_child_count(node);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = ts_node_named_child(node, i);
      const std::string childKind = type(child);

      if (childKind == "storage_class_specifier" && text(child) == "static")
        return;

      if (childKind == "type_qualifier" && text(child) == "const")
        return; // can't be filled in
    }

    for (uint32_t i = 0; i < count; ++i)
    {
      const char* fieldName = ts_node_field_name_for_named_child(node, i);

      if (!fieldName || std::string_view(fieldName) != "declarator")
        continue;

      const TSNode declarator = ts_node_named_child(node, i);
      const std::string declaratorKind = type(declarator);

      if (declaratorKind == "function_declarator")
      {
        const TSNode name = field(declarator, "declarator");

        if (!ts_node_is_null(name) && text(name) == "body")
          model.view = true;
      }
      else if (declaratorKind == "field_identifier" && isPublic)
        model.fields.push_back(text(declarator));
    }
  }

  std::string_view m_source;
  std::filesystem::path m_path;
  std::vector<std::string> m_namespaces;
  UiParseResult m_result;
  NestingLimit m_depth;
};

} // namespace

std::string readFile(const std::filesystem::path& path)
{
  std::ifstream in(path, std::ios::binary);
  std::ostringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

std::string_view nodeText(std::string_view source, TSNode node)
{
  if (ts_node_is_null(node))
    return {};

  const uint32_t start = ts_node_start_byte(node);
  return source.substr(start, ts_node_end_byte(node) - start);
}

TSNode childField(TSNode node, std::string_view name)
{
  return ts_node_child_by_field_name(
      node, name.data(), static_cast<uint32_t>(name.size()));
}

bool isSfsNamespace(std::string_view name)
{
  return name == "sfs" || name.starts_with("sfs::");
}

std::string fieldKindOf(std::string_view type, bool insideSfs)
{
  const std::string normal = normaliseType(type);

  // A reference to a scriptable object, sfs::AssetRef<T>; otherwise a fixed
  // type.
  if (assetRefType(normal, "AssetRef"))
    return "AssetRef";

  if (assetRefType(normal, "AssetRefList"))
    return "AssetRefList";

  if (const auto known = fieldKinds().find(normal); known != fieldKinds().end())
    return known->second;

  if (const auto inSfs = sfsFieldKinds().find(normal);
      inSfs != sfsFieldKinds().end() && insideSfs)
    return inSfs->second;

  // A list of a plain value; a list of an enum or struct waits for its
  // lookup, and one of bools is a std::vector<bool>, which isn't a list of
  // values.
  if (const std::optional<std::string> item =
          templateArgument(normal, "std::vector"))
  {
    const std::string itemKind = fieldKindOf(*item, insideSfs);

    if (isListItemKind(itemKind) && itemKind != "Bool")
      return "List<" + itemKind + ">";
  }

  return {};
}

std::vector<std::pair<uint32_t, uint32_t>>
enumAttributeRanges(std::string_view source)
{
  std::vector<std::pair<uint32_t, uint32_t>> ranges;

  // Cheap first: most files hold no attribute after an enum key.
  if (source.find("enum") == std::string_view::npos ||
      source.find("[[") == std::string_view::npos)
    return ranges;

  const std::size_t size = source.size();
  const auto isWord = [](char c)
  { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
  // The byte after any whitespace and comments from `at`.
  const auto skipSpace = [&](std::size_t at)
  {
    while (at < size)
    {
      if (std::isspace(static_cast<unsigned char>(source[at])))
        ++at;
      else if (source.compare(at, 2, "//") == 0)
        at = std::min(source.find('\n', at), size);
      else if (source.compare(at, 2, "/*") == 0)
      {
        const std::size_t end = source.find("*/", at + 2);
        at = end == std::string_view::npos ? size : end + 2;
      }
      else
        break;
    }

    return at;
  };
  // The word at `at`, if one starts there.
  const auto wordAt = [&](std::size_t at)
  {
    std::size_t end = at;

    while (end < size && isWord(source[end]))
      ++end;

    return source.substr(at, end - at);
  };

  for (std::size_t at = 0; at < size;)
  {
    const char c = source[at];

    if (source.compare(at, 2, "//") == 0 || source.compare(at, 2, "/*") == 0)
    {
      at = skipSpace(at);
      continue;
    }

    // A string or character literal (a quote after a digit or a letter is a
    // digit separator, or a literal's prefix, which reads alike here).
    if (c == '"' || (c == '\'' && (at == 0 || !isWord(source[at - 1]))))
    {
      at = skipLiteral(source, at) + 1;
      continue;
    }

    if (!isWord(c) || (at > 0 && isWord(source[at - 1])))
    {
      ++at;
      continue;
    }

    const std::string_view word = wordAt(at);
    at += word.size();

    if (word != "enum")
      continue;

    std::size_t next = skipSpace(at);
    const std::string_view key = wordAt(next);

    if (key == "class" || key == "struct")
      next = skipSpace(next + key.size());

    // Each [[...]] up to the name, with its brackets.
    while (source.compare(next, 2, "[[") == 0)
    {
      std::size_t end = next + 2;
      int depth = 0;

      for (; end < size; ++end)
      {
        const char inside = source[end];

        if (inside == '"')
        {
          end = skipLiteral(source, end);
          continue;
        }

        if (inside == '(' || inside == '[')
          ++depth;
        else if (inside == ')' || (inside == ']' && depth > 0))
          --depth;
        else if (inside == ']' && source.compare(end, 2, "]]") == 0)
          break;
      }

      if (end >= size)
        break;

      ranges.emplace_back(
          static_cast<uint32_t>(next), static_cast<uint32_t>(end + 2));
      next = skipSpace(end + 2);
    }

    at = next;
  }

  return ranges;
}

namespace
{

// What tree-sitter reads of a text whose enum attributes are hidden: the
// text as it is, but each hidden byte a space (a line break stays one, so
// rows don't move).
struct MaskedText
{
  std::string_view source;
  std::span<const std::pair<uint32_t, uint32_t>> masks;
  std::string scratch;
};

const char* readMasked(void* payload,
                       uint32_t byte,
                       TSPoint /*position*/,
                       uint32_t* bytesRead)
{
  MaskedText& text = *static_cast<MaskedText*>(payload);

  if (byte >= text.source.size())
  {
    *bytesRead = 0;
    return "";
  }

  // The first mask that ends after `byte`.
  const auto mask = std::upper_bound(
      text.masks.begin(),
      text.masks.end(),
      byte,
      [](uint32_t at, const std::pair<uint32_t, uint32_t>& range)
      { return at < range.second; });

  if (mask == text.masks.end() || byte < mask->first)
  {
    const uint32_t end = mask == text.masks.end()
                             ? static_cast<uint32_t>(text.source.size())
                             : mask->first;
    *bytesRead = end - byte;
    return text.source.data() + byte;
  }

  text.scratch.assign(text.source.substr(byte, mask->second - byte));

  for (char& c : text.scratch)
    if (c != '\n' && c != '\r')
      c = ' ';

  *bytesRead = static_cast<uint32_t>(text.scratch.size());
  return text.scratch.data();
}

} // namespace

TSTree* parseCpp(TSParser* parser,
                 std::string_view source,
                 const TSTree* old,
                 bool* hadMasks)
{
  const std::vector<std::pair<uint32_t, uint32_t>> masks =
      enumAttributeRanges(source);
  // A tree whose text had masks, or a text with them now, isn't reused: an
  // edit away from an attribute can turn it on or off, which the old tree's
  // edits wouldn't show.
  const bool masked = !masks.empty();

  if (hadMasks)
  {
    if (*hadMasks)
      old = nullptr;

    *hadMasks = masked;
  }

  if (!masked)
    return ts_parser_parse_string(
        parser, old, source.data(), static_cast<uint32_t>(source.size()));

  MaskedText text{source, masks, {}};
  const TSInput input{&text, &readMasked, TSInputEncodingUTF8};
  return ts_parser_parse(parser, nullptr, input);
}

SourceRange rangeOf(TSNode node)
{
  const TSPoint start = ts_node_start_point(node);
  const TSPoint end = ts_node_end_point(node);
  return {start.row, start.column, end.row, end.column};
}

ParseResult parseHeader(std::string_view source,
                        const std::filesystem::path& path,
                        const TSTree* tree)
{
  // UI code (Hud.ui.h: views, previews) is the game's own, never a script
  // or a component.
  if (path.filename().string().ends_with(".ui.h") || !tree)
    return {};

  return HeaderParser(source, path).run(tree);
}

ParseResult parseHeader(std::string_view source,
                        const std::filesystem::path& path)
{
  if (path.filename().string().ends_with(".ui.h"))
    return {};

  const std::unique_ptr<TSParser, decltype(&ts_parser_delete)> parser(
      ts_parser_new(), &ts_parser_delete);
  ts_parser_set_language(parser.get(), tree_sitter_cpp());
  const std::unique_ptr<TSTree, decltype(&ts_tree_delete)> tree(
      parseCpp(parser.get(), source), &ts_tree_delete);
  return parseHeader(source, path, tree.get());
}

UiParseResult parseUiHeader(std::string_view source,
                            const std::filesystem::path& path)
{
  return UiHeaderParser(source, path).run();
}

std::vector<Diagnostic> checkNames(const std::vector<TypeModel>& types,
                                   const std::vector<TypeDeclaration>& enums)
{
  std::vector<Diagnostic> diagnostics;
  std::map<std::string_view, const TypeModel*, std::less<>> first;

  std::vector<std::string> names;
  names.reserve(types.size());

  for (const TypeModel& type : types)
    names.push_back(registeredName(type));

  for (std::size_t i = 0; i < types.size(); ++i)
  {
    const TypeModel& type = types[i];
    const auto [it, added] = first.emplace(names[i], &type);

    if (added)
      continue;

    const unsigned row = type.line > 0 ? type.line - 1 : 0;
    diagnostics.push_back({RuleId::DuplicateType,
                           type.header,
                           {row, 0, row, 0},
                           "More than one type is named " + names[i] +
                               ", here and in " + it->second->header.string() +
                               ". Give each type a name of its own."});
  }

  std::map<std::string_view, const TypeDeclaration*, std::less<>> firstEnum;

  for (const TypeDeclaration& declaration : enums)
  {
    const auto [it, added] = firstEnum.emplace(declaration.name, &declaration);

    if (added)
      continue;

    diagnostics.push_back(
        {RuleId::DuplicateType,
         declaration.header,
         declaration.nameRange,
         "More than one enum is named " + declaration.name + ", here (" +
             declaration.qualifiedName + ") and in " +
             it->second->header.string() + " (" + it->second->qualifiedName +
             "). Registered names leave namespaces out, so saved values "
             "could be read as the other's: rename one, or nest it in a "
             "class."});
  }

  return diagnostics;
}

} // namespace sfs::codegen
