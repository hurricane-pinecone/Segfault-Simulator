// The entity API rules: has-then-get, is-alive, row-lookup, filter-in-loop,
// unused-row-entity, row-component-copy, mutable-read, reverse-scan,
// ancestor-search, descendant-search, setup-in-constructor and
// component-pointer. Each looks around a site the walk found (a hasComponent,
// isAlive, getComponent or sceneData call, a range-for, for or while loop, a
// constructor) once the walk is done, and fixes what it can
// rewrite exactly. A fix that can't be made safely is left out and the
// warning stands.

#include "document.h"
#include "lints.h"
#include "lintSupport.h"
#include "projectIndex.h"
#include "sfs/codegen/model.h"
#include "sfs/codegen/parser.h"
#include "sfs/codegen/rules.h"

#include <tree_sitter/api.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace sfs::lsp::lint
{

using codegen::RuleId;
using codegen::TextEdit;
using Kind = Linter::Kind;

namespace
{

// C++'s keywords and alternative tokens: a binding name made from a type
// can't be one.
constexpr std::array<std::string_view, 92> KEYWORDS = {
    "alignas",       "alignof",     "and",
    "and_eq",        "asm",         "auto",
    "bitand",        "bitor",       "bool",
    "break",         "case",        "catch",
    "char",          "char8_t",     "char16_t",
    "char32_t",      "class",       "compl",
    "concept",       "const",       "consteval",
    "constexpr",     "constinit",   "const_cast",
    "continue",      "co_await",    "co_return",
    "co_yield",      "decltype",    "default",
    "delete",        "do",          "double",
    "dynamic_cast",  "else",        "enum",
    "explicit",      "export",      "extern",
    "false",         "float",       "for",
    "friend",        "goto",        "if",
    "inline",        "int",         "long",
    "mutable",       "namespace",   "new",
    "noexcept",      "not",         "not_eq",
    "nullptr",       "operator",    "or",
    "or_eq",         "private",     "protected",
    "public",        "register",    "reinterpret_cast",
    "requires",      "return",      "short",
    "signed",        "sizeof",      "static",
    "static_assert", "static_cast", "struct",
    "switch",        "template",    "this",
    "thread_local",  "throw",       "true",
    "try",           "typedef",     "typeid",
    "typename",      "union",       "unsigned",
    "using",         "virtual",     "void",
    "volatile",      "wchar_t",     "while",
    "xor",           "xor_eq"};

// The members of std's containers and strings that only read their object,
// for mutable-read: called on a component's member, they read the component.
constexpr std::array<std::string_view, 5> READING_MEMBERS = {"contains",
                                                             "count",
                                                             "empty",
                                                             "length",
                                                             "size"};

// Functions of std and glm that only read their arguments (by value or by
// const reference), for mutable-read.
constexpr std::array<std::string_view, 25> READING_FUNCTIONS = {
    "glm::cross",    "glm::degrees", "glm::distance",  "glm::dot",
    "glm::length",   "glm::length2", "glm::normalize", "glm::radians",
    "std::abs",      "std::atan2",   "std::ceil",      "std::clamp",
    "std::cos",      "std::fabs",    "std::floor",     "std::isfinite",
    "std::isnan",    "std::lerp",    "std::max",       "std::min",
    "std::pow",      "std::round",   "std::sin",       "std::sqrt",
    "std::to_string"};

// SFS's query groups and lists, for how a file spells them.
constexpr std::array<std::string_view, 4> SFS_GROUPS = {"Any",
                                                        "With",
                                                        "Excluding",
                                                        "Query"};

template <std::size_t N>
bool listedIn(const std::array<std::string_view, N>& list,
              std::string_view name)
{
  return std::find(list.begin(), list.end(), name) != list.end();
}

// `name` in lower camel case: "UIWidget" gives "uiWidget", "Door" "door".
std::string lowerCamel(std::string_view name)
{
  std::string out(name);
  std::size_t upper = 0;

  while (upper < out.size() && out[upper] >= 'A' && out[upper] <= 'Z')
    ++upper;

  // Keep the last capital of a run that starts the next word: UIWidget.
  const bool word =
      upper > 1 && upper < out.size() && out[upper] >= 'a' && out[upper] <= 'z';

  for (std::size_t i = 0; i < (word ? upper - 1 : upper); ++i)
    out[i] = static_cast<char>(out[i] - 'A' + 'a');

  return out;
}

// Whether `text` has `word` as a whole word: not part of a longer name.
bool mentionsWord(std::string_view text, std::string_view word)
{
  const auto inName = [](char c)
  { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };

  for (std::size_t at = text.find(word); at != std::string_view::npos;
       at = text.find(word, at + 1))
    if ((at == 0 || !inName(text[at - 1])) &&
        (at + word.size() == text.size() || !inName(text[at + word.size()])))
      return true;

  return false;
}

// A spelling without a leading `const` (a query term's `const T` is T).
std::string_view unconst(std::string_view spelled)
{
  spelled = trimmed(spelled);
  return spelled.starts_with("const ") ? trimmed(spelled.substr(6)) : spelled;
}

// The name a component's binding gets from its type: its last identifier, in
// lower camel case, without "Component" (sfs::TransformComponent and
// `const sfs::TransformComponent` give "transform"). Empty when that isn't a
// usable name.
std::string nameFor(std::string_view type)
{
  std::string_view plain = unconst(type);

  if (const std::size_t open = plain.find('<'); open != std::string_view::npos)
    plain = plain.substr(0, open);

  plain = lastName(plain);

  if (plain.size() > 9 && plain.ends_with("Component"))
    plain.remove_suffix(9);

  if (plain.empty())
    return {};

  for (const char c : plain)
    if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9')))
      return {};

  std::string name = lowerCamel(plain);
  return listedIn(KEYWORDS, name) ? std::string() : name;
}

// A file's text with its line starts, to turn byte offsets into the points
// edits are written in.
struct Lines
{
  std::string_view text;
  std::vector<uint32_t> starts;

  void set(std::string_view source)
  {
    text = source;
    starts = countLines(source);
  }

  TSPoint point(uint32_t byte) const
  {
    const auto after = std::upper_bound(starts.begin(), starts.end(), byte);
    const auto row = static_cast<uint32_t>(after - starts.begin() - 1);
    return {row, byte - starts[row]};
  }

  uint32_t lineStart(uint32_t byte) const { return starts[point(byte).row]; }

  // The start of the line after `byte`'s, or the end of the text.
  uint32_t nextLine(uint32_t byte) const
  {
    const uint32_t row = point(byte).row;
    return row + 1 < starts.size() ? starts[row + 1]
                                   : static_cast<uint32_t>(text.size());
  }

  // The whitespace that starts `byte`'s line.
  std::string_view indentOf(uint32_t byte) const
  {
    const uint32_t start = lineStart(byte);
    uint32_t end = start;

    while (end < text.size() && (text[end] == ' ' || text[end] == '\t'))
      ++end;

    return text.substr(start, end - start);
  }

  // Whether only whitespace is between the line's start and `byte`.
  bool startsLine(uint32_t byte) const
  {
    for (uint32_t i = lineStart(byte); i < byte; ++i)
      if (text[i] != ' ' && text[i] != '\t')
        return false;

    return true;
  }

  // Whether only whitespace is between `byte` and the line's end.
  bool endsLine(uint32_t byte) const
  {
    for (uint32_t i = byte; i < text.size() && text[i] != '\n'; ++i)
      if (text[i] != ' ' && text[i] != '\t' && text[i] != '\r')
        return false;

    return true;
  }

  TextEdit edit(uint32_t from,
                uint32_t to,
                std::string replacement,
                const std::filesystem::path& file = {}) const
  {
    const TSPoint a = point(from);
    const TSPoint b = point(to);
    return {{a.row, a.column, b.row, b.column}, std::move(replacement), file};
  }
};

// `text` re-indented: the common indentation of its lines replaced by
// `indent`, each line ending in a line break.
std::string reindent(std::string_view text, std::string_view indent)
{
  std::vector<std::string_view> lines;

  for (std::size_t start = 0; start <= text.size();)
  {
    std::size_t end = text.find('\n', start);

    if (end == std::string_view::npos)
      end = text.size();

    std::string_view line = text.substr(start, end - start);

    if (line.ends_with('\r'))
      line.remove_suffix(1);

    lines.push_back(line);
    start = end + 1;
  }

  while (!lines.empty() && trimmed(lines.back()).empty())
    lines.pop_back();

  std::size_t common = std::string_view::npos;

  for (const std::string_view line : lines)
  {
    if (trimmed(line).empty())
      continue;

    const std::size_t lead = line.find_first_not_of(" \t");
    common = std::min(common, lead);
  }

  if (common == std::string_view::npos)
    common = 0;

  std::string out;

  for (const std::string_view line : lines)
  {
    if (!trimmed(line).empty())
    {
      out += indent;
      out += line.substr(std::min(common, line.size()));
    }

    out += '\n';
  }

  return out;
}

// A getComponent<T>() or hasComponent<T>() call: `E.f<T>()`, or the
// registry's `R->f<T>(E)`.
struct Lookup
{
  TSNode call{};
  TSNode name{};     // the called name's node
  TSNode type{};     // T
  TSNode entity{};   // E
  TSNode registry{}; // R in the registry's form, else null
};

struct Rules
{
  LintFile& f;
  Lines lines; // the file's, made when a fix needs them
  bool linesReady = false;

  explicit Rules(LintFile& file) : f(file) {}

  // ------------------------------------------------------------- helpers

  Kind kind(TSNode node) const { return f.kind(node); }
  std::string_view text(TSNode node) const { return f.text(node); }
  static TSNode field(TSNode node, std::string_view name)
  {
    return LintFile::field(node, name);
  }
  const Lines& fileLines()
  {
    if (!linesReady)
    {
      lines.set(f.source);
      linesReady = true;
    }

    return lines;
  }

  TextEdit replace(TSNode node, std::string replacement)
  {
    return fileLines().edit(start(node), end(node), std::move(replacement));
  }

  // The unnamed operator token of a field or pointer expression ("." / "->").
  TSNode operatorOf(TSNode node) const
  {
    const TSNode op = field(node, "operator");

    if (!ts_node_is_null(op))
      return op;

    const uint32_t count = childCountOf(node);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = nthChild(node, i);

      if (!ts_node_is_named(child))
        return child;
    }

    return {};
  }

  // `node` without the parentheses around it.
  TSNode unparenthesised(TSNode node) const
  {
    while (kind(node) == Kind::ParenthesizedExpression && namedCount(node) == 1)
      node = namedChild(node, 0);

    return node;
  }

  // `node`'s parent, past the parentheses around `node`.
  TSNode outerParent(TSNode& node) const
  {
    TSNode up = parent(node);

    while (kind(up) == Kind::ParenthesizedExpression)
    {
      node = up;
      up = parent(up);
    }

    return up;
  }

  bool isBinary(TSNode node, std::string_view op) const
  {
    return kind(node) == Kind::BinaryExpression &&
           text(field(node, "operator")) == op;
  }

  bool isNot(TSNode node) const
  {
    return kind(node) == Kind::UnaryExpression &&
           text(field(node, "operator")) == "!";
  }

  // The operands of a chain of `op` (a && b && c), left to right, through
  // parentheses.
  void operands(TSNode node, std::string_view op, std::vector<TSNode>& out)
  {
    const TSNode inner = unparenthesised(node);

    if (isBinary(inner, op))
    {
      operands(field(inner, "left"), op, out);
      operands(field(inner, "right"), op, out);
    }
    else
      out.push_back(node);
  }

  // An identifier, `this`, or a chain of fields of one (`door.handle`,
  // `this->m_x`, `door->open`): an entity expression that names the same
  // handle each time it's read.
  bool plainChain(TSNode node) const
  {
    switch (kind(node))
    {
    case Kind::Identifier:
    case Kind::This:
      return true;
    case Kind::FieldExpression:
      return kind(field(node, "field")) == Kind::FieldIdentifier &&
             plainChain(field(node, "argument"));
    default:
      return false;
    }
  }

  // The identifier a plain chain starts with ("door" of door.handle), or
  // empty for `this`.
  std::string_view rootOf(TSNode node) const
  {
    while (kind(node) == Kind::FieldExpression)
      node = field(node, "argument");

    return kind(node) == Kind::Identifier ? text(node) : std::string_view{};
  }

  bool lookupOf(TSNode call, Lookup& out) const
  {
    TSNode function = field(call, "function");

    if (kind(function) != Kind::FieldExpression)
      return false;

    const TSNode method = field(function, "field");

    if (kind(method) != Kind::TemplateMethod)
      return false;

    const TSNode templateArguments = field(method, "arguments");

    if (namedCount(templateArguments) != 1)
      return false;

    out.call = call;
    out.name = field(method, "name");
    out.type = namedChild(templateArguments, 0);
    const TSNode arguments = field(call, "arguments");
    const uint32_t count = namedCount(arguments);
    const TSNode receiver = field(function, "argument");

    if (count == 0)
    {
      out.entity = receiver;
      out.registry = TSNode{};
    }
    else if (count == 1)
    {
      out.entity = namedChild(arguments, 0);
      out.registry = receiver;
    }
    else
      return false;

    return plainChain(out.entity);
  }

  // Whether two lookups are of one component on one handle, written alike.
  bool sameLookup(const Lookup& a, const Lookup& b) const
  {
    return ts_node_is_null(a.registry) == ts_node_is_null(b.registry) &&
           sameSpelling(text(a.entity), text(b.entity)) &&
           sameSpelling(text(a.type), text(b.type)) &&
           (ts_node_is_null(a.registry) ||
            sameSpelling(text(a.registry), text(b.registry)));
  }

  // `has`'s call with getComponent in place of hasComponent.
  std::string getText(const Lookup& has) const
  {
    std::string out(
        f.source.substr(start(has.call), start(has.name) - start(has.call)));
    out += "getComponent";
    out += f.source.substr(end(has.name), end(has.call) - end(has.name));
    return out;
  }

  // ---------------------------------------------------- names and scopes

  // Whether `node` is the name a declarator declares.
  bool declaresHere(TSNode node) const
  {
    const TSNode up = parent(node);

    switch (kind(up))
    {
    case Kind::ReferenceDeclarator:
    case Kind::PointerDeclarator:
    case Kind::StructuredBindingDeclarator:
      return true;
    case Kind::InitDeclarator:
    case Kind::Declaration:
    case Kind::ParameterDeclaration:
    case Kind::OptionalParameterDeclaration:
    case Kind::ForRangeLoop:
      return same(field(up, "declarator"), node);
    case Kind::LambdaCaptureInitializer:
      return same(field(up, "left"), node);
    default:
      return false;
    }
  }

  // The scope a declared name lives in: its block, loop, condition, lambda or
  // function.
  TSNode scopeOfDeclaration(TSNode name) const
  {
    for (TSNode up = parent(name); !ts_node_is_null(up); up = parent(up))
      switch (kind(up))
      {
      case Kind::CompoundStatement:
      case Kind::ForRangeLoop:
      case Kind::ForStatement:
      case Kind::LambdaExpression:
      case Kind::IfStatement:
      case Kind::WhileStatement:
      case Kind::SwitchStatement:
      case Kind::CatchClause:
      case Kind::FunctionDefinition:
      case Kind::FieldDeclarationList:
      case Kind::TranslationUnit:
        return up;
      default:
        break;
      }

    return {};
  }

  // Whether a declaration-like node declares `name`.
  bool declares(TSNode node, std::string_view name) const
  {
    switch (kind(node))
    {
    case Kind::Declaration:
    case Kind::FieldDeclaration:
    case Kind::ParameterDeclaration:
    case Kind::OptionalParameterDeclaration:
    {
      const uint32_t count = namedCount(node);

      for (uint32_t i = 0; i < count; ++i)
      {
        const char* fieldName = ts_node_field_name_for_named_child(node, i);

        if (!fieldName || std::strcmp(fieldName, "declarator") != 0)
          continue;

        const TSNode declarator = namedChild(node, i);

        if (kind(declarator) == Kind::StructuredBindingDeclarator
                ? unpacks(declarator, name)
                : f.declaredName(declarator) == name)
          return true;
      }

      return false;
    }
    case Kind::InitStatement:
    case Kind::ConditionClause:
    {
      const uint32_t count = namedCount(node);

      for (uint32_t i = 0; i < count; ++i)
        if (declares(namedChild(node, i), name))
          return true;

      return false;
    }
    default:
      return false;
    }
  }

  // Whether a structured binding declarator binds `name`.
  bool unpacks(TSNode declarator, std::string_view name) const
  {
    if (kind(declarator) != Kind::StructuredBindingDeclarator)
      return false;

    const uint32_t names = namedCount(declarator);

    for (uint32_t n = 0; n < names; ++n)
      if (text(namedChild(declarator, n)) == name)
        return true;

    return false;
  }

  // The declaration in a condition or init-statement that declares `name`.
  TSNode declaringIn(TSNode clause, std::string_view name) const
  {
    if (kind(clause) != Kind::InitStatement &&
        kind(clause) != Kind::ConditionClause)
      return clause;

    const uint32_t count = namedCount(clause);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = namedChild(clause, i);

      if (declares(child, name))
        return declaringIn(child, name);
    }

    return clause;
  }

  // The parameter of a list that declares `name`, or null.
  TSNode parameterNamed(TSNode parameters, std::string_view name) const
  {
    const uint32_t count =
        ts_node_is_null(parameters) ? 0 : namedCount(parameters);

    for (uint32_t i = 0; i < count; ++i)
      if (declares(namedChild(parameters, i), name))
        return namedChild(parameters, i);

    return {};
  }

  // The parameter list of a function definition, or null.
  TSNode parametersOf(TSNode function) const
  {
    return field(functionDeclarator(function), "parameters");
  }

  // The field declaration of `name` in a class body, or null.
  TSNode fieldOf(TSNode classNode, std::string_view name) const
  {
    const TSNode body = field(classNode, "body");
    const uint32_t count = ts_node_is_null(body) ? 0 : namedCount(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode member = namedChild(body, i);

      if (kind(member) == Kind::FieldDeclaration && declares(member, name))
        return member;
    }

    return {};
  }

  /*
   * The node declaring `name` that's visible at `at`: a declaration earlier
   * in an enclosing block, a loop's or condition's variable, a lambda's or
   * function's parameter, or a field of the enclosing class written in this
   * file. Null when there's none.
   */
  TSNode declarationOf(TSNode at, std::string_view name) const
  {
    TSNode child = at;

    for (TSNode up = parent(at); !ts_node_is_null(up);
         child = up, up = parent(up))
    {
      switch (kind(up))
      {
      case Kind::CompoundStatement:
      {
        const uint32_t count = namedCount(up);

        for (uint32_t i = 0; i < count; ++i)
        {
          const TSNode statement = namedChild(up, i);

          if (start(statement) >= start(child))
            break;

          if (declares(statement, name))
            return statement;
        }

        break;
      }
      case Kind::ForRangeLoop:
        if (same(child, field(up, "body")) &&
            (f.declaredName(field(up, "declarator")) == name ||
             unpacks(field(up, "declarator"), name)))
          return up;

        break;
      case Kind::ForStatement:
      {
        const TSNode initializer = field(up, "initializer");

        if (!same(child, initializer) && declares(initializer, name))
          return declaringIn(initializer, name);

        break;
      }
      case Kind::IfStatement:
      case Kind::WhileStatement:
      case Kind::SwitchStatement:
      {
        const TSNode condition = field(up, "condition");

        if (!same(child, condition) && declares(condition, name))
          return declaringIn(condition, name);

        break;
      }
      case Kind::ConditionClause:
      {
        const TSNode initializer = field(up, "initializer");

        if (!same(child, initializer) && declares(initializer, name))
          return declaringIn(initializer, name);

        break;
      }
      case Kind::LambdaExpression:
        if (const TSNode parameter = parameterNamed(
                field(field(up, "declarator"), "parameters"), name);
            !ts_node_is_null(parameter))
          return parameter;

        break;
      case Kind::CatchClause:
        if (const TSNode parameter =
                parameterNamed(field(up, "parameters"), name);
            !ts_node_is_null(parameter))
          return parameter;

        break;
      case Kind::FunctionDefinition:
      {
        if (const TSNode parameter = parameterNamed(parametersOf(up), name);
            !ts_node_is_null(parameter))
          return parameter;

        // An out-of-line method sees its class's fields.
        if (const FileClass* owner = f.fileClass(f.ownerAt(child)))
          if (const TSNode member = fieldOf(owner->node, name);
              !ts_node_is_null(member))
            return member;

        break;
      }
      case Kind::FieldDeclarationList:
      {
        const TSNode member = fieldOf(parent(up), name);

        if (!ts_node_is_null(member))
          return member;

        break;
      }
      default:
        break;
      }
    }

    return {};
  }

  // The type node of a declaration-like node (its `type` field), or null.
  TSNode typeOf(TSNode declaration) const { return field(declaration, "type"); }

  // Whether `scope` mentions the identifier `name` from the byte `from` on,
  // outside `skip` (which may be null).
  bool mentions(TSNode scope,
                std::string_view name,
                TSNode skip = TSNode{},
                uint32_t from = 0) const
  {
    bool found = false;
    walkTree(scope,
             [&](TSNode node)
             {
               if (same(node, skip) || end(node) <= from)
                 return Next::Skip;

               found = kind(node) == Kind::Identifier && start(node) >= from &&
                       text(node) == name;
               return found ? Next::Stop : Next::Descend;
             });
    return found;
  }

  // Whether `node` is inside a lambda that's inside `outer`.
  bool inLambdaWithin(TSNode node, TSNode outer) const
  {
    for (TSNode up = parent(node); !ts_node_is_null(up) && !same(up, outer);
         up = parent(up))
      if (kind(up) == Kind::LambdaExpression)
        return true;

    return false;
  }

  // Whether `node` is where a component being removed can still be looked
  // up but hasComponent() already says no: onEntityRemoved() of a system, an
  // observe() removed callback, or what runs as an excluded component goes
  // (an observe() added callback of terms with an Excluding<...>, or
  // onEntityAdded() of a system registering one).
  bool inRemovalHook(TSNode node)
  {
    for (TSNode up = parent(node); !ts_node_is_null(up); up = parent(up))
    {
      if (kind(up) == Kind::LambdaExpression)
      {
        const TSNode arguments = parent(up);
        TSNode templateArguments;

        if (kind(arguments) == Kind::ArgumentList &&
            f.calleeName(parent(arguments), templateArguments) == "observe" &&
            (same(namedChild(arguments, 1), up) ||
             (same(namedChild(arguments, 0), up) &&
              excludes(templateArguments, up, f.ownerAt(up)))))
          return true;
      }

      if (kind(up) != Kind::FunctionDefinition)
        continue;

      TSNode name = memberName(up);

      while (kind(name) == Kind::QualifiedIdentifier)
        name = field(name, "name");

      if (text(name) != "onEntityAdded")
        return text(name) == "onEntityRemoved";

      const std::string_view owner = f.ownerAt(up);
      m_registered.clear();
      m_registeredBound.clear();
      m_excludedScratch.clear();

      if (!registeredOf(owner, up, m_registered))
        return false;

      for (const std::string_view term : m_registered)
        boundTerms(
            up, owner, term, m_registeredBound, m_excludedScratch, nullptr);

      return !m_excludedScratch.empty();
    }

    return false;
  }

  // Whether a template argument list excludes a component (an
  // Excluding<...>, aliases expanded).
  bool excludes(TSNode templateArguments, TSNode at, std::string_view owner)
  {
    m_registeredBound.clear();
    m_excludedScratch.clear();

    for (uint32_t i = 0; i < namedCount(templateArguments); ++i)
      boundTerms(at,
                 owner,
                 text(namedChild(templateArguments, i)),
                 m_registeredBound,
                 m_excludedScratch,
                 nullptr);

    return !m_excludedScratch.empty();
  }

  // Whether `entity` (a plain chain) may name another handle somewhere in
  // `scope` between the bytes `from` and `to`: assigned, or its first name
  // declared again.
  bool changedBetween(TSNode entity, TSNode scope, uint32_t from, uint32_t to)
  {
    const std::string_view root = rootOf(entity);
    bool changed = false;
    walkTree(
        scope,
        [&](TSNode node)
        {
          if (end(node) <= from || start(node) >= to)
            return Next::Skip;

          const Kind k = kind(node);
          const TSNode updated =
              k == Kind::UpdateExpression ? field(node, "argument") : TSNode{};
          const TSNode changes =
              k == Kind::AssignmentExpression ? field(node, "left") : updated;
          changed =
              (!ts_node_is_null(changes) &&
               (sameSpelling(text(changes), text(entity)) ||
                (!root.empty() && text(changes) == root))) ||
              (!root.empty() && k == Kind::Identifier && start(node) >= from &&
               text(node) == root && declaresHere(node));
          return changed ? Next::Stop : Next::Descend;
        });
    return changed;
  }

  // The function, lambda or file a node is in.
  TSNode functionOf(TSNode node) const
  {
    for (TSNode up = parent(node); !ts_node_is_null(up); up = parent(up))
      if (kind(up) == Kind::FunctionDefinition ||
          kind(up) == Kind::LambdaExpression)
        return up;

    return {};
  }

  // ------------------------------------------------------ rewriting uses

  // Whether `call` initialises a pointer: `T* x = call`, or a condition's
  // `if (T* x = call)`.
  bool initialisesPointer(TSNode call) const
  {
    const TSNode up = parent(call);

    if ((kind(up) != Kind::InitDeclarator && kind(up) != Kind::Declaration) ||
        !same(field(up, "value"), call))
      return false;

    return kind(field(up, "declarator")) == Kind::PointerDeclarator;
  }

  // Whether a replacement of `node` must be parenthesised to keep binding
  // first: it's the object of a postfix expression.
  bool postfixObject(TSNode node) const
  {
    const TSNode up = parent(node);

    switch (kind(up))
    {
    case Kind::SubscriptExpression:
      return same(field(up, "argument"), node);
    case Kind::CallExpression:
      return same(field(up, "function"), node);
    case Kind::FieldExpression:
      return same(field(up, "argument"), node);
    case Kind::UpdateExpression:
      return true;
    default:
      return false;
    }
  }

  /*
   * The edits that make a lookup read through `name` instead: a pointer to
   * its component (`pointer`), or a reference to it. The lookup is read as
   * the old reference (`.f`, `&`, a value) or as a pointer already (`->f`,
   * `*`, a pointer's initialiser).
   */
  void readThrough(TSNode call,
                   std::string_view name,
                   bool pointer,
                   std::vector<TextEdit>& edits)
  {
    const std::string n(name);
    const TSNode up = parent(call);

    if (kind(up) == Kind::FieldExpression && same(field(up, "argument"), call))
    {
      const TSNode op = operatorOf(up);
      const bool arrow = text(op) == "->";

      if (arrow == pointer)
        edits.push_back(replace(call, n));
      else
        edits.push_back(
            fileLines().edit(start(call), end(op), n + (pointer ? "->" : ".")));

      return;
    }

    if (kind(up) == Kind::PointerExpression &&
        same(field(up, "argument"), call))
    {
      const bool address = text(field(up, "operator")) == "&";

      if (address)
        edits.push_back(replace(up, pointer ? n : "&" + n));
      else
        edits.push_back(replace(up, pointer ? "*" + n : n));

      return;
    }

    if (initialisesPointer(call))
    {
      edits.push_back(replace(call, pointer ? n : "&" + n));
      return;
    }

    if (!pointer)
      edits.push_back(replace(call, n));
    else if (postfixObject(call))
      edits.push_back(replace(call, "(*" + n + ")"));
    else
      edits.push_back(replace(call, "*" + n));
  }

  // The edit that makes one use of a reference variable read through it as a
  // pointer.
  void pointerUse(TSNode use, std::vector<TextEdit>& edits)
  {
    const std::string name(text(use));
    const TSNode up = parent(use);

    if (kind(up) == Kind::FieldExpression && same(field(up, "argument"), use))
    {
      const TSNode op = operatorOf(up);

      if (text(op) == ".")
        edits.push_back(replace(op, "->"));
      else
        edits.push_back(replace(use, "(*" + name + ")"));

      return;
    }

    if (kind(up) == Kind::PointerExpression &&
        text(field(up, "operator")) == "&")
    {
      edits.push_back(replace(up, name));
      return;
    }

    edits.push_back(
        replace(use, postfixObject(use) ? "(*" + name + ")" : "*" + name));
  }

  // Whether a lambda between `node` and `scope` captures by copy everything
  // it uses (`[=]`).
  bool copiesByDefault(TSNode node, TSNode scope) const
  {
    for (TSNode up = parent(node); !ts_node_is_null(up) && !same(up, scope);
         up = parent(up))
    {
      if (kind(up) != Kind::LambdaExpression)
        continue;

      const TSNode captures = field(up, "captures");
      const uint32_t count =
          ts_node_is_null(captures) ? 0 : namedCount(captures);

      for (uint32_t i = 0; i < count; ++i)
      {
        const TSNode capture = namedChild(captures, i);

        if (kind(capture) == Kind::LambdaDefaultCapture &&
            trimmed(text(capture)) == "=")
          return true;
      }
    }

    return false;
  }

  /*
   * The edits that turn a reference variable `name` into a pointer, at each
   * of its uses in `scope` after the byte `from` that its declaration still
   * reaches. False when a lambda captures it by copy: a pointer copied there
   * wouldn't copy the component.
   */
  bool pointerUses(TSNode scope,
                   uint32_t from,
                   std::string_view name,
                   std::vector<TextEdit>& edits)
  {
    std::vector<uint32_t> shadows; // where a redeclaration's scope ends
    bool ok = true;
    walkTree(
        scope,
        [&](TSNode node)
        {
          while (!shadows.empty() && start(node) >= shadows.back())
            shadows.pop_back();

          if (end(node) <= from)
            return Next::Skip;

          if (start(node) < from || kind(node) != Kind::Identifier ||
              text(node) != name)
            return Next::Descend;

          const TSNode up = parent(node);

          if (declaresHere(node))
          {
            const TSNode inner = scopeOfDeclaration(node);

            if (!ts_node_is_null(inner))
              shadows.push_back(end(inner));
          }
          else if (!shadows.empty() || kind(up) == Kind::QualifiedIdentifier)
          {
          }
          else if (kind(up) == Kind::LambdaCaptureSpecifier)
          {
            const TSNode before = prevToken(node);
            ok = !ts_node_is_null(before) && text(before) == "&";
          }
          else if (copiesByDefault(node, scope))
            ok = false;
          else
            pointerUse(node, edits);

          return ok ? Next::Descend : Next::Stop;
        });
    return ok;
  }

  // The scope a block-level declaration's name reaches to the end of: its
  // block, or the statement whose init-statement or condition it's in.
  TSNode scopeOfStatement(TSNode declaration) const
  {
    TSNode up = parent(declaration);

    while (kind(up) == Kind::InitStatement || kind(up) == Kind::ConditionClause)
      up = parent(up);

    return up;
  }

  // The edit removing a statement: its whole lines when nothing else is on
  // them, else just its text.
  TextEdit removeStatement(TSNode statement)
  {
    const Lines& text = fileLines();
    const uint32_t from = start(statement);
    const uint32_t to = end(statement);

    if (text.startsLine(from) && text.endsLine(to))
      return text.edit(text.lineStart(from), text.nextLine(to), {});

    uint32_t after = to;

    while (after < f.source.size() && f.source[after] == ' ')
      ++after;

    return text.edit(from, after, {});
  }

  // For `T& x = <call>;`, a declaration of one reference bound to the call:
  // the declaration, else null.
  TSNode boundDeclaration(TSNode call) const
  {
    const TSNode init = parent(call);

    if (kind(init) != Kind::InitDeclarator || !same(field(init, "value"), call))
      return {};

    const TSNode declarator = field(init, "declarator");

    if (kind(declarator) != Kind::ReferenceDeclarator ||
        text(declarator).starts_with("&&"))
      return {};

    const TSNode declaration = parent(init);

    if (kind(declaration) != Kind::Declaration)
      return {};

    return declaratorCount(declaration) == 1 ? declaration : TSNode{};
  }

  // Whether a declaration's type is const (`const T&`, `const auto&`).
  bool constType(TSNode declaration) const
  {
    const uint32_t count = namedCount(declaration);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = namedChild(declaration, i);

      if (std::strcmp(typeName(child), "type_qualifier") == 0 &&
          text(child) == "const")
        return true;
    }

    return false;
  }

  // -------------------------------------------------------------- is-alive

  // Whether a declaration-like node declares an SFS Entity.
  bool entityTyped(TSNode declaration, TSNode at) const
  {
    const TSNode type = typeOf(declaration);
    return !ts_node_is_null(type) && f.isSfsNameAt(at, text(type), "Entity");
  }

  // Whether `receiver` is known to be an sfs::Entity: a variable declared so
  // in scope, or a field declared so in one of the file's classes.
  bool knownEntity(TSNode receiver) const
  {
    if (kind(receiver) == Kind::Identifier)
    {
      const TSNode declaration = declarationOf(receiver, text(receiver));

      if (!ts_node_is_null(declaration))
        return entityTyped(declaration, receiver);
    }

    const std::string_view named = kind(receiver) == Kind::Identifier
                                       ? text(receiver)
                                       : std::string_view{};
    const std::string_view name = kind(receiver) == Kind::FieldExpression
                                      ? text(field(receiver, "field"))
                                      : named;

    if (name.empty())
      return false;

    for (const FileClass& owner : f.fileClasses)
      if (const TSNode member = fieldOf(owner.node, name);
          !ts_node_is_null(member))
        return entityTyped(member, receiver);

    return false;
  }

  void isAlive(TSNode call)
  {
    const TSNode function = field(call, "function");

    if (kind(function) != Kind::FieldExpression)
      return;

    const TSNode name = field(function, "field");
    const TSNode receiver = field(function, "argument");
    const TSNode arguments = field(call, "arguments");
    const uint32_t count = namedCount(arguments);
    const std::string message =
        "Entity::isAlive() is gone, because a handle is now valid only while "
        "its entity lives. Use isValid(), or test the handle itself with "
        "if (entity).";

    if (count == 1)
    {
      // The registry's isAlive(entity).
      std::string_view spelled = trimmed(text(receiver));

      if (!spelled.ends_with("registry") && !spelled.ends_with("Registry") &&
          !spelled.ends_with("scene()"))
        return;

      f.report(RuleId::IsAlive,
               call,
               message,
               "Change to isValid()",
               {replace(name, "isValid")});
      return;
    }

    if (count != 0)
      return;

    // Paired with isValid() on the same handle: the pair goes to one test.
    TSNode test = call;
    const bool negated = isNot(parent(call));

    if (negated)
      test = parent(call);

    TSNode outer = test;
    const TSNode up = outerParent(outer);

    if (isBinary(up, negated ? "||" : "&&") && same(field(up, "right"), outer))
    {
      std::vector<TSNode> before;
      operands(field(up, "left"), negated ? "||" : "&&", before);
      TSNode valid = unparenthesised(before.back());

      if (negated && isNot(valid))
        valid = field(valid, "argument");
      else if (negated)
        valid = TSNode{};

      TSNode validArguments;

      if (!ts_node_is_null(valid) && kind(valid) == Kind::CallExpression &&
          f.calleeName(valid, validArguments) == "isValid" &&
          namedCount(field(valid, "arguments")) == 0 &&
          sameSpelling(text(f.receiverOf(valid)), text(receiver)))
      {
        f.report(RuleId::IsAlive,
                 call,
                 message,
                 negated ? "Drop the || !isAlive()" : "Drop the && isAlive()",
                 {fileLines().edit(end(before.back()), end(outer), {})});
        return;
      }
    }

    // `X.isValid() && !X.isAlive()` asks whether a handle that was an entity
    // is dead; renamed alone it would never hold. The validity test becomes
    // `X != sfs::Entity{}`. (And `!X.isValid() || X.isAlive()`, its negation.)
    const std::string spelled = tidy(text(receiver));

    if (const TSNode validity = validityBefore(outer, receiver, negated);
        !ts_node_is_null(validity))
    {
      f.report(
          RuleId::IsAlive,
          call,
          message,
          "Test against sfs::Entity{} and isValid()",
          {replace(validity,
                   spelled + (negated ? " != " : " == ") + "sfs::Entity{}"),
           replace(name, "isValid")});
      return;
    }

    if (negated && validityGuards(call, receiver))
    {
      // Under an earlier validity test the renamed test would never hold, and
      // that test may need to become `X != sfs::Entity{}`: a hand fix.
      f.report(RuleId::IsAlive,
               call,
               "Entity::isAlive() is gone, and here it follows " + spelled +
                   ".isValid(), so it asks whether a handle that was an "
                   "entity is dead. Write " +
                   spelled + " != sfs::Entity{} && !" + spelled +
                   ".isValid(), and check what the earlier test means now.");
      return;
    }

    if (!knownEntity(receiver))
      return;

    f.report(RuleId::IsAlive,
             call,
             message,
             "Change to isValid()",
             {replace(name, "isValid")});
  }

  // Whether `node` is `X.isValid()` (or with `negated`, `!X.isValid()`) for
  // the handle `receiver`.
  bool isValidOf(TSNode node, TSNode receiver, bool negated) const
  {
    node = unparenthesised(node);

    if (negated)
    {
      if (!isNot(node))
        return false;

      node = unparenthesised(field(node, "argument"));
    }

    TSNode templateArguments;
    return kind(node) == Kind::CallExpression &&
           f.calleeName(node, templateArguments) == "isValid" &&
           namedCount(field(node, "arguments")) == 0 &&
           sameSpelling(text(f.receiverOf(node)), text(receiver));
  }

  // For `!X.isAlive()` (`negated`) in an && chain, an earlier `X.isValid()`
  // operand; for `X.isAlive()` in an || chain, an earlier `!X.isValid()`.
  // Null when there's none.
  TSNode validityBefore(TSNode test, TSNode receiver, bool negated)
  {
    const std::string_view op = negated ? "&&" : "||";
    TSNode top = test;

    for (TSNode up = outerParent(top); isBinary(up, op); up = outerParent(top))
      top = up;

    if (same(top, test))
      return {};

    std::vector<TSNode> chain;
    operands(top, op, chain);

    for (const TSNode operand : chain)
    {
      if (within(test, operand))
        break;

      if (isValidOf(operand, receiver, !negated))
        return unparenthesised(operand);
    }

    return {};
  }

  // Whether `X.isValid()` holds where `call` is: it's in the code an if or a
  // ternary with an `X.isValid()` && operand guards, or after an early-out
  // on `!X.isValid()` in an enclosing block.
  bool validityGuards(TSNode call, TSNode receiver)
  {
    const auto tests = [&](TSNode condition, bool negated, std::string_view op)
    {
      std::vector<TSNode> chain;
      operands(condition, op, chain);

      for (const TSNode operand : chain)
        if (isValidOf(operand, receiver, negated))
          return true;

      return false;
    };
    TSNode child = call;

    for (TSNode up = parent(call); !ts_node_is_null(up);
         child = up, up = parent(up))
    {
      const Kind k = kind(up);

      if (k == Kind::FunctionDefinition || k == Kind::LambdaExpression)
        break;

      if (k == Kind::IfStatement && same(child, field(up, "consequence")) &&
          tests(field(field(up, "condition"), "value"), false, "&&"))
        return true;

      if (k == Kind::ConditionalExpression &&
          same(child, field(up, "consequence")) &&
          tests(field(up, "condition"), false, "&&"))
        return true;

      if (k != Kind::CompoundStatement)
        continue;

      const uint32_t count = namedCount(up);

      for (uint32_t i = 0; i < count; ++i)
      {
        const TSNode earlier = namedChild(up, i);

        if (start(earlier) >= start(child))
          break;

        if (kind(earlier) == Kind::IfStatement &&
            ts_node_is_null(field(earlier, "alternative")) &&
            endsInJump(field(earlier, "consequence")) &&
            tests(field(field(earlier, "condition"), "value"), true, "||"))
          return true;
      }
    }

    return false;
  }

  // ---------------------------------------------------------- has-then-get

  // The jump an early-out ends in: a return, continue or break, alone or last
  // in a block.
  bool endsInJump(TSNode statement) const
  {
    if (kind(statement) == Kind::CompoundStatement)
    {
      const uint32_t count = namedCount(statement);

      if (count == 0)
        return false;

      TSNode last = namedChild(statement, count - 1);

      for (uint32_t i = count; i > 0 && kind(last) == Kind::Comment; --i)
        last = namedChild(statement, i - 1);

      statement = last;
    }

    const Kind k = kind(statement);
    return k == Kind::ReturnStatement || k == Kind::ContinueStatement ||
           k == Kind::BreakStatement;
  }

  // Whether `node` is `E.isValid()` (or `!E.isValid()` with `negated`) for the
  // handle a lookup is on.
  bool validTest(TSNode node, const Lookup& has, bool negated) const
  {
    node = unparenthesised(node);

    if (negated)
    {
      if (!isNot(node))
        return false;

      node = unparenthesised(field(node, "argument"));
    }

    TSNode templateArguments;

    if (kind(node) != Kind::CallExpression ||
        f.calleeName(node, templateArguments) != "isValid")
      return false;

    if (ts_node_is_null(has.registry))
      return namedCount(field(node, "arguments")) == 0 &&
             sameSpelling(text(f.receiverOf(node)), text(has.entity));

    const TSNode arguments = field(node, "arguments");
    return namedCount(arguments) == 1 &&
           sameSpelling(text(namedChild(arguments, 0)), text(has.entity));
  }

  // Whether `operand` is an operand of the && chain `top` itself, not of a
  // parenthesised part of it.
  bool flatChain(TSNode operand, TSNode top) const
  {
    const TSNode chain = unparenthesised(top);

    for (TSNode up = parent(operand); !ts_node_is_null(up) && !same(up, chain);
         up = parent(up))
      if (!isBinary(up, "&&"))
        return false;

    return true;
  }

  // What a has-test guards and how its fix is written.
  enum class Shape : uint8_t
  {
    None,
    Ternary,  // (a) E.has<T>() ? &E.get<T>() : nullptr
    If,       // (b) if (E.has<T>()) S
    IfAnd,    // (c) if (E.has<T>() && REST) S
    EarlyOut, // (d) if (!E.has<T>()) return; then the rest of the block
    Reported, // guarded, but no fix shape
  };

  void hasThenGet(TSNode call)
  {
    Lookup has;

    if (!lookupOf(call, has) || inRemovalHook(call))
      return;

    TSNode test = call;
    const bool negated = isNot(parent(call));

    if (negated)
      test = parent(call);

    TSNode outer = test;
    TSNode up = outerParent(outer);

    // The code that runs only when the test is true, and the shape of the fix.
    std::vector<TSNode> regions;
    std::vector<TSNode> chain; // the condition's && or || operands
    Shape shape = Shape::None;
    TSNode statement{}; // the if, or the ternary for the Ternary shape
    TSNode condition{}; // the whole condition expression

    if (!negated)
    {
      // Climb a && chain the test is an operand of.
      TSNode top = outer;
      TSNode above = up;

      while (isBinary(above, "&&"))
      {
        top = above;
        TSNode climb = top;
        above = outerParent(climb);
        top = climb;
      }

      if (!same(top, outer))
      {
        operands(top, "&&", chain);
        bool after = false;

        for (const TSNode operand : chain)
        {
          if (after)
            regions.push_back(operand);

          after = after || within(outer, operand);
        }
      }

      if (kind(above) == Kind::ConditionClause &&
          same(field(above, "value"), top))
      {
        statement = parent(above);
        condition = top;

        if (kind(statement) == Kind::IfStatement)
        {
          regions.push_back(field(statement, "consequence"));
          const bool init = !ts_node_is_null(field(above, "initializer"));

          if (init)
            shape = Shape::Reported;
          else if (same(top, outer))
            shape = Shape::If;
          else if ((within(outer, chain[0]) ||
                    (chain.size() > 1 && validTest(chain[0], has, false) &&
                     within(outer, chain[1]))) &&
                   flatChain(outer, top))
            shape = Shape::IfAnd;
          else
            shape = Shape::Reported;
        }
        else if (kind(statement) == Kind::WhileStatement)
        {
          regions.push_back(field(statement, "body"));
          shape = Shape::Reported;
        }
      }
      else if (kind(above) == Kind::ConditionalExpression &&
               same(field(above, "condition"), top))
      {
        regions.push_back(field(above, "consequence"));
        shape = Shape::Reported;
        const TSNode consequence = unparenthesised(field(above, "consequence"));
        const TSNode alternative = unparenthesised(field(above, "alternative"));
        TSNode got = consequence;

        if (kind(got) == Kind::PointerExpression &&
            text(field(got, "operator")) == "&")
          got = field(got, "argument");

        // The test alone, or after the handle's validity test (a null
        // lookup says both).
        const bool alone =
            same(top, outer) ||
            (chain.size() == 2 && validTest(chain[0], has, false) &&
             within(outer, chain[1]) && flatChain(outer, top));
        Lookup lookup;

        if (alone && trimmed(text(alternative)) == "nullptr" &&
            kind(got) == Kind::CallExpression && lookupOf(got, lookup) &&
            text(lookup.name) == "getComponent" && sameLookup(has, lookup))
        {
          statement = above;
          shape = Shape::Ternary;
        }
      }
      else if (!regions.empty())
        shape = Shape::Reported;
    }
    else
    {
      // Climb a || chain: `if (!E.isValid() || !E.has<T>()) return;`.
      TSNode top = outer;
      TSNode above = up;

      while (isBinary(above, "||"))
      {
        TSNode climb = above;
        above = outerParent(climb);
        top = climb;
      }

      if (!same(top, outer))
      {
        operands(top, "||", chain);
        bool after = false;

        for (const TSNode operand : chain)
        {
          if (after)
            regions.push_back(operand);

          after = after || within(outer, operand);
        }
      }

      if (kind(above) == Kind::ConditionClause &&
          same(field(above, "value"), top) &&
          kind(parent(above)) == Kind::IfStatement)
      {
        statement = parent(above);
        condition = top;
        const TSNode alternative = field(statement, "alternative");

        if (!ts_node_is_null(alternative))
        {
          regions.push_back(alternative);
          shape = Shape::Reported;
        }
        else if (endsInJump(field(statement, "consequence")))
        {
          const TSNode block = parent(statement);

          if (kind(block) == Kind::CompoundStatement)
          {
            const uint32_t count = namedCount(block);

            for (uint32_t i = 0; i < count; ++i)
            {
              const TSNode later = namedChild(block, i);

              if (start(later) >= end(statement))
                regions.push_back(later);
            }
          }

          shape = ts_node_is_null(field(above, "initializer")) &&
                          kind(block) == Kind::CompoundStatement
                      ? Shape::EarlyOut
                      : Shape::Reported;
        }
      }
      else if (!regions.empty())
        shape = Shape::Reported;
    }

    if (shape == Shape::None || regions.empty())
      return;

    // The lookups the test guards, on a handle nothing changes in between.
    const TSNode scope = functionOf(call);
    std::vector<TSNode> guarded;

    for (const TSNode lookupCall : f.lookups)
    {
      Lookup lookup;

      if (start(lookupCall) < end(call) || !lookupOf(lookupCall, lookup) ||
          !sameLookup(has, lookup))
        continue;

      bool inside = false;

      for (const TSNode region : regions)
        inside = inside || (within(lookupCall, region) &&
                            !inLambdaWithin(lookupCall, region));

      if (!inside ||
          (!ts_node_is_null(scope) &&
           changedBetween(has.entity, scope, end(call), start(lookupCall))))
        continue;

      guarded.push_back(lookupCall);
    }

    if (guarded.empty())
      return;

    const std::string type = tidy(text(has.type));
    const std::string message =
        "This looks " + type + " up twice, with hasComponent<" + type +
        ">() and then getComponent<" + type + ">(). Use getComponent<" + type +
        ">() alone, which gives null when " + type + " is missing.";
    std::vector<TextEdit> fix;
    std::string title;

    if (shape == Shape::Ternary)
    {
      fix.push_back(replace(statement, getText(has)));
      title = "Use getComponent<" + type + ">() alone";
    }
    else if (shape != Shape::Reported &&
             fixGuarded(
                 has, shape, statement, condition, outer, chain, guarded, fix))
      title = "Look " + type + " up once";

    if (fix.empty())
      f.report(RuleId::HasThenGet, call, message);
    else
      f.report(
          RuleId::HasThenGet, call, message, std::move(title), std::move(fix));
  }

  // The fix of the If, IfAnd and EarlyOut shapes: one lookup into a pointer,
  // the guarded lookups read through it. False when it can't be written.
  bool fixGuarded(const Lookup& has,
                  Shape shape,
                  TSNode statement,
                  TSNode condition,
                  TSNode test,
                  const std::vector<TSNode>& chain,
                  const std::vector<TSNode>& guarded,
                  std::vector<TextEdit>& fix)
  {
    // A guarded `T& x = E.get<T>();` lends its name; else one from T.
    TSNode bound{};

    for (const TSNode lookup : guarded)
    {
      bound = boundDeclaration(lookup);

      if (!ts_node_is_null(bound))
        break;
    }

    std::string name;
    TSNode boundScope{};

    if (!ts_node_is_null(bound))
    {
      name = std::string(f.declaredName(field(bound, "declarator")));
      boundScope = scopeOfStatement(bound);
    }
    else
      name = nameFor(text(has.type));

    if (name.empty())
      return false;

    // Where the new name is seen: the if, or for an early-out the rest of
    // the block. It mustn't already mean something there.
    const TSNode block = parent(statement);
    const TSNode reach = shape == Shape::EarlyOut ? block : statement;
    const uint32_t from = start(statement);

    if (!ts_node_is_null(declarationOf(statement, name)))
      return false;

    if (shape == Shape::EarlyOut)
    {
      // Declared earlier in the block, or as the function's parameter.
      const uint32_t count = namedCount(block);

      for (uint32_t i = 0; i < count; ++i)
      {
        const TSNode earlier = namedChild(block, i);

        if (start(earlier) >= from)
          break;

        if (declares(earlier, name))
          return false;
      }
    }

    if (ts_node_is_null(bound))
    {
      if (mentions(reach, name, TSNode{}, from))
        return false;
    }
    else if ((!same(boundScope, reach) &&
              mentions(reach, name, boundScope, from)) ||
             mentionsBetween(boundScope,
                             name,
                             std::max(from, start(boundScope)),
                             start(bound)))
      // The bound name's own uses are fine; anything else of that name, in
      // the reach or before the declaration, is something else.
      return false;

    const bool constant = !ts_node_is_null(bound) && constType(bound);
    const std::string declared = (constant ? "const " : "") +
                                 tidy(text(has.type)) + "* " + name + " = " +
                                 getText(has);

    switch (shape)
    {
    case Shape::If:
      fix.push_back(replace(condition, declared));
      break;
    case Shape::IfAnd:
      // The declaration can't be in parentheses: theirs go.
      for (TSNode wrap = condition; kind(wrap) == Kind::ParenthesizedExpression;
           wrap = namedChild(wrap, 0))
      {
        fix.push_back(fileLines().edit(start(wrap), start(wrap) + 1, {}));
        fix.push_back(fileLines().edit(end(wrap) - 1, end(wrap), {}));
      }

      // With nothing after the test, the declaration is the condition.
      fix.push_back(fileLines().edit(
          start(chain[0]),
          end(test),
          within(test, chain.back()) ? declared : declared + "; " + name));
      break;
    case Shape::EarlyOut:
    {
      // The test first, or after E's validity test (dropped): the lookup
      // mustn't run ahead of a term that used to cut the condition short.
      std::size_t index = 0;

      while (index < chain.size() && !within(test, chain[index]))
        ++index;

      if (chain.empty())
        index = 0;

      if (index > 1 || (index == 1 && !validTest(chain[0], has, true)))
        return false;

      if (index == 1)
        fix.push_back(fileLines().edit(start(chain[0]), start(chain[1]), {}));

      const Lines& source = fileLines();
      fix.push_back(source.edit(
          from, from, declared + ";\n" + std::string(source.indentOf(from))));
      fix.push_back(replace(test, "!" + name));
      break;
    }
    default:
      return false;
    }

    for (const TSNode lookup : guarded)
    {
      if (!ts_node_is_null(bound) && within(lookup, bound))
      {
        fix.push_back(removeStatement(bound));

        if (!pointerUses(boundScope, end(bound), name, fix))
          return fix.clear(), false;

        continue;
      }

      readThrough(lookup, name, true, fix);
    }

    return true;
  }

  // Whether `scope` mentions `name` between the bytes `from` and `to`.
  bool mentionsBetween(TSNode scope,
                       std::string_view name,
                       uint32_t from,
                       uint32_t to)
  {
    bool found = false;
    walkTree(scope,
             [&](TSNode node)
             {
               if (start(node) >= to || end(node) <= from)
                 return Next::Skip;

               found = kind(node) == Kind::Identifier && start(node) >= from &&
                       end(node) <= to && text(node) == name;
               return found ? Next::Stop : Next::Descend;
             });
    return found;
  }

  // ------------------------------------------------------- component-pointer

  void componentPointer(TSNode call)
  {
    Lookup lookup;

    if (!lookupOf(call, lookup) && !plainLookup(call, lookup))
      return;

    const std::string type = tidy(text(lookup.type));
    const std::string message =
        "This uses getComponent<" + type +
        ">() as a reference, but it now gives a pointer, which is null when " +
        type + " is missing. Use -> and check it for null.";
    const TSNode up = parent(call);

    if (kind(up) == Kind::FieldExpression && same(field(up, "argument"), call))
    {
      const TSNode op = operatorOf(up);

      if (text(op) != ".")
        return;

      f.report(RuleId::ComponentPointer,
               call,
               message,
               "Use ->",
               {replace(op, "->")});
      return;
    }

    if (kind(up) == Kind::PointerExpression &&
        text(field(up, "operator")) == "&")
    {
      f.report(RuleId::ComponentPointer,
               call,
               message,
               "Drop the &",
               {fileLines().edit(start(up), start(call), {})});
      return;
    }

    if (kind(up) == Kind::AssignmentExpression && same(field(up, "left"), call))
    {
      // The whole component assigned: `E.getComponent<T>() = v`.
      f.report(RuleId::ComponentPointer,
               call,
               message,
               "Assign through *",
               {fileLines().edit(start(call), start(call), "*")});
      return;
    }

    if (kind(up) == Kind::ArgumentList)
    {
      // Passed straight on: reported where the callee is seen to take T&, or
      // to have a pointer-taking overload beside a T& one, which a pointer
      // would quietly pick (a pool slot handed to ::free(void*)).
      if (const std::string callee = passedTo(up, call, lookup.type);
          !callee.empty())
        f.report(RuleId::ComponentPointer, call, callee);

      return;
    }

    if (kind(up) != Kind::InitDeclarator || !same(field(up, "value"), call))
      return;

    const TSNode declarator = field(up, "declarator");
    const TSNode declaration = parent(up);

    if (kind(declarator) == Kind::ReferenceDeclarator)
    {
      const TSNode bound = boundDeclaration(call);
      std::vector<TextEdit> fix;

      if (!ts_node_is_null(bound) && !f.declaredName(declarator).empty())
      {
        const std::string_view name = f.declaredName(declarator);
        fix.push_back(
            fileLines().edit(start(declarator), start(declarator) + 1, "*"));
        const TSNode scope = scopeOfStatement(bound);

        if (kind(scope) == Kind::TranslationUnit ||
            kind(scope) == Kind::FieldDeclarationList ||
            !pointerUses(scope, end(bound), name, fix))
          fix.clear();
      }

      if (fix.empty())
        f.report(RuleId::ComponentPointer, call, message);
      else
        f.report(
            RuleId::ComponentPointer,
            call,
            message,
            "Make " + std::string(f.declaredName(declarator)) + " a pointer",
            std::move(fix));

      return;
    }

    // A copy: `T x = E.getComponent<T>()`.
    if (kind(declarator) == Kind::Identifier &&
        kind(declaration) == Kind::Declaration &&
        sameSpelling(text(typeOf(declaration)), text(lookup.type)))
      f.report(RuleId::ComponentPointer,
               call,
               message,
               "Copy through *",
               {fileLines().edit(start(call), start(call), "*")});
  }

  // How a parameter takes an argument, for passedTo().
  enum class Takes : uint8_t
  {
    Reference, // T& or const T&, T the lookup's component
    Pointer,   // any pointer (T*, void*, a base's)
    Other,     // another type, by value or reference
    Generic,   // a template parameter, auto, or past a `...`
  };

  // A function declaration the rules can see: its declarator, and the text
  // it's written in.
  struct Declared
  {
    std::string_view name;
    TSNode declarator; // the function_declarator
    std::string_view source;
  };
  std::optional<std::vector<Declared>> declaredFunctions;

  // The functions declared in the linted file (whose tree `at` is in) and
  // the files it includes ("..."), once a run.
  const std::vector<Declared>& functions(TSNode at)
  {
    if (declaredFunctions)
      return *declaredFunctions;

    declaredFunctions.emplace();
    const auto collect = [&](TSNode root, std::string_view source)
    {
      walkTree(root,
               [&](TSNode node)
               {
                 if (kind(node) != Kind::FunctionDeclarator)
                   return Next::Descend;

                 TSNode name = field(node, "declarator");

                 while (kind(name) == Kind::QualifiedIdentifier)
                   name = field(name, "name");

                 if (kind(name) == Kind::Identifier ||
                     kind(name) == Kind::FieldIdentifier)
                   declaredFunctions->push_back(
                       {codegen::nodeText(source, name), node, source});

                 return Next::Descend;
               });
    };
    TSNode root = at;

    while (!ts_node_is_null(parent(root)))
      root = parent(root);

    collect(root, f.source);

    for (const std::filesystem::path& path : includes())
      if (const ReadFile* file = readFile(path))
        collect(ts_tree_root_node(file->tree.get()), file->text);

    return *declaredFunctions;
  }

  // How a declared function takes argument `index` of `count`, for a lookup
  // of `component`; nullopt when it can't take that many arguments.
  std::optional<Takes> takes(const Declared& function,
                             std::size_t index,
                             std::size_t count,
                             std::string_view component) const
  {
    const TSNode parameters = field(function.declarator, "parameters");
    std::vector<TSNode> list;
    std::size_t required = 0;
    bool variadic = false;
    const uint32_t children = childCountOf(parameters);

    for (uint32_t i = 0; i < children; ++i)
    {
      const TSNode child = nthChild(parameters, i);
      const std::string_view type = typeName(child);

      if (type == "parameter_declaration")
      {
        list.push_back(child);
        ++required;
      }
      else if (type == "optional_parameter_declaration")
        list.push_back(child);
      else if (type == "variadic_parameter_declaration" ||
               codegen::nodeText(function.source, child) == "...")
        variadic = true;
    }

    // (void) takes nothing.
    if (list.size() == 1 && required == 1 &&
        trimmed(codegen::nodeText(function.source, list[0])) == "void")
      list.clear(), required = 0;

    if (count < required || (count > list.size() && !variadic))
      return std::nullopt;

    if (index >= list.size())
      return Takes::Generic;

    const TSNode parameter = list[index];
    const TSNode type = field(parameter, "type");
    const std::string_view typeText = codegen::nodeText(function.source, type);
    const auto plain = [](std::string_view spelled)
    {
      if (const std::size_t open = spelled.find('<');
          open != std::string_view::npos)
        spelled = spelled.substr(0, open);

      return lastName(spelled);
    };

    if (std::strcmp(typeName(type), "placeholder_type_specifier") == 0)
      return Takes::Generic;

    // A template parameter of the function's template.
    for (TSNode up = parent(function.declarator); !ts_node_is_null(up);
         up = parent(up))
    {
      if (kind(up) != Kind::TemplateDeclaration)
        continue;

      const TSNode templateParameters = field(up, "parameters");
      const uint32_t names = namedCount(templateParameters);

      for (uint32_t i = 0; i < names; ++i)
      {
        std::string_view declared = trimmed(codegen::nodeText(
            function.source, namedChild(templateParameters, i)));

        if (const std::size_t space = declared.find_last_of(" .");
            space != std::string_view::npos)
          declared = declared.substr(space + 1);

        if (declared == plain(typeText))
          return Takes::Generic;
      }
    }

    const TSNode declarator = field(parameter, "declarator");

    if (kind(declarator) == Kind::PointerDeclarator)
      return Takes::Pointer;

    if (kind(declarator) == Kind::ReferenceDeclarator &&
        !codegen::nodeText(function.source, declarator).starts_with("&&") &&
        plain(typeText) == plain(component))
      return Takes::Reference;

    return Takes::Other;
  }

  /*
   * For a lookup passed as an argument: the warning to give when the callee,
   * found by name and argument count among the functions the rules can see,
   * takes T& there, or has a pointer-taking overload beside a T& one. Empty
   * (no warning) when it takes T*, can't be found, or may be generic, and for
   * sfs::expect, which takes a lookup to check it.
   */
  std::string passedTo(TSNode arguments, TSNode call, TSNode component)
  {
    if (expectArgument(arguments))
      return {};

    const TSNode caller = parent(arguments);

    if (kind(caller) != Kind::CallExpression)
      return {};

    TSNode function = field(caller, "function");

    if (kind(function) == Kind::FieldExpression)
      function = field(function, "field");

    std::string_view name = text(function);

    if (const std::size_t open = name.find('<'); open != std::string_view::npos)
      name = name.substr(0, open);

    name = lastName(name);
    const std::size_t count = namedCount(arguments);
    std::size_t index = 0;

    while (index < count && !same(namedChild(arguments, index), call))
      ++index;

    bool reference = false;
    bool pointer = false;

    for (const Declared& declared : functions(call))
    {
      if (declared.name != name)
        continue;

      const std::optional<Takes> how =
          takes(declared, index, count, text(component));

      if (!how)
        continue;

      if (*how == Takes::Generic)
        return {};

      reference = reference || *how == Takes::Reference;
      pointer = pointer || *how == Takes::Pointer;
    }

    if (!reference)
      return {};

    const std::string type = tidy(text(component));
    const std::string callee(name);
    return "This passes getComponent<" + type + ">() to " + callee +
           "(), which takes " + type + "& here" +
           (pointer ? " beside an overload taking a pointer that the lookup "
                      "would quietly pick"
                    : "") +
           ", but the lookup now gives a pointer. Check it for null, then "
           "pass what it points to.";
  }

  // Whether an argument list is sfs::expect()'s, which takes the lookup to
  // check it.
  bool expectArgument(TSNode arguments) const
  {
    const TSNode call = parent(arguments);

    if (kind(call) != Kind::CallExpression)
      return false;

    std::string_view callee = text(field(call, "function"));

    if (const std::size_t open = callee.find('<');
        open != std::string_view::npos)
      callee = callee.substr(0, open);

    return lastName(callee) == "expect";
  }

  // A lookup on any receiver (a call result, `*p`), for the forms that don't
  // need the handle: `.f`, `&`, a reference or a copy.
  bool plainLookup(TSNode call, Lookup& out) const
  {
    TSNode templateArguments;

    if (f.calleeName(call, templateArguments) != "getComponent" ||
        namedCount(templateArguments) != 1)
      return false;

    out.call = call;
    out.type = namedChild(templateArguments, 0);
    out.entity = TSNode{};
    out.registry = TSNode{};
    return true;
  }

  // ------------------------------------------------------------ row-lookup

  // A lookup in a loop, and the bound term it reads.
  struct RowUse
  {
    TSNode call;
    std::size_t term;
  };

  // One component a query row binds, in order.
  struct Bound
  {
    std::string_view spelling;
    bool any;               // an Any member: bound as a pointer
    std::string_view group; // its Any or With group's spelling
    // A term of a typed system list's registration that the list's own terms
    // leave out, or a With member of its own terms: its rows have it, but
    // bind it only if it's added (out of its With group).
    bool implied = false;
    // A With member of the row's own terms, after all the bound ones.
    bool with = false;
  };

  // What a range-for goes through, read as a query's row.
  struct Row
  {
    TSNode range{};    // the call: query, getEntities, a walk or entities()
    TSNode terms{};    // its template argument list, if it has one
    bool inPlace{};    // the call is the loop's range, not a variable's or
                       // a helper's
    bool untyped{};    // a system's getEntities(), its terms its registrations
    bool everything{}; // the registry's entities(): no terms
    bool walk{};       // a typed hierarchy walk: a query's rows
    // A typed system list whose system's registration couldn't be read: its
    // rows may have more than its terms say.
    bool unknownTerms{};
    std::vector<Bound> bound;
    std::vector<std::string_view> excluded; // Excluding<...> members
  };
  // The row of the loop being checked, a system's registered terms and what
  // they bind, kept from loop to loop.
  Row m_row;
  std::vector<std::string_view> m_registered;
  std::vector<Bound> m_registeredBound;
  std::vector<std::string_view> m_excludedScratch;
  std::vector<Bound> m_withScratch;
  // boundTerms()'s scratch: the components a term names.
  std::vector<lint::TermMember> m_members;
  // filter-in-loop's scratch: a loop body's statements, a condition's
  // operands, the lookups a body opens with and their names, and the
  // lookups the loop needs to go on.
  std::vector<TSNode> m_statements;
  std::vector<TSNode> m_terms;
  std::vector<Lookup> m_declared;
  std::vector<std::string_view> m_declaredNames;
  std::vector<Lookup> m_needed;

  // The components a term binds (required, Any members; Excluding binds
  // nothing, its members going to `excluded`; aliases and Query lists in
  // order). A With group's members go to `with`, as implied, or, without it
  // (a registration, which binds nothing), to `out` as plain terms. False
  // when it can't be read.
  bool boundTerms(TSNode at,
                  std::string_view owner,
                  std::string_view term,
                  std::vector<Bound>& out,
                  std::vector<std::string_view>& excluded,
                  std::vector<Bound>* with)
  {
    m_members.clear();
    const bool read = f.termMembers(at, owner, term, m_members);

    for (const lint::TermMember& member : m_members)
    {
      // A relationship's term filters both ends and binds nothing, in an
      // Any group too.
      if ((member.group == Wrapper::None || member.group == Wrapper::Query ||
           member.group == Wrapper::Any) &&
          relationshipTerm(member.spelling))
        continue;

      switch (member.group)
      {
      case Wrapper::Any:
        out.push_back({member.spelling, true, member.groupSpelling});
        break;
      case Wrapper::With:
        if (with)
          with->push_back(
              {member.spelling, false, member.groupSpelling, true, true});
        else
          out.push_back({member.spelling, false, {}});

        break;
      case Wrapper::Excluding:
        excluded.push_back(member.spelling);
        break;
      case Wrapper::None:
      case Wrapper::Query:
        out.push_back({member.spelling, false, {}});
        break;
      }
    }

    return read;
  }

  // The template arguments of a query<...>() or getEntities<...>() call as
  // the row's bound and excluded components, its With members after the
  // bound ones.
  bool
  boundOf(TSNode templateArguments, TSNode at, std::string_view owner, Row& row)
  {
    const uint32_t count = namedCount(templateArguments);
    m_withScratch.clear();

    for (uint32_t i = 0; i < count; ++i)
      if (!boundTerms(at,
                      owner,
                      text(namedChild(templateArguments, i)),
                      row.bound,
                      row.excluded,
                      &m_withScratch))
        return false;

    row.bound.insert(
        row.bound.end(), m_withScratch.begin(), m_withScratch.end());
    return true;
  }

  // Whether a class body (written in `source`) declares or defines a member
  // function called `name`.
  bool hasMember(TSNode classNode,
                 std::string_view source,
                 std::string_view name) const
  {
    const TSNode body = field(classNode, "body");
    const uint32_t count = ts_node_is_null(body) ? 0 : namedCount(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode member = namedChild(body, i);
      const TSNode declared = memberName(member);

      if (!ts_node_is_null(declared) &&
          codegen::nodeText(source, declared) == name)
        return true;
    }

    return false;
  }

  // The function definitions at the top level of the linted file, once a run.
  const std::vector<TSNode>& ownDefinitions(TSNode at)
  {
    if (!fileDefinitions)
      fileDefinitions = definitionsIn(at);

    return *fileDefinitions;
  }
  std::optional<std::vector<TSNode>> fileDefinitions;

  /*
   * The query a helper call returns: `helper()` (unqualified or through
   * `this`) naming one function of this file without parameters, a member of
   * the loop's class `owner` or a free function the class doesn't hide, that
   * returns `const std::vector<sfs::Entity>&` and whose body is only
   * `return <query<...>() or getEntities(...)>;`. Null when it's anything
   * else, a filtered copy included.
   */
  TSNode helperQuery(TSNode call, std::string_view owner)
  {
    TSNode function = field(call, "function");

    if (kind(function) == Kind::FieldExpression &&
        kind(field(function, "argument")) == Kind::This)
      function = field(function, "field");

    if (kind(function) != Kind::Identifier &&
        kind(function) != Kind::FieldIdentifier)
      return {};

    const std::string_view name = text(function);

    // The definitions it may name: members first, then free functions.
    TSNode member{}, free{};
    int members = 0, frees = 0;
    const FileClass* fileClass = f.fileClass(owner);

    if (fileClass)
    {
      const TSNode body = field(fileClass->node, "body");

      for (uint32_t i = 0; i < namedCount(body); ++i)
      {
        const TSNode child = namedChild(body, i);

        if (kind(child) == Kind::FunctionDefinition &&
            text(memberName(child)) == name)
          member = child, ++members;
      }
    }

    for (const TSNode definition : ownDefinitions(call))
    {
      const TSNode declared = memberName(definition);

      if (kind(declared) == Kind::QualifiedIdentifier)
      {
        if (!owner.empty() && text(field(declared, "name")) == name &&
            lastName(text(field(declared, "scope"))) == owner)
          member = definition, ++members;
      }
      else if (kind(declared) == Kind::Identifier && text(declared) == name)
        free = definition, ++frees;
    }

    TSNode definition = member;

    if (members == 0 && frees == 1)
    {
      // A free function, unless the loop's class may have a member by that
      // name that the call would mean instead.
      if (!owner.empty())
      {
        const ClassHeader* header = fileClass ? nullptr : classHeader(owner);

        if (fileClass
                ? hasMember(fileClass->node, f.source, name)
                : !header || hasMember(header->node, header->file->text, name))
          return {};
      }

      definition = free;
    }
    else if (members != 1)
      return {};

    // No parameters, a const vector of entities by reference, one return.
    const TSNode parameters = parametersOf(definition);
    const TSNode reference = field(definition, "declarator");
    const std::string type = tidy(text(typeOf(definition)));

    if (namedCount(parameters) != 0 ||
        kind(reference) != Kind::ReferenceDeclarator ||
        text(reference).starts_with("&&") || !constType(definition) ||
        !(type == "std::vector<sfs::Entity>" ||
          (type == "std::vector<Entity>" &&
           f.isSfsNameAt(definition, "Entity", "Entity"))))
      return {};

    // `= default` and `= delete` definitions have no body.
    const TSNode body = field(definition, "body");
    const TSNode only = soleStatement(body);

    if (kind(body) != Kind::CompoundStatement ||
        kind(only) != Kind::ReturnStatement || namedCount(only) != 1)
      return {};

    const TSNode returned = unparenthesised(namedChild(only, 0));
    TSNode templateArguments;
    const std::string_view callee =
        kind(returned) == Kind::CallExpression
            ? f.calleeName(returned, templateArguments)
            : std::string_view{};

    if ((callee != "query" && callee != "getEntities") ||
        namedCount(field(returned, "arguments")) != 0)
      return {};

    return returned;
  }

  // Whether `entities()` is called on the registry or the scene: a name or
  // field chain whose last name ends in "registry" or "scene", whatever the
  // case (`registry`, `m_registry`, `context.scene`), or `scene()`. A query's
  // view has an entities() too, which is its own list.
  bool registryReceiver(TSNode receiver) const
  {
    if (kind(receiver) == Kind::CallExpression)
    {
      TSNode templateArguments;
      const TSNode inner = f.receiverOf(receiver);
      return f.calleeName(receiver, templateArguments) == "scene" &&
             ts_node_is_null(templateArguments) &&
             namedCount(field(receiver, "arguments")) == 0 &&
             (ts_node_is_null(inner) || kind(inner) == Kind::This);
    }

    if (!plainChain(receiver) || kind(receiver) == Kind::This)
      return false;

    const TSNode last = kind(receiver) == Kind::FieldExpression
                            ? field(receiver, "field")
                            : receiver;
    std::string lower(text(last));

    for (char& c : lower)
      if (c >= 'A' && c <= 'Z')
        c = static_cast<char>(c - 'A' + 'a');

    return lower.ends_with("registry") || lower.ends_with("scene");
  }

  // The terms of a typed hierarchy walk, `sfs::hierarchy::childrenOf<Terms>(e)`
  // or `descendants<Terms>(e)` (written with `hierarchy::`), whose rows are
  // a query's; null for any other call.
  TSNode walkTerms(TSNode call) const
  {
    const TSNode function = field(call, "function");
    TSNode name = function;

    while (kind(name) == Kind::QualifiedIdentifier)
      name = field(name, "name");

    if (kind(function) != Kind::QualifiedIdentifier ||
        kind(name) != Kind::TemplateFunction ||
        namedCount(field(call, "arguments")) != 1)
      return {};

    const std::string_view walk = text(field(name, "name"));
    const std::string_view scope =
        f.source.substr(start(function), start(name) - start(function));

    if ((walk != "childrenOf" && walk != "descendants") ||
        !tidy(scope).ends_with("hierarchy::"))
      return {};

    return field(name, "arguments");
  }

  // The row a range-for goes through: a query<Terms>() (any receiver), a
  // getEntities<Terms>(), a system's own getEntities() with its registered
  // terms known, a typed hierarchy walk (walkTerms()), a helper returning a
  // query or a system's list (helperQuery()), or a variable bound to any of
  // them in the same function; or every entity, for the registry's
  // entities(). False for anything else, or terms it can't read.
  // `range` stands in for the loop's own when given (the list a
  // `.components()` range is called on).
  bool rowOf(TSNode loop, Row& row, TSNode range = {})
  {
    row.bound.clear();
    row.excluded.clear();
    row.terms = TSNode{};
    row.inPlace = true;
    row.untyped = false;
    row.everything = false;
    row.walk = false;
    row.unknownTerms = false;

    if (ts_node_is_null(range))
      range = field(loop, "right");

    if (kind(range) == Kind::Identifier)
    {
      range = boundList(loop, range);
      row.inPlace = false;
    }

    if (kind(range) != Kind::CallExpression)
      return false;

    const std::string_view owner = f.ownerAt(loop);

    if (const TSNode terms = walkTerms(range); !ts_node_is_null(terms))
    {
      row.range = range;
      row.terms = terms;
      row.walk = true;
      return boundOf(terms, range, owner, row);
    }

    if (namedCount(field(range, "arguments")) != 0)
      return false;

    TSNode templateArguments;
    std::string_view callee = f.calleeName(range, templateArguments);

    if (callee == "entities" && ts_node_is_null(templateArguments))
    {
      row.range = range;
      row.everything = registryReceiver(f.receiverOf(range));
      return row.everything;
    }

    if (callee != "query" && callee != "getEntities")
    {
      range = helperQuery(range, owner);

      if (ts_node_is_null(range))
        return false;

      row.inPlace = false;
      callee = f.calleeName(range, templateArguments);
    }

    row.range = range;
    row.terms = templateArguments;

    if (callee == "query" && !ts_node_is_null(templateArguments))
      return boundOf(templateArguments, range, owner, row);

    if (callee != "getEntities")
      return false;

    const TSNode receiver = f.receiverOf(range);

    if (!ts_node_is_null(receiver) && kind(receiver) != Kind::This)
      return false;

    m_registered.clear();
    const bool registered = registeredOf(owner, range, m_registered);

    if (!ts_node_is_null(templateArguments))
    {
      // A typed system list: its rows also have every registered term.
      if (!boundOf(templateArguments, range, owner, row))
        return false;

      m_registeredBound.clear();
      bool read = registered;

      for (const std::string_view term : m_registered)
        read =
            read &&
            boundTerms(
                range, owner, term, m_registeredBound, row.excluded, nullptr);

      row.unknownTerms = !read;

      if (read)
        for (Bound& extra : m_registeredBound)
          if (std::none_of(row.bound.begin(),
                           row.bound.end(),
                           [&](const Bound& known) {
                             return sameType(known.spelling, extra.spelling);
                           }))
          {
            extra.implied = true;
            row.bound.push_back(extra);
          }

      return true;
    }

    if (!registered)
      return false;

    for (const std::string_view term : m_registered)
      if (!boundTerms(range, owner, term, row.bound, row.excluded, nullptr))
        return false;

    row.untyped = true;
    return true;
  }

  // Whether two spellings name one type: the same, or with the same last
  // name (`sfs::Door` and `Door`), a leading `const` aside.
  static bool sameType(std::string_view a, std::string_view b)
  {
    a = unconst(a);
    b = unconst(b);
    return sameSpelling(a, b) || lastName(a) == lastName(b);
  }

  // The call a loop's list variable is bound to, when the list is that call's
  // rows: one variable declared in the loop's function as a const reference
  // or a view (`auto`, `sfs::QueryView<...>`), not a copy, and, if it can be
  // changed, neither assigned, address-taken nor passed on before the loop.
  // Null otherwise.
  TSNode boundList(TSNode loop, TSNode name)
  {
    const TSNode declaration = declarationOf(loop, text(name));

    if (kind(declaration) != Kind::Declaration ||
        !same(functionOf(declaration), functionOf(loop)) ||
        declaratorCount(declaration) != 1)
      return {};

    const TSNode init = field(declaration, "declarator");
    const TSNode declarator = field(init, "declarator");
    const TSNode type = typeOf(declaration);
    const bool constant = constType(declaration);
    const bool reference = kind(declarator) == Kind::ReferenceDeclarator &&
                           !text(declarator).starts_with("&&") && constant;
    const bool view = kind(declarator) == Kind::Identifier && viewType(type);

    if (kind(init) != Kind::InitDeclarator || (!reference && !view))
      return {};

    if (!constant)
    {
      bool changed =
          changedBetween(name, functionOf(loop), end(declaration), start(loop));

      if (!changed)
        walkTree(
            functionOf(loop),
            [&](TSNode node)
            {
              if (end(node) <= end(declaration) || start(node) >= start(loop))
                return Next::Skip;

              const TSNode up = parent(node);
              changed = kind(node) == Kind::Identifier &&
                        text(node) == text(name) &&
                        (kind(up) == Kind::ArgumentList ||
                         (kind(up) == Kind::PointerExpression &&
                          text(field(up, "operator")) == "&"));
              return changed ? Next::Stop : Next::Descend;
            });

      if (changed)
        return {};
    }

    return field(init, "value");
  }

  // Whether a variable's declared type holds a query's view: `auto` or an
  // `sfs::QueryView<...>`, not a vector.
  bool viewType(TSNode type) const
  {
    std::string_view spelled = trimmed(text(type));

    if (const std::size_t open = spelled.find('<');
        open != std::string_view::npos)
      spelled = spelled.substr(0, open);

    return std::strcmp(typeName(type), "placeholder_type_specifier") == 0 ||
           lastName(spelled) == "QueryView";
  }

  // The one statement of a block, comments aside; null when there are more
  // or none, or `block` isn't a block.
  TSNode soleStatement(TSNode block) const
  {
    TSNode only{};

    if (kind(block) != Kind::CompoundStatement)
      return only;

    for (uint32_t i = 0; i < namedCount(block); ++i)
    {
      const TSNode child = namedChild(block, i);

      if (kind(child) == Kind::Comment)
        continue;

      if (!ts_node_is_null(only))
        return {};

      only = child;
    }

    return only;
  }

  // A block's statements, comments aside, into `out`; a statement that
  // isn't a block is its own one.
  void statementsOf(TSNode block, std::vector<TSNode>& out) const
  {
    out.clear();

    if (kind(block) != Kind::CompoundStatement)
    {
      if (!ts_node_is_null(block))
        out.push_back(block);

      return;
    }

    for (uint32_t i = 0; i < namedCount(block); ++i)
      if (kind(namedChild(block, i)) != Kind::Comment)
        out.push_back(namedChild(block, i));
  }

  // How many variables a declaration declares.
  uint32_t declaratorCount(TSNode declaration) const
  {
    uint32_t count = 0;

    for (uint32_t i = 0; i < namedCount(declaration); ++i)
    {
      const char* name = ts_node_field_name_for_named_child(declaration, i);
      count += name && std::strcmp(name, "declarator") == 0;
    }

    return count;
  }

  // The registered terms of system `owner`, in order: the walk's (a system
  // the file declares, or the project's), else those of its constructor and
  // create() read from this file's out-of-line definitions and its class in
  // the header (an engine system split across a header and a .cpp).
  bool registeredOf(std::string_view owner,
                    TSNode at,
                    std::vector<std::string_view>& terms)
  {
    for (const Registration& registration : f.registrations)
      if (registration.system == owner &&
          !ts_node_is_null(registration.argument))
        terms.push_back(text(registration.argument));

    if (terms.empty() && !f.fileClass(owner))
      if (const ClassHeader* header = classHeader(owner);
          header &&
          derivesFromSystem(
              header->node,
              {header->file->text, &header->file->lines, header->file->path}))
        for (const std::string_view method :
             {owner, std::string_view("create")})
        {
          const uint32_t count = namedCount(field(header->node, "body"));

          for (uint32_t i = 0; i < count; ++i)
          {
            const TSNode member = namedChild(field(header->node, "body"), i);

            if (kind(member) == Kind::FunctionDefinition &&
                codegen::nodeText(header->file->text, memberName(member)) ==
                    method)
              registrationsIn(field(member, "body"), header->file->text, terms);
          }

          for (const TSNode function : definitionsIn(at))
          {
            const TSNode name =
                field(field(function, "declarator"), "declarator");

            if (kind(name) == Kind::QualifiedIdentifier &&
                text(field(name, "name")) == method &&
                lastName(text(field(name, "scope"))) == owner)
              registrationsIn(field(function, "body"), f.source, terms);
          }
        }

    if (terms.empty())
      return false;

    for (const std::string_view term : terms)
      if (term.ends_with("..."))
        return false;

    return true;
  }

  // The terms of the registerComponent<T>() calls (unqualified or through
  // `this`) in a body written in `source`, in order.
  void registrationsIn(TSNode body,
                       std::string_view source,
                       std::vector<std::string_view>& terms) const
  {
    walkTree(body,
             [&](TSNode node)
             {
               if (kind(node) != Kind::CallExpression)
                 return Next::Descend;

               TSNode function = field(node, "function");

               if (kind(function) == Kind::FieldExpression &&
                   kind(field(function, "argument")) == Kind::This)
                 function = field(function, "field");

               const Kind k = kind(function);

               if ((k == Kind::TemplateFunction || k == Kind::TemplateMethod) &&
                   codegen::nodeText(source, field(function, "name")) ==
                       "registerComponent")
               {
                 const TSNode arguments = field(function, "arguments");

                 if (namedCount(arguments) == 1)
                   terms.push_back(
                       codegen::nodeText(source, namedChild(arguments, 0)));
               }

               return Next::Descend;
             });
  }

  // Whether a loop's own entity is assigned or has its address taken in the
  // loop, or, held by value (`copy`), used where it may be changed: passed to
  // a call (whose parameter may be a non-const reference) or given a
  // component. A row's entity is a const reference, so neither would compile.
  bool entityTouched(TSNode body, std::string_view entity, bool copy) const
  {
    bool touched = false;
    walkTree(body,
             [&](TSNode node)
             {
               if (kind(node) != Kind::Identifier || text(node) != entity)
                 return Next::Descend;

               const TSNode up = parent(node);
               touched = (kind(up) == Kind::AssignmentExpression &&
                          same(field(up, "left"), node)) ||
                         kind(up) == Kind::UpdateExpression ||
                         (kind(up) == Kind::PointerExpression &&
                          text(field(up, "operator")) == "&");

               if (copy && !touched)
               {
                 TSNode templateArguments;
                 const std::string_view method =
                     kind(up) == Kind::FieldExpression &&
                             same(field(up, "argument"), node)
                         ? f.calleeName(parent(up), templateArguments)
                         : std::string_view{};
                 touched = kind(up) == Kind::ArgumentList ||
                           method == "addComponent" || method == "addTag";
               }

               return touched ? Next::Stop : Next::Descend;
             });
    return touched;
  }

  // row-lookup on a loop over `row` (rowOf()); a loop over a variable bound
  // to the list, or over a helper's, is reported without a fix.
  void rowLookup(TSNode loop, const Row& row)
  {
    const TSNode declarator = field(loop, "declarator");
    const std::string_view entity = f.declaredName(declarator);
    const TSNode body = field(loop, "body");

    if (entity.empty() || ts_node_is_null(body) || row.everything)
      return;

    const std::vector<Bound>& bound = row.bound;

    // The lookups on the loop's own entity of components its row binds.
    std::vector<RowUse> uses;
    bool inLambda = false;

    for (const TSNode call : f.lookups)
    {
      if (!within(call, body))
        continue;

      Lookup lookup;

      if (!lookupOf(call, lookup) || kind(lookup.entity) != Kind::Identifier ||
          text(lookup.entity) != entity ||
          !same(declarationOf(lookup.entity, entity), loop))
        continue;

      for (std::size_t i = 0; i < bound.size(); ++i)
        // A const term's binding stands in only for a const lookup.
        if (sameSpelling(
                unconst(bound[i].spelling), unconst(text(lookup.type))) &&
            (unconst(bound[i].spelling) == trimmed(bound[i].spelling) ||
             unconst(text(lookup.type)) != trimmed(text(lookup.type))))
        {
          uses.push_back({call, i});
          inLambda = inLambda || inLambdaWithin(call, body);
          break;
        }
    }

    if (uses.empty())
      return;

    // Can it be fixed: a list written in the loop, an entity the row can
    // give, no lookup in a lambda?
    std::vector<TextEdit> fix;

    if (row.inPlace && !inLambda && unpackableEntity(loop, entity))
      fixRow(loop, row, entity, uses, fix);

    for (const RowUse& use : uses)
    {
      Lookup lookup;
      lookupOf(use.call, lookup);
      const std::string type = tidy(text(lookup.type));
      const std::string message =
          "This looks " + type +
          " up on the loop's own entity, whose row "
          "already has it. Unpack the row instead, as in for (auto [" +
          std::string(entity) + ", ...] : ...).";

      if (fix.empty())
        f.report(RuleId::RowLookup, use.call, message);
      else
        f.report(RuleId::RowLookup, use.call, message, "Unpack the row", fix);
    }
  }

  // Whether a loop's entity can be a row's: a handle by value or reference
  // (`sfs::Entity` or `auto`), never assigned or address-taken, nor, held by
  // value, passed where it may change (a row's entity is a const reference).
  bool unpackableEntity(TSNode loop, std::string_view entity) const
  {
    const TSNode declarator = field(loop, "declarator");
    const TSNode entityType = typeOf(loop);
    const bool placeholder =
        std::strcmp(typeName(entityType), "placeholder_type_specifier") == 0;
    const bool handle = kind(declarator) == Kind::Identifier ||
                        (kind(declarator) == Kind::ReferenceDeclarator &&
                         !text(declarator).starts_with("&&"));
    return handle &&
           (placeholder || (!ts_node_is_null(entityType) &&
                            f.isSfsNameAt(loop, text(entityType), "Entity"))) &&
           !entityTouched(field(loop, "body"),
                          entity,
                          kind(declarator) == Kind::Identifier);
  }

  // Names the bound terms a row's header binds (`bind`): a name given and
  // `lent` stays, the others are made from their types. False when a made
  // name is taken in the loop, or two names clash.
  bool nameRow(TSNode loop,
               std::string_view entity,
               const std::vector<Bound>& bound,
               const std::vector<bool>& bind,
               const std::vector<bool>& lent,
               std::vector<std::string>& names) const
  {
    for (std::size_t i = 0; i < bound.size(); ++i)
    {
      if (!bind[i])
        continue;

      if (names[i].empty())
        names[i] = nameFor(bound[i].spelling);

      if (names[i].empty() || names[i] == entity)
        return false;

      // A name from a type mustn't mean anything else in the loop.
      if (!lent[i] && mentions(loop, names[i]))
        return false;

      for (std::size_t j = 0; j < i; ++j)
        if (bind[j] && names[j] == names[i])
          return false;
    }

    return true;
  }

  // One component a loop's header binds: its name, its term's spelling, and
  // whether it's an Any member (bound as a pointer).
  struct Binding
  {
    std::string name;
    std::string_view spelling;
    bool any;
  };

  // The structured binding a range-for unpacks its rows into, through a
  // reference declarator (`const auto& [e, a]`); null when it doesn't unpack.
  TSNode unpackingOf(TSNode loop) const
  {
    TSNode declarator = field(loop, "declarator");

    if (kind(declarator) == Kind::ReferenceDeclarator)
      declarator = namedChild(declarator, namedCount(declarator) - 1);

    return kind(declarator) == Kind::StructuredBindingDeclarator ? declarator
                                                                 : TSNode{};
  }

  // Whether `scope` may read `name` outside the nodes `skipped`: any token
  // spelled so (in a lambda, a macro's arguments or definition, sizeof or
  // decltype too), comments and members named alike (`x.name`) aside.
  bool readsName(TSNode scope,
                 std::string_view name,
                 const std::vector<TSNode>& skipped = {}) const
  {
    bool found = false;
    walkTree(scope,
             [&](TSNode node)
             {
               if (kind(node) == Kind::Comment ||
                   std::any_of(skipped.begin(),
                               skipped.end(),
                               [&](TSNode skip) { return same(node, skip); }))
                 return Next::Skip;

               // A macro defined in the scope is one token: any word of it
               // spelled so may be a use.
               if (isType(node, "preproc_arg"))
               {
                 found = mentionsWord(text(node), name);
                 return found ? Next::Stop : Next::Skip;
               }

               if (namedCount(node) > 0 || !ts_node_is_named(node) ||
                   text(node) != name)
                 return Next::Descend;

               const TSNode up = parent(node);
               found = kind(node) != Kind::FieldIdentifier ||
                       kind(up) != Kind::FieldExpression ||
                       !same(field(up, "field"), node);
               return found ? Next::Stop : Next::Descend;
             });
    return found;
  }

  // Whether `.components()` can follow a loop's range: it's the list's call
  // itself, or a variable holding the call's view (declared `auto` or as a
  // QueryView, not as a vector).
  bool takesComponents(TSNode loop, const Row& row) const
  {
    if (row.inPlace)
      return true;

    const TSNode range = field(loop, "right");

    if (kind(range) != Kind::Identifier)
      return false;

    const TSNode declaration = declarationOf(loop, text(range));
    return same(field(field(declaration, "declarator"), "value"), row.range) &&
           viewType(typeOf(declaration));
  }

  // Where a range-for's loop variable starts: its type, after a C++20
  // init-statement, which stays.
  uint32_t headerStart(TSNode loop) const
  {
    TSNode first = namedChild(loop, 0);

    if (same(first, field(loop, "initializer")))
      first = nextNamed(first);

    return start(first);
  }

  // The edits making a loop's header bind `bound`, its row's components in
  // term order, with `entity` first (`auto [entity, names]`), or, when
  // `entity` is empty, without it: `T& name` for one required component,
  // which the row converts to, else `auto [names]` over the range's
  // `components()`. A loop that unpacks already keeps its qualifiers. False
  // (nothing added) when the components can't be had without the entity.
  bool rowHeader(TSNode loop,
                 const Row& row,
                 std::string_view entity,
                 const std::vector<Binding>& bound,
                 std::vector<TextEdit>& fix)
  {
    const uint32_t from = headerStart(loop);
    const uint32_t to = end(field(loop, "declarator"));

    if (entity.empty() && bound.size() == 1 && !bound[0].any)
    {
      fix.push_back(fileLines().edit(
          from, to, tidy(bound[0].spelling) + "& " + bound[0].name));
      return true;
    }

    if (entity.empty() && !takesComponents(loop, row))
      return false;

    std::string names(entity);

    for (const Binding& binding : bound)
      names += (names.empty() ? "" : ", ") + binding.name;

    if (const TSNode unpacking = unpackingOf(loop); !ts_node_is_null(unpacking))
      fix.push_back(replace(unpacking, "[" + names + "]"));
    else
      fix.push_back(fileLines().edit(from, to, "auto [" + names + "]"));

    if (entity.empty())
    {
      const uint32_t after = end(field(loop, "right"));
      fix.push_back(fileLines().edit(after, after, ".components()"));
    }

    return true;
  }

  // The fix of a loop whose lookups go: its header unpacks the row, the
  // references bound to lookups become bindings, and the other lookups read
  // their binding.
  void fixRow(TSNode loop,
              const Row& row,
              std::string_view entity,
              const std::vector<RowUse>& uses,
              std::vector<TextEdit>& fix)
  {
    // A typed list's row binds every term it lists; the system's own list,
    // and the registered terms a typed system list leaves out, only those
    // used (an Any member's whole group).
    const std::vector<Bound>& bound = row.bound;
    std::vector<bool> bind(bound.size());

    for (std::size_t i = 0; i < bound.size(); ++i)
      bind[i] = !row.untyped && !bound[i].implied;

    for (const RowUse& use : uses)
    {
      bind[use.term] = true;

      if (bound[use.term].any)
        for (std::size_t i = 0; i < bound.size(); ++i)
          bind[i] = bind[i] ||
                    (bound[i].any && bound[i].group == bound[use.term].group);
    }

    // A With member it binds leaves its group, which must be written in the
    // list itself.
    for (std::size_t i = 0; i < bound.size(); ++i)
      if (bind[i] && bound[i].with && ts_node_is_null(withGroupOf(row, i)))
        return;

    // Names: a reference bound to a lookup (`T& n = v.getComponent<T>()`) in
    // a block or an if's init-statement lends its own, when nothing else in
    // the loop goes by it; the declaration goes.
    std::vector<std::string> names(bound.size());
    std::vector<bool> lent(bound.size(), false);
    std::vector<TSNode> removed;

    for (const RowUse& use : uses)
    {
      const TSNode declaration = boundDeclaration(use.call);
      const Kind holder = kind(parent(declaration));

      if (ts_node_is_null(declaration) || bound[use.term].any ||
          lent[use.term] ||
          (holder != Kind::CompoundStatement && holder != Kind::InitStatement))
        continue;

      std::string name(f.declaredName(field(declaration, "declarator")));
      const TSNode scope = scopeOfStatement(declaration);

      if (name.empty() || mentions(loop, name, scope) ||
          mentionsBetween(scope, name, start(scope), start(declaration)))
        continue;

      names[use.term] = std::move(name);
      lent[use.term] = true;
      removed.push_back(declaration);
    }

    if (!nameRow(loop, entity, bound, bind, lent, names))
      return;

    // The entity stays only if the body reads it besides the lookups that go.
    std::vector<Binding> header;

    for (std::size_t i = 0; i < bound.size(); ++i)
      if (bind[i])
        header.push_back({names[i], bound[i].spelling, bound[i].any});

    std::vector<TSNode> going = removed;

    for (const RowUse& use : uses)
      going.push_back(use.call);

    if (readsName(field(loop, "body"), entity, going) ||
        !rowHeader(loop, row, {}, header, fix))
      rowHeader(loop, row, entity, header, fix);

    // The terms the list gains: all it binds for the system's own list, the
    // implied ones used for a typed one. An Any group is written once.
    std::string list;
    std::vector<std::string_view> groups;

    for (std::size_t i = 0; i < bound.size(); ++i)
    {
      if (!bind[i] || (!row.untyped && !bound[i].implied))
        continue;

      std::string_view term = bound[i].spelling;

      if (bound[i].any)
      {
        if (std::find(groups.begin(), groups.end(), bound[i].group) !=
            groups.end())
          continue;

        groups.push_back(bound[i].group);
        term = bound[i].group;
      }

      list += (list.empty() ? "" : ", ") + tidy(term);
    }

    if (row.untyped)
    {
      TSNode name = field(row.range, "function");

      if (kind(name) == Kind::FieldExpression)
        name = field(name, "field");

      fix.push_back(replace(name, "getEntities<" + list + ">"));
    }
    else if (std::any_of(bound.begin(),
                         bound.end(),
                         [&](const Bound& each)
                         { return each.with && bind[&each - bound.data()]; }))
      fix.push_back(withoutWithMembers(row, bind, list));
    else if (!list.empty())
    {
      const uint32_t close = end(row.terms) - 1;
      fix.push_back(fileLines().edit(close, close, ", " + list));
    }

    for (const TSNode statement : removed)
    {
      const TSNode init = parent(statement);

      if (kind(init) == Kind::InitStatement)
        fix.push_back(
            fileLines().edit(start(init), start(nextNamed(init)), {}));
      else
        fix.push_back(removeStatement(statement));
    }

    for (const RowUse& use : uses)
    {
      bool gone = false;

      for (const TSNode statement : removed)
        gone = gone || within(use.call, statement);

      if (!gone)
        readThrough(use.call, names[use.term], bound[use.term].any, fix);
    }
  }

  // The With group, written in the row's own term list, that the With member
  // bound[index] is in; null when it's written elsewhere (an alias, a Query
  // list).
  TSNode withGroupOf(const Row& row, std::size_t index) const
  {
    const std::string_view group = row.bound[index].group;

    for (uint32_t i = 0; i < namedCount(row.terms); ++i)
    {
      const TSNode term = namedChild(row.terms, i);

      if (group.data() == f.source.data() + start(term))
        return term;
    }

    return {};
  }

  // The edit rewriting a row's term list with the With members it now binds
  // (`bind`) out of their groups (a group left empty goes) and `added`, the
  // terms that bind them, at its end.
  TextEdit withoutWithMembers(const Row& row,
                              const std::vector<bool>& bind,
                              std::string_view added)
  {
    std::string list;

    for (uint32_t i = 0; i < namedCount(row.terms); ++i)
    {
      const TSNode term = namedChild(row.terms, i);
      const std::string_view written = text(term);
      std::string_view inner;
      std::string kept;

      if (f.wrapperOfText(term, written, inner) != Wrapper::With)
        kept = written;
      else
      {
        std::string members;

        for (const std::string_view member : splitTerms(inner))
        {
          const bool leaves = std::any_of(
              row.bound.begin(),
              row.bound.end(),
              [&](const Bound& each)
              {
                return each.with && bind[&each - row.bound.data()] &&
                       each.spelling.data() == member.data();
              });

          if (!leaves)
            members += (members.empty() ? "" : ", ") + std::string(member);
        }

        if (!members.empty())
          kept = std::string(written.substr(0, written.find('<'))) + "<" +
                 members + ">";
      }

      if (!kept.empty())
        list += (list.empty() ? "" : ", ") + kept;
    }

    list += (list.empty() ? "" : ", ") + std::string(added);
    return fileLines().edit(start(row.terms) + 1, end(row.terms) - 1, list);
  }

  // -------------------------------------------------------- filter-in-loop

  // Whether a row names a component, bound, as an Any member or excluded.
  // Spellings match whole or by their last names, so `sfs::Door` and
  // `Door` are taken for one type.
  bool rowNames(const Row& row, std::string_view type) const
  {
    const auto alike = [&](std::string_view term)
    { return sameType(term, type); };
    return std::any_of(row.bound.begin(),
                       row.bound.end(),
                       [&](const Bound& b) { return alike(b.spelling); }) ||
           std::any_of(row.excluded.begin(), row.excluded.end(), alike);
  }

  // Whether `node`, through parentheses, is a getComponent<T>() or
  // hasComponent<T>() of the loop's own entity; `out` gets it.
  bool loopLookup(TSNode node,
                  TSNode loop,
                  std::string_view entity,
                  Lookup& out) const
  {
    node = unparenthesised(node);

    if (kind(node) != Kind::CallExpression || !lookupOf(node, out))
      return false;

    const std::string_view name = text(out.name);
    return (name == "getComponent" || name == "hasComponent") &&
           kind(out.entity) == Kind::Identifier && text(out.entity) == entity &&
           same(declarationOf(out.entity, entity), loop);
  }

  // What a condition operand tests to be non-null: `x` of `x`,
  // `x != nullptr` or `nullptr != x`, through parentheses.
  TSNode nonNull(TSNode node) const
  {
    node = unparenthesised(node);

    if (!isBinary(node, "!="))
      return node;

    const TSNode left = unparenthesised(field(node, "left"));
    const TSNode right = unparenthesised(field(node, "right"));

    if (text(right) == "nullptr")
      return left;

    return text(left) == "nullptr" ? right : TSNode{};
  }

  // Whether `scope` adds or removes the component `type` on any entity: a
  // component or tag call of it, or for a relationship R, addRelation<R>,
  // removeRelation<R> and clearRelations<R> (an entity's or the registry's).
  bool changesMembership(TSNode scope, std::string_view type) const
  {
    const std::string_view plain = lastName(unconst(type));
    bool changes = false;
    walkTree(
        scope,
        [&](TSNode node)
        {
          if (kind(node) != Kind::CallExpression)
            return Next::Descend;

          TSNode templateArguments;
          const std::string_view name = f.calleeName(node, templateArguments);
          const bool component = name == "addComponent" || name == "addTag" ||
                                 name == "removeComponent";
          const bool relation = name == "addRelation" ||
                                name == "removeRelation" ||
                                name == "clearRelations";

          if (!component && !relation)
            return Next::Descend;

          const uint32_t count = ts_node_is_null(templateArguments)
                                     ? 0
                                     : namedCount(templateArguments);

          for (uint32_t i = 0; i < count && !changes; ++i)
            changes =
                lastName(trimmed(text(namedChild(templateArguments, i)))) ==
                plain;

          return changes ? Next::Stop : Next::Descend;
        });
    return changes;
  }

  // For a declaration of one variable set from a lookup of the loop's own
  // entity (`const T* t = e.getComponent<T>();`): the lookup, and the name.
  bool declaresLookup(TSNode declaration,
                      TSNode loop,
                      std::string_view entity,
                      Lookup& out,
                      std::string_view& name) const
  {
    const TSNode only = field(declaration, "declarator");

    if (kind(declaration) != Kind::Declaration ||
        declaratorCount(declaration) != 1 || kind(only) != Kind::InitDeclarator)
      return false;

    name = f.declaredName(only);
    return !name.empty() && loopLookup(field(only, "value"), loop, entity, out);
  }

  // Whether a condition operand tests that a component is missing: `!t` or
  // `t == nullptr` for a variable `names[i]` set from `declared[i]`, or `!`
  // or `== nullptr` of a lookup of the loop's own entity. `out` gets it.
  bool missingTest(TSNode node,
                   TSNode loop,
                   std::string_view entity,
                   Lookup& out) const
  {
    node = unparenthesised(node);
    TSNode tested{};

    if (isNot(node))
      tested = unparenthesised(field(node, "argument"));
    else if (isBinary(node, "=="))
    {
      const TSNode left = unparenthesised(field(node, "left"));
      const TSNode right = unparenthesised(field(node, "right"));
      const TSNode leftNull = text(left) == "nullptr" ? right : TSNode{};
      tested = text(right) == "nullptr" ? left : leftNull;
    }

    if (kind(tested) == Kind::Identifier)
    {
      for (std::size_t i = 0; i < m_declaredNames.size(); ++i)
        if (m_declaredNames[i] == text(tested))
        {
          out = m_declared[i];
          return true;
        }

      return false;
    }

    return !ts_node_is_null(tested) && loopLookup(tested, loop, entity, out);
  }

  // Whether `node` is an if statement without an else, not constexpr or
  // consteval.
  bool plainIf(TSNode node) const
  {
    return kind(node) == Kind::IfStatement &&
           ts_node_is_null(field(node, "alternative")) &&
           !spelledAs(text(node), {"if", "constexpr"}, false) &&
           !spelledAs(text(node), {"if", "consteval"}, false);
  }

  /*
   * filter-in-loop: a loop over `row` that skips the entities without a
   * component the row doesn't name. Its body is either one `if`, with no
   * else, that runs only when the loop's own entity has it (`if (T* t =
   * e.getComponent<T>())`, `if (T* t = ...; t && REST)`, or lookups and
   * hasComponent tests as `&&` operands of the condition); or a block that
   * opens with lookups of the entity (`const T* t = e.getComponent<T>();`)
   * and then `if (...) continue;`, with `!t`, `t == nullptr` or a negated
   * lookup or hasComponent among the `||` operands. The operands tested
   * before the last of them must be free of side effects, since they run
   * for the entities a list naming it would leave out. Not when the body
   * adds or removes one of them, which such a list mustn't see while it's
   * gone through; nor, for a lookup, where a component being removed is
   * still found (inRemovalHook()).
   */
  void filterInLoop(TSNode loop, const Row& row)
  {
    const TSNode declarator = field(loop, "declarator");
    const bool unpacked = kind(declarator) == Kind::StructuredBindingDeclarator;
    const std::string_view entity =
        unpacked ? text(namedChild(declarator, 0)) : f.declaredName(declarator);
    const TSNode body = field(loop, "body");

    if (entity.empty() || ts_node_is_null(body) || row.unknownTerms)
      return;

    statementsOf(body, m_statements);

    // The lookups of components the row doesn't name that the loop needs to
    // go on, and for the one-if form the if, the pointer its condition
    // declares, and whether the condition is that test alone.
    m_needed.clear();
    const bool removing = inRemovalHook(loop);
    const auto need = [&](const Lookup& lookup)
    {
      const std::string_view type = text(lookup.type);

      if (type.ends_with("...") || rowNames(row, type) ||
          (removing && text(lookup.name) == "getComponent"))
        return false;

      m_needed.push_back(lookup);
      return true;
    };
    // The operands before the last needed one run for every entity.
    const auto pureBefore = [&](std::size_t last)
    {
      for (std::size_t i = 0; i < last; ++i)
        if (!sideEffectFree(m_terms[i]))
          return false;

      return true;
    };
    TSNode statement{};
    TSNode declaration{};
    bool whole = false;
    m_terms.clear();

    if (m_statements.size() == 1 && plainIf(m_statements[0]))
    {
      statement = m_statements[0];
      const TSNode condition = field(statement, "condition");
      const TSNode init = field(condition, "initializer");
      const TSNode value = field(condition, "value");
      Lookup lookup;

      if (kind(value) == Kind::Declaration)
      {
        // `T* t = e.getComponent<T>()`
        if (!ts_node_is_null(init) ||
            !loopLookup(field(value, "value"), loop, entity, lookup))
          return;

        declaration = value;
        whole = true;
        need(lookup);
      }
      else if (!ts_node_is_null(init))
      {
        // `T* t = e.getComponent<T>(); t && ...`
        std::string_view name;

        if (namedCount(init) != 1 ||
            !declaresLookup(namedChild(init, 0), loop, entity, lookup, name))
          return;

        declaration = namedChild(init, 0);
        operands(value, "&&", m_terms);

        for (std::size_t i = 0; i < m_terms.size(); ++i)
        {
          const TSNode tested = nonNull(m_terms[i]);

          if (kind(tested) == Kind::Identifier && text(tested) == name)
          {
            if (pureBefore(i))
              need(lookup);

            break;
          }
        }

        whole = m_terms.size() == 1;
      }
      else
      {
        operands(value, "&&", m_terms);
        std::size_t last = 0;

        for (std::size_t i = 0; i < m_terms.size(); ++i)
          if (loopLookup(nonNull(m_terms[i]), loop, entity, lookup) &&
              need(lookup))
            last = i;

        if (!pureBefore(last))
          return;

        whole = m_terms.size() == 1;
      }
    }
    else if (kind(body) == Kind::CompoundStatement)
    {
      // Lookups, then `if (...) continue;`.
      m_declared.clear();
      m_declaredNames.clear();
      std::size_t at = 0;
      Lookup lookup;
      std::string_view name;

      for (; at < m_statements.size() &&
             declaresLookup(m_statements[at], loop, entity, lookup, name);
           ++at)
      {
        m_declared.push_back(lookup);
        m_declaredNames.push_back(name);
      }

      if (at == m_statements.size() || !plainIf(m_statements[at]))
        return;

      const TSNode test = m_statements[at];
      const TSNode condition = field(test, "condition");
      const TSNode value = field(condition, "value");
      TSNode jump = field(test, "consequence");

      if (kind(jump) == Kind::CompoundStatement)
        jump = soleStatement(jump);

      if (!ts_node_is_null(field(condition, "initializer")) ||
          kind(value) == Kind::Declaration ||
          kind(jump) != Kind::ContinueStatement)
        return;

      operands(value, "||", m_terms);
      std::size_t last = 0;

      for (std::size_t i = 0; i < m_terms.size(); ++i)
        if (missingTest(m_terms[i], loop, entity, lookup) && need(lookup))
          last = i;

      if (!pureBefore(last))
        return;
    }

    if (m_needed.empty())
      return;

    // Each component once, in the order the loop tests them.
    std::vector<std::string> shown;

    for (const Lookup& lookup : m_needed)
    {
      const std::string_view type = text(lookup.type);

      if (changesMembership(body, type))
        return;

      if (std::none_of(shown.begin(),
                       shown.end(),
                       [&](const std::string& known)
                       { return sameType(known, type); }))
        shown.push_back(tidy(unconst(type)));
    }

    std::string without;
    std::string listed;

    for (std::size_t i = 0; i < shown.size(); ++i)
    {
      if (i > 0)
      {
        without += i + 1 == shown.size() ? " or " : ", ";
        listed += i + 1 == shown.size() ? " and " : ", ";
      }

      const char first = lastName(shown[i]).front();
      without += std::string_view("AEIOU").find(first) != std::string_view::npos
                     ? "an "
                     : "a ";
      without += shown[i];
      listed += shown[i];
    }

    const std::string have = shown.size() == 1 ? "one." : "them.";

    // A query or a hierarchy walk written in the loop takes the components in
    // its terms; a shared list (a helper's or a variable's) or a system's own
    // isn't changed for one loop.
    TSNode templateArguments;
    const bool query =
        row.walk || (!row.untyped && !row.everything &&
                     f.calleeName(row.range, templateArguments) == "query");
    const std::string into = row.walk ? "the walk's terms" : "the query";
    std::string message;

    if (row.everything)
      message = "This loop goes through every entity and skips those without " +
                without + ". Go through a query that lists " + listed +
                " instead; a query leaves out entities created this frame "
                "and not yet added, so check the loop doesn't need those.";
    else
    {
      const std::string_view from = query ? "in the query" : "of the system";
      message = "This loop goes through every entity " +
                std::string(row.walk ? "in the walk" : from) +
                " and skips those without " + without + ". ";

      if (query && row.inPlace)
        message += "Add " + listed + " to " + into +
                   " so it only visits the entities that have " + have;
      else
        message += "Go through a query that also lists " + listed +
                   " so it only visits the entities that have " + have;
    }

    std::vector<TextEdit> fix;

    if (query && row.inPlace && whole && m_needed.size() == 1 &&
        !ts_node_is_null(statement))
      fixFilter(loop,
                row,
                statement,
                declaration,
                text(m_needed[0].type),
                entity,
                unpacked,
                fix);

    // On the loop's `for`, where an sfs-ignore above or beside the loop finds
    // it.
    const TSNode at = nthChild(loop, 0);

    if (fix.empty())
      f.report(RuleId::FilterInLoop, at, std::move(message));
    else
      f.report(RuleId::FilterInLoop,
               at,
               std::move(message),
               "Add " + shown[0] + " to " + into,
               std::move(fix));
  }

  // Whether evaluating `node` changes nothing: no assignment, `++` or `--`,
  // `new` or `delete`, and no call but an entity's lookups and tests
  // (getComponent, hasComponent, isValid, matches).
  bool sideEffectFree(TSNode node) const
  {
    bool pure = true;
    walkTree(node,
             [&](TSNode inner)
             {
               const Kind k = kind(inner);
               const std::string_view type = typeName(inner);
               TSNode templateArguments;
               const std::string_view callee =
                   k == Kind::CallExpression
                       ? f.calleeName(inner, templateArguments)
                       : std::string_view{};
               pure = k != Kind::AssignmentExpression &&
                      k != Kind::UpdateExpression && type != "new_expression" &&
                      type != "delete_expression" &&
                      (k != Kind::CallExpression || callee == "getComponent" ||
                       callee == "hasComponent" || callee == "isValid" ||
                       callee == "matches");
               return pure ? Next::Descend : Next::Stop;
             });
    return pure;
  }

  /*
   * The fix of filter-in-loop for a query or hierarchy walk written in the
   * loop: T joins its terms, the if goes, and its body becomes the loop's. A
   * pointer the condition declared becomes the row's binding of T (`t->` to
   * `t.`, `*t` to `t`, other uses `&t`), so the loop unpacks its row. No fix
   * when a use can't be rewritten exactly (assigned, address taken, in a
   * lambda, redeclared, a const pointer passed on), a comment would go, or a
   * binding name is taken.
   */
  void fixFilter(TSNode loop,
                 const Row& row,
                 TSNode statement,
                 TSNode declaration,
                 std::string_view type,
                 std::string_view entity,
                 bool unpacked,
                 std::vector<TextEdit>& fix)
  {
    const TSNode body = field(loop, "body");
    const TSNode consequence = field(statement, "consequence");
    bool comment = false;
    walkTree(body,
             [&](TSNode node)
             {
               if (same(node, consequence))
                 return Next::Skip;

               comment = kind(node) == Kind::Comment;
               return comment ? Next::Stop : Next::Descend;
             });
    // Re-indenting would change a raw string's text or a continued line.
    bool verbatim = false;
    walkTree(consequence,
             [&](TSNode node)
             {
               verbatim =
                   std::string_view(typeName(node)) == "raw_string_literal";
               return verbatim ? Next::Stop : Next::Descend;
             });
    const std::string_view moving = text(consequence);

    if (comment || verbatim || ts_node_is_null(consequence) ||
        moving.find("\\\n") != std::string_view::npos ||
        moving.find("\\\r\n") != std::string_view::npos)
      return;

    // The pointer's uses, rewritten to read the binding: byte ranges in the
    // consequence, in order.
    struct Use
    {
      uint32_t from, to;
      std::string text;
    };
    std::vector<Use> uses;
    std::string name;

    if (!ts_node_is_null(declaration))
    {
      TSNode pointer = field(declaration, "declarator");

      if (kind(pointer) == Kind::InitDeclarator)
        pointer = field(pointer, "declarator");

      if (kind(pointer) != Kind::PointerDeclarator)
        return;

      name = f.declaredName(pointer);
      const bool constant = constType(declaration);
      bool ok = !name.empty();
      walkTree(consequence,
               [&](TSNode node)
               {
                 if (kind(node) != Kind::Identifier || text(node) != name)
                   return Next::Descend;

                 const TSNode up = parent(node);

                 if (declaresHere(node) || inLambdaWithin(node, consequence) ||
                     kind(up) == Kind::QualifiedIdentifier ||
                     kind(up) == Kind::UpdateExpression ||
                     (kind(up) == Kind::AssignmentExpression &&
                      same(field(up, "left"), node)))
                   ok = false;
                 else if (kind(up) == Kind::FieldExpression &&
                          same(field(up, "argument"), node))
                 {
                   const TSNode op = operatorOf(up);
                   ok = text(op) == "->";
                   uses.push_back({start(op), end(op), "."});
                 }
                 else if (kind(up) == Kind::PointerExpression &&
                          same(field(up, "argument"), node))
                 {
                   ok = text(field(up, "operator")) == "*";
                   uses.push_back({start(up), end(up), name});
                 }
                 else if (constant)
                   ok = false;
                 else
                   uses.push_back(
                       {start(node),
                        end(node),
                        postfixObject(node) ? "(&" + name + ")" : "&" + name});

                 return ok ? Next::Descend : Next::Stop;
               });

      if (!ok)
        return;
    }

    // The header binds T when there's a pointer to bind it to, or when the
    // loop unpacks its row already. The entity stays only if what's left of
    // the body reads it.
    std::vector<Binding> header;
    std::vector<Bound> bound;

    for (const Bound& each : row.bound)
      if (!each.implied)
        bound.push_back(each);

    if (unpacked)
    {
      const TSNode declarator = field(loop, "declarator");
      const uint32_t count = namedCount(declarator);

      if (count != bound.size() + 1)
        return;

      if (name.empty())
      {
        name = nameFor(type);

        if (name.empty() || mentions(loop, name))
          return;
      }

      for (uint32_t i = 0; i < count; ++i)
        if (text(namedChild(declarator, i)) == name)
          return;

      for (uint32_t i = 1; i < count; ++i)
        header.push_back({std::string(text(namedChild(declarator, i))),
                          bound[i - 1].spelling,
                          bound[i - 1].any});
    }
    else if (!name.empty())
    {
      if (!unpackableEntity(loop, entity))
        return;

      bound.push_back({type, false, {}});
      const std::vector<bool> bind(bound.size(), true);
      std::vector<bool> lent(bound.size(), false);
      std::vector<std::string> names(bound.size());
      lent.back() = true;
      names.back() = name;

      if (!nameRow(loop, entity, bound, bind, lent, names))
        return;

      for (std::size_t i = 0; i + 1 < bound.size(); ++i)
        header.push_back({names[i], bound[i].spelling, bound[i].any});
    }

    if (!name.empty())
    {
      header.push_back({name, type, false});

      if (readsName(consequence, entity) ||
          !rowHeader(loop, row, {}, header, fix))
        rowHeader(loop, row, entity, header, fix);
    }

    // T joins the query's terms.
    const uint32_t close = end(row.terms) - 1;
    fix.push_back(fileLines().edit(
        close, close, (namedCount(row.terms) > 0 ? ", " : "") + tidy(type)));

    // The consequence takes the if's place: a block as the loop's body, at
    // the loop's indentation; a statement where the if was.
    const Lines& lines = fileLines();
    const bool block = kind(consequence) == Kind::CompoundStatement;
    const TSNode replaced = block ? body : statement;
    const std::string_view indent =
        lines.indentOf(start(block ? loop : statement));
    const uint32_t from = start(consequence);
    std::string moved =
        lines.startsLine(from)
            ? std::string(f.source.substr(
                  lines.lineStart(from), from - lines.lineStart(from)))
            : std::string(lines.indentOf(from));
    uint32_t at = from;

    for (const Use& use : uses)
    {
      moved += f.source.substr(at, use.from - at);
      moved += use.text;
      at = use.to;
    }

    moved += f.source.substr(at, end(consequence) - at);
    std::string replacement = reindent(moved, indent);

    while (!replacement.empty() && replacement.back() == '\n')
      replacement.pop_back();

    uint32_t replaceFrom = start(replaced);

    if (lines.startsLine(replaceFrom))
      replaceFrom = lines.lineStart(replaceFrom);
    else if (replacement.starts_with(indent))
      replacement.erase(0, indent.size());

    fix.push_back(lines.edit(replaceFrom, end(replaced), replacement));
  }

  // ----------------------------------------------------- unused-row-entity

  // unused-row-entity on a loop over `row` (rowOf()) that unpacks its rows
  // as `[entity, components...]` and never reads the entity: the header
  // binds the components alone (rowHeader()). Not for a system's own list,
  // whose rows bind nothing, or a binding that isn't the row's shape.
  void unusedRowEntity(TSNode loop, const Row& row)
  {
    const TSNode unpacking = unpackingOf(loop);
    const TSNode body = field(loop, "body");

    if (ts_node_is_null(unpacking) || ts_node_is_null(body) || row.everything ||
        row.untyped || row.unknownTerms)
      return;

    std::vector<Binding> header;

    for (const Bound& bound : row.bound)
      if (!bound.implied)
        header.push_back(
            {std::string(text(namedChild(unpacking, header.size() + 1))),
             bound.spelling,
             bound.any});

    const TSNode entity = namedChild(unpacking, 0);

    if (header.empty() || namedCount(unpacking) != header.size() + 1 ||
        kind(entity) != Kind::Identifier || readsName(body, text(entity)))
      return;

    std::vector<TextEdit> fix;
    std::string message =
        "This loop unpacks each row's entity but never uses it. ";

    if (header.size() == 1 && !header[0].any)
      message += "Loop over the " + tidy(unconst(header[0].spelling)) +
                 " alone: `" + tidy(header[0].spelling) + "& " +
                 header[0].name + "`.";
    else
      message += "Loop over the components alone, with `.components()`.";

    if (rowHeader(loop, row, {}, header, fix))
      f.report(RuleId::UnusedRowEntity,
               entity,
               std::move(message),
               "Loop over the components alone",
               std::move(fix));
    else
      f.report(RuleId::UnusedRowEntity, entity, std::move(message));
  }

  // ------------------------------------------------------------- reading

  /*
   * Whether every use of `name` in `scope` from the byte `from` on only reads
   * what it names (readsOnly()): a component or a member of one, or, for
   * `pointer`, a pointer to one. A name declared again inside counts as a
   * use, so a redeclaration is taken as a write.
   */
  bool readsOnlyName(TSNode scope,
                     uint32_t from,
                     std::string_view name,
                     bool pointer,
                     int depth) const
  {
    bool read = true;
    walkTree(scope,
             [&](TSNode node)
             {
               if (end(node) <= from)
                 return Next::Skip;

               if (start(node) < from || kind(node) != Kind::Identifier ||
                   text(node) != name ||
                   kind(parent(node)) == Kind::QualifiedIdentifier)
                 return Next::Descend;

               read = readsOnly(node, pointer, depth);
               return read ? Next::Descend : Next::Stop;
             });
    return read;
  }

  /*
   * Whether the code around `node`, an expression that is a component (or,
   * for `pointer`, a pointer to one), only reads it, so it would compile and
   * do the same were the component const. Through parentheses, a branch of
   * `?:`, `->` or `*` on the pointer and `.` on the component and its
   * members, it's read: tested (the pointer: a condition, `!`, `==`, `!=`,
   * `&&`, `||`, sfs::expect()), as an operand, a condition, an index, a
   * value returned by copy or const reference, a copy's initialiser or a
   * const reference's, the right of an assignment, a range copied or read by
   * const reference, an argument of a std or glm function that only reads,
   * a `static_cast` to a value, or a member's `size()`, `empty()`,
   * `contains()`, `count()` or `length()`. A plain `auto&` bound to it is
   * read when its own uses are. Anything else (an assignment, `++`, a call
   * or argument, `&`, a subscript, `->` on a member, a capture by name, a
   * pointer copied) may change it.
   */
  bool readsOnly(TSNode node, bool pointer, int depth) const
  {
    TSNode top = node;
    bool member = false;

    for (TSNode up = parent(top);; up = parent(top))
    {
      const Kind k = kind(up);

      if (k == Kind::ParenthesizedExpression ||
          (k == Kind::ConditionalExpression &&
           !same(field(up, "condition"), top)))
      {
        top = up;
        continue;
      }

      if (k == Kind::PointerExpression && pointer &&
          text(field(up, "operator")) == "*")
      {
        top = up;
        pointer = false;
        continue;
      }

      if (k != Kind::FieldExpression || !same(field(up, "argument"), top))
        break;

      if (text(operatorOf(up)) != (pointer ? "->" : ".") ||
          kind(field(up, "field")) != Kind::FieldIdentifier)
        return false;

      // A method called on a member: only one that reads it.
      const TSNode call = parent(up);

      if (kind(call) == Kind::CallExpression &&
          same(field(call, "function"), up))
        return member && listedIn(READING_MEMBERS, text(field(up, "field")));

      top = up;
      pointer = false;
      member = true;
    }

    const TSNode up = parent(top);

    if (pointer)
      switch (kind(up))
      {
      case Kind::ConditionClause:
        return same(field(up, "value"), top);
      case Kind::ConditionalExpression:
        return true;
      case Kind::UnaryExpression:
        return isNot(up);
      case Kind::BinaryExpression:
      {
        const std::string_view op = text(field(up, "operator"));
        return op == "==" || op == "!=" || op == "&&" || op == "||";
      }
      case Kind::ArgumentList:
        return same(namedChild(up, 0), top) && expectArgument(up) &&
               f.isSfsNameAt(up, text(field(parent(up), "function")), "expect");
      default:
        return false;
      }

    switch (kind(up))
    {
    case Kind::BinaryExpression:
    {
      // `stream >> x` writes x, and `x << y` may be a stream's.
      const std::string_view op = text(field(up, "operator"));
      return op == "<<" ? same(field(up, "right"), top) : op != ">>";
    }
    case Kind::UnaryExpression:
    case Kind::ConditionalExpression:
    case Kind::ExpressionStatement:
      return true;
    case Kind::ConditionClause:
      return same(field(up, "value"), top);
    case Kind::ReturnStatement:
      return returnsCopy(up);
    case Kind::AssignmentExpression:
      return same(field(up, "right"), top);
    case Kind::InitDeclarator:
    case Kind::Declaration:
      return same(field(up, "value"), top) && bindsToRead(up, depth);
    case Kind::ForRangeLoop:
      return same(field(up, "right"), top) && bindsToRead(up, depth);
    case Kind::ArgumentList:
      return readingCall(up);
    default:
      return isType(up, "subscript_argument_list");
    }
  }

  /*
   * Whether what a declaration (or a range-for's variable) makes of a value,
   * `holder` its init declarator, condition declaration or loop, only reads
   * it: a copy (not into a span), a const reference, or a plain `auto&`
   * whose own uses only read.
   */
  bool bindsToRead(TSNode holder, int depth) const
  {
    const bool loop = kind(holder) == Kind::ForRangeLoop;
    const TSNode declaration =
        loop || kind(holder) == Kind::Declaration ? holder : parent(holder);
    const TSNode declarator = field(holder, "declarator");
    const TSNode type = typeOf(declaration);

    if (kind(declaration) != Kind::Declaration && !loop)
      return false;

    switch (kind(declarator))
    {
    case Kind::Identifier:
    case Kind::StructuredBindingDeclarator:
      return text(type).find("span") == std::string_view::npos;
    case Kind::ReferenceDeclarator:
      break;
    default:
      return false;
    }

    if (text(declarator).starts_with("&&"))
      return false;

    if (constType(declaration))
      return true;

    const TSNode name = namedChild(declarator, 0);

    if (trimmed(text(type)) != "auto" || kind(name) != Kind::Identifier ||
        depth >= 3)
      return false;

    return loop ? readsOnlyName(
                      field(holder, "body"), 0, text(name), false, depth + 1)
                : readsOnlyName(scopeOf(declaration),
                                end(declaration),
                                text(name),
                                false,
                                depth + 1);
  }

  // Whether a call only reads its arguments: a std or glm function that
  // does, or a `static_cast` to a value.
  bool readingCall(TSNode arguments) const
  {
    const TSNode call = parent(arguments);

    if (kind(call) != Kind::CallExpression)
      return false;

    const TSNode function = field(call, "function");
    std::string_view name = text(function);

    if (kind(function) == Kind::TemplateFunction &&
        text(field(function, "name")) == "static_cast")
    {
      const std::string_view type = text(field(function, "arguments"));
      return type.find('&') == std::string_view::npos &&
             type.find('*') == std::string_view::npos;
    }

    if (const std::size_t open = name.find('<'); open != std::string_view::npos)
      name = name.substr(0, open);

    return listedIn(READING_FUNCTIONS, trimmed(name));
  }

  // Whether a return statement's value is returned by copy or by const
  // reference: the function or lambda around it returns a value, not a span
  // or a pointer, or a const reference; a lambda without a return type
  // returns a copy.
  bool returnsCopy(TSNode statement) const
  {
    const TSNode function = functionOf(statement);
    const bool lambda = kind(function) == Kind::LambdaExpression;
    const TSNode declarator = field(function, "declarator");
    TSNode trailing{};

    for (uint32_t i = 0; i < namedCount(declarator); ++i)
      if (isType(namedChild(declarator, i), "trailing_return_type"))
        trailing = namedChild(declarator, i);

    const std::string_view returned =
        ts_node_is_null(trailing) ? text(typeOf(function)) : text(trailing);

    if (returned.find("decltype") != std::string_view::npos ||
        returned.find("span") != std::string_view::npos ||
        returned.find('*') != std::string_view::npos)
      return false;

    if (!ts_node_is_null(trailing))
      return returned.find('&') == std::string_view::npos ||
             trimmed(text(namedChild(trailing, 0))).starts_with("const ");

    if (lambda)
      return true;

    if (kind(function) != Kind::FunctionDefinition)
      return false;

    return kind(declarator) == Kind::FunctionDeclarator ||
           (kind(declarator) == Kind::ReferenceDeclarator &&
            !text(declarator).starts_with("&&") && constType(function) &&
            kind(namedChild(declarator, 0)) == Kind::FunctionDeclarator);
  }

  // The scope a block-level declaration's name reaches to the end of
  // (scopeOfStatement()), a `case`'s being its whole switch.
  TSNode scopeOf(TSNode declaration) const
  {
    const TSNode scope = scopeOfStatement(declaration);
    return isType(scope, "case_statement") ? parent(scope) : scope;
  }

  // ---------------------------------------------------- row-component-copy

  // row-component-copy on a loop over a query's view or a typed walk (rowOf())
  // of one required component whose loop variable copies it (`T t`, the row
  // converting to T). A copy the body only reads is read in place: the fix
  // binds `const T&`. A written one may be scratch on purpose, so it's
  // reported without a fix, and not at all for a const term, whose rows
  // can't be written.
  void rowComponentCopy(TSNode loop, const Row& row)
  {
    const TSNode declarator = field(loop, "declarator");
    const TSNode type = typeOf(loop);
    const TSNode body = field(loop, "body");

    if (kind(declarator) != Kind::Identifier || ts_node_is_null(body) ||
        row.everything || row.untyped || row.unknownTerms ||
        std::strcmp(typeName(type), "placeholder_type_specifier") == 0 ||
        !takesComponents(loop, row))
      return;

    const Bound* sole = nullptr;

    for (const Bound& bound : row.bound)
      if (!bound.implied)
      {
        if (sole)
          return;

        sole = &bound;
      }

    if (!sole || sole->any || !sameType(text(type), sole->spelling))
      return;

    const std::string spelled = tidy(unconst(text(type)));
    const std::string name(text(declarator));

    if (constType(loop) || readsOnlyName(body, 0, name, false, 0))
    {
      std::vector<TextEdit> fix{
          fileLines().edit(headerStart(loop),
                           end(declarator),
                           "const " + spelled + "& " + name)};
      f.report(RuleId::RowComponentCopy,
               declarator,
               "This loop copies each " + spelled +
                   " but only reads it. Read it in place with const " +
                   spelled + "&.",
               "Read it by const reference",
               std::move(fix));
    }
    else if (unconst(sole->spelling) == trimmed(sole->spelling))
      f.report(RuleId::RowComponentCopy,
               declarator,
               "This loop copies each " + spelled +
                   ", so changes to the copy don't reach the component. If "
                   "the copy is scratch, keep it; otherwise use " +
                   spelled + "&.");
  }

  // ---------------------------------------------------------- mutable-read

  // Whether a type's spelling is const (`const T`, `T const`).
  static bool constSpelled(std::string_view spelled)
  {
    spelled = trimmed(spelled);
    return spelled.starts_with("const ") || spelled.ends_with(" const");
  }

  /*
   * mutable-read on a getComponent<T>() call's pointer or a
   * requireSceneData<T>() call's reference (`call`, `type` its T) that is
   * only read: held in one variable declared by it (`T* p`, `auto* p`,
   * `auto p`, a condition's; `T& s`, `auto& s`) whose every use reads
   * (readsOnly()), or one declared const already; or used where it's made
   * (`E.getComponent<T>()->x`, `requireSceneData<T>().x`, a test). The fix
   * takes `const T`, and a pointer or reference variable's type gains
   * `const`.
   */
  void mutableLookup(TSNode call)
  {
    TSNode templateArguments;
    const std::string_view callee = f.calleeName(call, templateArguments);
    const uint32_t arguments = namedCount(field(call, "arguments"));

    const bool lookup = callee == "getComponent";

    if (namedCount(templateArguments) != 1 ||
        !(lookup ? arguments <= 1
                 : callee == "requireSceneData" && arguments == 0))
      return;

    const TSNode type = namedChild(templateArguments, 0);

    if (kind(type) != Kind::TypeDescriptor || constSpelled(text(type)))
      return;

    std::vector<TextEdit> fix{
        fileLines().edit(start(type), start(type), "const ")};
    const TSNode up = parent(call);
    const bool held =
        (kind(up) == Kind::InitDeclarator || kind(up) == Kind::Declaration) &&
        same(field(up, "value"), call);

    if (held ? !heldToRead(up, type, lookup, fix) : !readsOnly(call, lookup, 0))
      return;

    const std::string spelled = tidy(text(type));
    f.report(RuleId::MutableRead,
             call,
             "This only reads " + spelled + ". Take it as const, " +
                 std::string(callee) + "<const " + spelled +
                 ">(), so it's clear the code doesn't change it.",
             "Take " + spelled + " as const",
             std::move(fix));
  }

  /*
   * For mutableLookup(): whether the one variable a declaration (`holder`,
   * its init declarator or a condition's declaration) makes of a call giving
   * `type` is only read, its type T, a const T or `auto`: for a `lookup`
   * (getComponent()), a pointer; otherwise (requireSceneData()), a reference.
   * When its type isn't const already, `fix` gains the edit making it so
   * (`const T*`, `const auto*`, `const T&`, `const auto&`; a plain `auto`
   * deduces a pointer's).
   */
  bool heldToRead(TSNode holder,
                  TSNode type,
                  bool lookup,
                  std::vector<TextEdit>& fix)
  {
    const TSNode declaration =
        kind(holder) == Kind::Declaration ? holder : parent(holder);
    const TSNode declarator = field(holder, "declarator");
    const TSNode declared = typeOf(declaration);
    const bool placeholder = trimmed(text(declared)) == "auto";
    const Kind holds =
        lookup ? Kind::PointerDeclarator : Kind::ReferenceDeclarator;
    const bool indirect = kind(declarator) == holds;
    const TSNode name = indirect ? namedChild(declarator, 0) : declarator;

    if (kind(declaration) != Kind::Declaration ||
        declaratorCount(declaration) != 1 || kind(name) != Kind::Identifier ||
        (indirect && namedCount(declarator) != 1) ||
        (!indirect &&
         (!lookup || !placeholder || kind(declarator) != Kind::Identifier)) ||
        (!placeholder && !sameType(text(declared), text(type))))
      return false;

    const TSNode scope = scopeOf(declaration);

    if (ts_node_is_null(scope) || kind(scope) == Kind::TranslationUnit ||
        kind(scope) == Kind::FieldDeclarationList)
      return false;

    // A const pointer reads whatever it's passed to, unless cast.
    if (constType(declaration))
      return text(scope).find("const_cast") == std::string_view::npos;

    if (!readsOnlyName(scope, end(declaration), text(name), lookup, 0))
      return false;

    if (indirect)
      fix.push_back(
          fileLines().edit(start(declared), start(declared), "const "));

    return true;
  }

  // Whether a query term names a relationship type the project declares
  // (`[[sfs::relationship]]`): it stands for both ends and binds nothing.
  bool relationshipTerm(std::string_view spelled) const
  {
    if (!f.index || !f.index->enabled())
      return false;

    const IndexEntry* entry = f.index->find(lastName(unconst(spelled)));
    return entry && entry->relation;
  }

  /*
   * Whether a query term written at `at` names a component, not a Query alias
   * the rules can't see (which can't be made const): in a project, a type its
   * scripts declare as a component, a class of the file, or an SFS type;
   * outside one (the engine, which declares no aliases), any term the file's
   * aliases don't name.
   */
  bool componentTerm(TSNode at, std::string_view spelled) const
  {
    // A relationship's term binds nothing, so it's never made const.
    if (relationshipTerm(spelled))
      return false;

    if (!f.index || !f.index->enabled())
      return true;

    const std::string_view name = lastName(spelled);

    if (const IndexEntry* entry = f.index->find(name))
      return entry->kind == codegen::TypeKind::Component;

    return f.fileClass(name) || f.isSfsNameAt(at, spelled, name);
  }

  // A range-for over a query<Terms>() or getEntities<Terms>() written in the
  // loop, read by namedRowOf(): its row (m_row) and the names its bound
  // components get.
  struct NamedRow
  {
    bool components{}; // the range is the list's `.components()`
    bool lone{};       // `T& t`: the row converted to its one component
    TSNode entity{};   // the entity's name, unpacked first; null without it
    std::vector<const Bound*> bound; // m_row's bound components, in order
    std::vector<TSNode> names;       // the name each is bound to
  };
  NamedRow m_named;

  /*
   * The row of a range-for over a query<Terms>() or a getEntities<Terms>()
   * written in the loop (`.components()` after it or not), into `named`,
   * when its bound components are named: in `[e, a, b]` (or `[a, b]` over
   * `.components()`), or alone as `T& t` or `const T& t`. Not for a system's
   * untyped list or a walk. It reads the row into m_row.
   */
  bool namedRowOf(TSNode loop, NamedRow& named)
  {
    TSNode range = field(loop, "right");
    TSNode templateArguments;
    named.components = kind(range) == Kind::CallExpression &&
                       namedCount(field(range, "arguments")) == 0 &&
                       f.calleeName(range, templateArguments) == "components" &&
                       ts_node_is_null(templateArguments);

    if (named.components)
      range = f.receiverOf(range);

    if (kind(range) != Kind::CallExpression ||
        ts_node_is_null(field(loop, "body")) || !rowOf(loop, m_row, range) ||
        !m_row.inPlace || m_row.untyped || m_row.walk || m_row.everything ||
        ts_node_is_null(m_row.terms))
      return false;

    named.bound.clear();

    for (const Bound& each : m_row.bound)
      if (!each.implied)
        named.bound.push_back(&each);

    const std::size_t count = named.bound.size();
    const TSNode unpacking = unpackingOf(loop);
    const TSNode declarator = field(loop, "declarator");
    const uint32_t first = named.components ? 0 : 1;
    named.names.assign(count, TSNode{});
    named.entity = TSNode{};
    named.lone = false;

    if (!ts_node_is_null(unpacking))
    {
      if (namedCount(unpacking) != count + first)
        return false;

      if (!named.components)
        named.entity = namedChild(unpacking, 0);

      for (std::size_t i = 0; i < count; ++i)
        named.names[i] =
            namedChild(unpacking, static_cast<uint32_t>(i) + first);

      return true;
    }

    if (named.components || count != 1 || named.bound[0]->any ||
        kind(declarator) != Kind::ReferenceDeclarator ||
        text(declarator).starts_with("&&") ||
        !sameType(text(typeOf(loop)), named.bound[0]->spelling))
      return false;

    named.names[0] = namedChild(declarator, 0);
    named.lone = true;
    return true;
  }

  // The byte where a bound component's term is written in the loop's own
  // term list (m_row.terms), not through an alias; 0 when it isn't.
  uint32_t termAt(const Bound& bound) const
  {
    const std::string_view spelling = bound.spelling;

    if (spelling.data() < f.source.data() ||
        spelling.data() >= f.source.data() + f.source.size())
      return 0;

    const auto at = static_cast<uint32_t>(spelling.data() - f.source.data());
    return at >= start(m_row.terms) && at < end(m_row.terms) ? at : 0;
  }

  /*
   * mutable-read on a loop's named row (namedRowOf()) whose bound required
   * component, or Any member, the body only reads. Terms named through an
   * alias aren't seen, nor a required component the body never uses, which
   * is unused-row-component's. The fix writes the term `const T` (an Any
   * member inside its group), and a lone `T& t` becomes `const T& t`.
   */
  void mutableRow(TSNode loop, const NamedRow& named)
  {
    const TSNode body = field(loop, "body");

    for (std::size_t i = 0; i < named.bound.size(); ++i)
    {
      const Bound& bound = *named.bound[i];
      const std::string_view spelling = bound.spelling;
      const uint32_t at = termAt(bound);
      const TSNode name = named.names[i];

      if (at == 0 || constSpelled(spelling) || kind(name) != Kind::Identifier ||
          !componentTerm(loop, spelling) ||
          (!bound.any && !readsName(body, text(name))))
        continue;

      const bool read =
          named.lone && constType(loop)
              ? text(body).find("const_cast") == std::string_view::npos
              : readsOnlyName(body, 0, text(name), bound.any, 0);

      if (!read)
        continue;

      std::vector<TextEdit> fix{fileLines().edit(at, at, "const ")};

      if (named.lone && !constType(loop))
      {
        const uint32_t from = start(typeOf(loop));
        fix.push_back(fileLines().edit(from, from, "const "));
      }

      const std::string spelled = tidy(spelling);
      const TSNode term = ts_node_descendant_for_byte_range(
          m_row.terms, at, at + static_cast<uint32_t>(spelling.size()));
      f.report(RuleId::MutableRead,
               term,
               "This loop only reads " + spelled + ". Take it as const " +
                   spelled +
                   " in the query, so it's clear the loop doesn't change it.",
               "Take " + spelled + " as const",
               std::move(fix));
    }
  }

  // ------------------------------------------------- unused-row-component

  /*
   * unused-row-component on a loop's named row (namedRowOf()) that binds a
   * required component, written in the loop's own terms, that the body
   * never uses: no token spelled as its name (as for unused-row-entity), nor
   * a lookup of it on the loop's entity, which row-lookup has. The fix moves
   * the term into the list's With group (wrapping it in one when there's
   * none) and drops its name: `[e, a]` keeps the rest, a `.components()` row
   * left with one required component binds it alone (`T& t`), and a row
   * left with its entity alone goes through entities (`const sfs::Entity&
   * e`). Not for an Any member, a lone `T& t`, nor a row that would be left
   * binding nothing the body uses (unused-row-entity's, or a loop that
   * doesn't need the row). A term in a Query list written there is
   * reported without a fix.
   */
  void unusedRowComponent(TSNode loop, const NamedRow& named)
  {
    const TSNode body = field(loop, "body");

    if (named.lone)
      return;

    const std::string_view entity = text(named.entity);
    const bool entityUsed =
        kind(named.entity) == Kind::Identifier && readsName(body, entity);
    std::vector<bool> used(named.bound.size());

    for (std::size_t i = 0; i < named.bound.size(); ++i)
      used[i] = kind(named.names[i]) != Kind::Identifier ||
                readsName(body, text(named.names[i]));

    for (std::size_t i = 0; i < named.bound.size(); ++i)
    {
      const Bound& bound = *named.bound[i];
      const TSNode name = named.names[i];
      const uint32_t at = termAt(bound);
      bool keeps = entityUsed;

      for (std::size_t j = 0; j < used.size(); ++j)
        keeps = keeps || (j != i && used[j]);

      if (bound.any || at == 0 || used[i] || !keeps ||
          !componentTerm(loop, unconst(bound.spelling)) ||
          looksUp(body, entity, bound.spelling))
        continue;

      const std::size_t left = named.bound.size() - 1;

      // The term itself, written in the list or in a Query list there.
      TSNode term{};

      for (uint32_t j = 0; j < namedCount(m_row.terms); ++j)
        if (start(namedChild(m_row.terms, j)) == at)
          term = namedChild(m_row.terms, j);

      const std::string with = withSpelling(loop);
      const std::string component = tidy(unconst(bound.spelling));
      const std::string message =
          "This loop never uses " + component +
          "; it only needs entities to have it. Require it with " + with + "<" +
          component + "> and drop the binding.";

      if (ts_node_is_null(term))
      {
        f.report(RuleId::UnusedRowComponent, name, message);
        continue;
      }

      std::vector<TextEdit> fix;
      intoWith(term, component, with, fix);

      // The header without the name.
      const TSNode unpacking = unpackingOf(loop);
      std::string names;

      for (uint32_t j = 0; j < namedCount(unpacking); ++j)
        if (!same(namedChild(unpacking, j), name))
          names += (names.empty() ? "" : ", ") +
                   std::string(text(namedChild(unpacking, j)));

      const uint32_t from = headerStart(loop);
      const uint32_t to = end(field(loop, "declarator"));

      if (left == 0)
      {
        const std::string handle =
            with.starts_with("sfs::") ||
                    !f.isSfsNameAt(loop, "Entity", "Entity")
                ? "sfs::Entity"
                : "Entity";
        fix.push_back(fileLines().edit(
            from, to, "const " + handle + "& " + std::string(entity)));
      }
      else if (named.components && left == 1)
      {
        const Bound& kept = *named.bound[1 - i];

        if (kept.any)
          fix.push_back(replace(unpacking, "[" + names + "]"));
        else
        {
          // The row converts to it, without components().
          const TSNode right = field(loop, "right");
          fix.push_back(
              fileLines().edit(from, to, tidy(kept.spelling) + "& " + names));
          fix.push_back(fileLines().edit(
              end(f.receiverOf(right)), end(right), std::string()));
        }
      }
      else
        fix.push_back(replace(unpacking, "[" + names + "]"));

      f.report(RuleId::UnusedRowComponent,
               name,
               message,
               "Require " + component + " with " + with,
               std::move(fix));
    }
  }

  // The edits moving a term of the loop's list (m_row.terms) into its first
  // With group, written as `component`, or, when it has none, wrapping it in
  // one spelled `with`.
  void intoWith(TSNode term,
                std::string_view component,
                std::string_view with,
                std::vector<TextEdit>& fix)
  {
    TSNode group{};

    for (uint32_t i = 0; i < namedCount(m_row.terms) && ts_node_is_null(group);
         ++i)
    {
      std::string_view inner;
      const TSNode other = namedChild(m_row.terms, i);

      if (f.wrapperOfText(other, text(other), inner) == Wrapper::With &&
          !inner.empty())
        group = other;
    }

    if (ts_node_is_null(group))
    {
      fix.push_back(replace(
          term, std::string(with) + "<" + std::string(component) + ">"));
      return;
    }

    // After the group's last member, its own `>` aside.
    uint32_t last = end(group) - 1;

    while (last > start(group) && isSpace(f.source[last - 1]))
      --last;

    fix.push_back(fileLines().edit(last, last, ", " + std::string(component)));

    const TSNode next = nextNamed(term);
    const TSNode previous = prevNamed(term);

    if (!ts_node_is_null(next))
      fix.push_back(fileLines().edit(start(term), start(next), std::string()));
    else
      fix.push_back(fileLines().edit(end(previous), end(term), std::string()));
  }

  // How a With group is spelled in a fix at `at`: as the loop's list spells
  // its other SFS groups, else `With` where SFS's is visible and the file
  // never qualifies a group, else `sfs::With`.
  std::string withSpelling(TSNode at) const
  {
    for (uint32_t i = 0; i < namedCount(m_row.terms); ++i)
    {
      const TSNode other = namedChild(m_row.terms, i);
      const std::string_view written = text(other);
      std::string_view inner;

      if (f.wrapperOfText(other, written, inner) == Wrapper::None)
        continue;

      const std::string_view name =
          trimmed(written.substr(0, written.find('<')));
      return std::string(name.substr(0, name.size() - lastName(name).size())) +
             "With";
    }

    const bool qualifies = std::any_of(
        SFS_GROUPS.begin(),
        SFS_GROUPS.end(),
        [&](std::string_view group)
        {
          return f.source.find("sfs::" + std::string(group) + "<") !=
                 std::string_view::npos;
        });
    return !qualifies && f.isSfsNameAt(at, "With", "With") ? "With"
                                                           : "sfs::With";
  }

  // Whether `body` looks a component of type `type` up on the loop's entity
  // `entity` (row-lookup's, which binds it instead).
  bool looksUp(TSNode body, std::string_view entity, std::string_view type)
  {
    if (entity.empty())
      return false;

    for (const TSNode call : f.lookups)
    {
      Lookup lookup;

      if (within(call, body) && lookupOf(call, lookup) &&
          kind(lookup.entity) == Kind::Identifier &&
          text(lookup.entity) == entity && sameType(text(lookup.type), type))
        return true;
    }

    return false;
  }

  // ---------------------------------------------------------- reverse-scan

  // What a reverse-scan loop goes through: a query's rows, or a list of
  // entities.
  enum class ScanList : uint8_t
  {
    None,
    Rows,
    Entities,
  };

  // The loop reverse-scan is checking: the loop, its entity's name, and the
  // comparison found with the side of it read from the row.
  struct Scan
  {
    TSNode loop{};
    std::string_view entity;
    TSNode test{};
    TSNode link{};
    // The link is a relationship's already: target<R>() or relation<R>().
    bool relation = false;
  };

  /*
   * reverse-scan: a range-for over a query's rows or a list of entities
   * (scanList()) that only finds the rows whose entity field points at an
   * entity from outside the loop, then returns, keeps, collects or counts
   * them, or clears the link (findsSources()). Reported on the comparison;
   * a loop reading a relationship's other end already (`e.target<R>()`,
   * `e.relation<R>()`) is told to walk the relationship from its target
   * instead.
   */
  void reverseScan(TSNode loop)
  {
    Scan scan;
    scan.loop = loop;
    const TSNode body = field(loop, "body");
    const ScanList list = scanList(loop);

    if (ts_node_is_null(body) || list == ScanList::None)
      return;

    // An unpacked row's first name; else a loop variable declared as an
    // entity, or `auto` over a list of entities.
    const TSNode declarator = field(loop, "declarator");

    if (const TSNode unpacking = unpackingOf(loop); !ts_node_is_null(unpacking))
    {
      if (list != ScanList::Rows || namedCount(unpacking) < 2)
        return;

      scan.entity = text(namedChild(unpacking, 0));
    }
    else
    {
      const TSNode type = typeOf(loop);
      const bool placeholder =
          std::strcmp(typeName(type), "placeholder_type_specifier") == 0;

      if (kind(declarator) == Kind::PointerDeclarator ||
          (placeholder ? list != ScanList::Entities : !entityType(type, loop)))
        return;

      scan.entity = f.declaredName(declarator);
    }

    if (scan.entity.empty() || !findsSources(body, scan))
      return;

    if (scan.relation)
    {
      f.report(RuleId::ReverseScan,
               scan.test,
               "This loop finds a relationship's sources by going through "
               "every row. Walk target.relations<R>() instead, or read "
               "target.relation<R>() for a one_to_one.");
      return;
    }

    f.report(RuleId::ReverseScan,
             scan.test,
             "This loop finds who points at an entity. Make the link a "
             "relationship ([[sfs::relationship]]) and walk "
             "target.relations<R>().");
  }

  // Whether a written type is SFS's Entity or EntityView.
  bool entityType(TSNode type, TSNode at) const
  {
    return !ts_node_is_null(type) &&
           (f.isSfsNameAt(at, text(type), "Entity") ||
            f.isSfsNameAt(at, text(type), "EntityView"));
  }

  /*
   * What a range-for goes through, for reverse-scan: a query's rows
   * (`query<...>()`, `getEntities<...>()`, or a variable or parameter
   * holding one, declared `auto` or `sfs::QueryView<...>`) or a list of
   * entities (the registry's or a query's `entities()`, a system's own
   * `getEntities()`, or a variable, parameter or field declared
   * `std::vector<sfs::Entity>` or `std::span` of them). None for anything
   * else: a hierarchy walk, a braced list, another call's list.
   */
  ScanList scanList(TSNode loop)
  {
    TSNode range = unparenthesised(field(loop, "right"));

    if (kind(range) == Kind::Identifier)
    {
      const TSNode declaration = declarationOf(range, text(range));
      const TSNode type = typeOf(declaration);

      if (ts_node_is_null(declaration) || ts_node_is_null(type))
        return ScanList::None;

      if (std::strcmp(typeName(type), "placeholder_type_specifier") != 0)
        return viewType(type) ? ScanList::Rows : entityListType(type, range);

      // `auto` holds what its initialiser gives.
      const TSNode init = field(declaration, "declarator");
      range = kind(init) == Kind::InitDeclarator
                  ? unparenthesised(field(init, "value"))
                  : TSNode{};
    }

    if (kind(range) != Kind::CallExpression ||
        namedCount(field(range, "arguments")) != 0)
      return ScanList::None;

    TSNode templateArguments;
    const std::string_view callee = f.calleeName(range, templateArguments);
    const TSNode receiver = f.receiverOf(range);
    const bool own = ts_node_is_null(receiver) || kind(receiver) == Kind::This;

    if (callee == "query" && !ts_node_is_null(templateArguments))
      return ScanList::Rows;

    if (callee == "getEntities" && own)
      return ts_node_is_null(templateArguments) ? ScanList::Entities
                                                : ScanList::Rows;

    if (callee != "entities" || !ts_node_is_null(templateArguments))
      return ScanList::None;

    TSNode inner;
    const std::string_view of = kind(receiver) == Kind::CallExpression
                                    ? f.calleeName(receiver, inner)
                                    : std::string_view{};
    return registryReceiver(receiver) || of == "query" || of == "getEntities"
               ? ScanList::Entities
               : ScanList::None;
  }

  // Whether a declared type is a list of entities: `std::vector<sfs::Entity>`
  // or `std::span<const sfs::Entity>` (or of sfs::EntityView).
  ScanList entityListType(TSNode type, TSNode at) const
  {
    const std::string spelled = tidy(text(type));

    for (const std::string_view list : {"std::vector<", "std::span<"})
      if (spelled.starts_with(list) && spelled.ends_with(">"))
      {
        const std::string_view element = std::string_view(spelled).substr(
            list.size(), spelled.size() - list.size() - 1);
        const bool entities = f.isSfsNameAt(at, unconst(element), "Entity") ||
                              f.isSfsNameAt(at, unconst(element), "EntityView");
        return entities ? ScanList::Entities : ScanList::None;
      }

    return ScanList::None;
  }

  /*
   * Whether a block of a reverse-scan loop only finds who points at an entity:
   * lookups of the loop's entity (`const T* t = e.getComponent<T>();`) and
   * `if (...) continue;` filters, then either an `if`, with no else, whose
   * condition or one of its `&&` operands is the test (linkTest()) and whose
   * body only acts on the match (matchActions()), or `if (...) continue;` on
   * the test's `!=` (alone or among `||` operands) followed only by more
   * lookups and filters, then such steps. A last `if` that only filters (a
   * lookup it declares, or a test free of side effects) may hold that shape in
   * turn. `scan` gets the test.
   */
  bool findsSources(TSNode block, Scan& scan)
  {
    std::vector<TSNode> statements;
    statementsOf(block, statements);

    for (std::size_t i = 0; i < statements.size(); ++i)
    {
      const TSNode statement = statements[i];
      Lookup lookup;
      std::string_view name;

      if (kind(statement) == Kind::Declaration)
      {
        if (!declaresLookup(statement, scan.loop, scan.entity, lookup, name))
          return false;

        continue;
      }

      if (!plainIf(statement))
        return false;

      const TSNode condition = field(statement, "condition");
      const TSNode init = field(condition, "initializer");
      const TSNode value = field(condition, "value");
      const TSNode consequence = field(statement, "consequence");

      if (!ts_node_is_null(init) &&
          (namedCount(init) != 1 ||
           !declaresLookup(
               namedChild(init, 0), scan.loop, scan.entity, lookup, name)))
        return false;

      if (kind(consequence) == Kind::ContinueStatement)
      {
        if (linkTest(value, "!=", "||", scan))
        {
          // Further lookups and filters may come before the steps.
          std::size_t at = i + 1;

          while (at < statements.size() &&
                 (declaresLookup(
                      statements[at], scan.loop, scan.entity, lookup, name) ||
                  pureContinue(statements[at])))
            ++at;

          const std::vector<TSNode> rest(
              statements.begin() + static_cast<std::ptrdiff_t>(at),
              statements.end());
          return matchActions(rest, scan);
        }

        if (!sideEffectFree(value))
          return false;

        continue;
      }

      if (i + 1 != statements.size())
        return false;

      if (kind(value) == Kind::Declaration)
        return loopLookup(
                   field(value, "value"), scan.loop, scan.entity, lookup) &&
               findsSources(consequence, scan);

      if (linkTest(value, "==", "&&", scan))
      {
        statementsOf(consequence, statements);
        return matchActions(statements, scan);
      }

      return sideEffectFree(value) && findsSources(consequence, scan);
    }

    return false;
  }

  // Whether a statement is `if (...) continue;` on a test free of side
  // effects, with no else and no init-statement.
  bool pureContinue(TSNode statement) const
  {
    const TSNode condition = field(statement, "condition");
    return plainIf(statement) &&
           ts_node_is_null(field(condition, "initializer")) &&
           kind(field(statement, "consequence")) == Kind::ContinueStatement &&
           sideEffectFree(field(condition, "value"));
  }

  // The handle `x` of `x.getId()`, or null for anything else.
  TSNode idOf(TSNode node) const
  {
    TSNode templateArguments;
    const TSNode function = field(node, "function");

    if (kind(node) != Kind::CallExpression ||
        kind(function) != Kind::FieldExpression ||
        namedCount(field(node, "arguments")) != 0 ||
        f.calleeName(node, templateArguments) != "getId")
      return {};

    return unparenthesised(field(function, "argument"));
  }

  // Whether `condition` is the test, or has it among its `join` operands,
  // the others free of side effects: an `op` comparison of a row's entity
  // field (rowLink()) and an entity from outside the loop (outsideEntity()).
  // `scan` gets the comparison and its row side.
  bool linkTest(TSNode condition,
                std::string_view op,
                std::string_view join,
                Scan& scan)
  {
    std::vector<TSNode> terms;
    operands(condition, join, terms);
    TSNode test{};

    for (const TSNode term : terms)
    {
      const TSNode inner = unparenthesised(term);

      if (ts_node_is_null(test) && isBinary(inner, op))
      {
        TSNode left = unparenthesised(field(inner, "left"));
        TSNode right = unparenthesised(field(inner, "right"));

        // `a.getId() == b.getId()` compares the handles.
        if (!ts_node_is_null(idOf(left)) && !ts_node_is_null(idOf(right)))
        {
          left = idOf(left);
          right = idOf(right);
        }

        if (outsideEntity(right, scan) && rowLink(left, scan))
        {
          test = inner;
          scan.link = left;
          continue;
        }

        if (outsideEntity(left, scan) && rowLink(right, scan))
        {
          test = inner;
          scan.link = right;
          continue;
        }
      }

      if (!sideEffectFree(term))
        return false;
    }

    scan.test = test;
    return !ts_node_is_null(test);
  }

  // Whether `node` names an entity from outside the loop: a variable,
  // parameter or field declared `sfs::Entity` or `sfs::EntityView` before
  // it, or a field of one (`this->m_target`, `event.target`) declared so in
  // a class of the file or in the header of the variable's type.
  bool outsideEntity(TSNode node, const Scan& scan)
  {
    if (kind(node) == Kind::FieldExpression && plainChain(node))
    {
      TSNode root = node;

      while (kind(root) == Kind::FieldExpression)
        root = field(root, "argument");

      const TSNode rootDeclaration = kind(root) == Kind::Identifier
                                         ? declarationOf(root, text(root))
                                         : TSNode{};

      if (kind(root) == Kind::Identifier &&
          (ts_node_is_null(rootDeclaration) ||
           within(rootDeclaration, scan.loop)))
        return false;

      return entityField(node, rootDeclaration);
    }

    if (kind(node) != Kind::Identifier)
      return false;

    const TSNode declaration = declarationOf(node, text(node));

    return !ts_node_is_null(declaration) && !within(declaration, scan.loop) &&
           entityType(typeOf(declaration), node);
  }

  // Whether the field a chain ends in (`event.target`) is declared as an
  // entity: in a class of the file, or, for a variable's own field, in the
  // header of the variable's type (`rootDeclaration`).
  bool entityField(TSNode chain, TSNode rootDeclaration)
  {
    const std::string_view name = text(field(chain, "field"));

    for (const FileClass& owner : f.fileClasses)
      if (const TSNode member = fieldOf(owner.node, name);
          !ts_node_is_null(member))
        return entityType(typeOf(member), chain);

    const TSNode type = typeOf(rootDeclaration);

    if (ts_node_is_null(type) ||
        kind(field(chain, "argument")) != Kind::Identifier)
      return false;

    std::string_view owner = unconst(text(type));

    if (owner.find('<') != std::string_view::npos)
      return false;

    owner = lastName(owner);
    const ClassHeader* header = classHeader(owner);

    if (!header)
      return false;

    const std::string_view source = header->file->text;
    const TSNode body = field(header->node, "body");

    for (uint32_t i = 0; i < namedCount(body); ++i)
    {
      const TSNode member = namedChild(body, i);

      if (kind(member) != Kind::FieldDeclaration ||
          lint::declaredName(field(member, "declarator"), source) != name)
        continue;

      const std::string_view spelled =
          codegen::nodeText(source, typeOf(member));
      return f.isSfsNameAt(chain, spelled, "Entity") ||
             f.isSfsNameAt(chain, spelled, "EntityView");
    }

    return false;
  }

  /*
   * Whether `node` reads a field of one of the row's components: a chain of
   * fields (`ride.mount`, `door->owner.player`) of a component the row
   * unpacks, of a pointer the loop sets from a lookup of its entity, or of
   * such a lookup itself (`e.getComponent<T>()->owner`); or a call of a
   * helper of the file given the loop's entity alone that returns an entity
   * it reads from a component (`ownerOf(e)`). A relationship read already,
   * `e.target<R>()` or `e.relation<R>()`, sets `scan.relation`.
   */
  bool rowLink(TSNode node, Scan& scan)
  {
    if (kind(node) == Kind::CallExpression && targetRead(node, scan))
      return scan.relation = true;

    if (kind(node) == Kind::CallExpression)
      return entityHelper(node, scan);

    if (kind(node) != Kind::FieldExpression ||
        kind(field(node, "field")) != Kind::FieldIdentifier)
      return false;

    TSNode root = node;

    while (kind(root) == Kind::FieldExpression &&
           kind(field(root, "field")) == Kind::FieldIdentifier)
      root = unparenthesised(field(root, "argument"));

    Lookup lookup;

    if (kind(root) == Kind::CallExpression)
      return loopLookup(root, scan.loop, scan.entity, lookup) &&
             text(lookup.name) == "getComponent";

    if (kind(root) != Kind::Identifier || text(root) == scan.entity)
      return false;

    const TSNode declaration = declarationOf(root, text(root));

    if (same(declaration, scan.loop))
      return unpacks(unpackingOf(scan.loop), text(root));

    if (kind(declaration) != Kind::Declaration ||
        !within(declaration, field(scan.loop, "body")))
      return false;

    // A block's `T* t = ...;`, or a condition's `T* t = ...`.
    const TSNode init = field(declaration, "declarator");
    TSNode value = kind(init) == Kind::InitDeclarator
                       ? field(init, "value")
                       : field(declaration, "value");
    value = unparenthesised(value);

    if (kind(value) == Kind::PointerExpression &&
        text(field(value, "operator")) == "*")
      value = field(value, "argument");

    return loopLookup(value, scan.loop, scan.entity, lookup) &&
           text(lookup.name) == "getComponent";
  }

  // Whether a call reads the other end of the loop's entity's
  // relationship: `e.target<R>()` or `e.relation<R>()`.
  bool targetRead(TSNode call, const Scan& scan) const
  {
    TSNode templateArguments;
    const std::string_view name = f.calleeName(call, templateArguments);
    const TSNode receiver = f.receiverOf(call);

    return (name == "target" || name == "relation") &&
           namedCount(templateArguments) == 1 && !ts_node_is_null(receiver) &&
           namedCount(field(call, "arguments")) == 0 &&
           loopEntity(receiver, scan);
  }

  // Whether a call is `helper(e)` of the loop's entity, where `helper` is a
  // function of the file taking one parameter and returning an entity that
  // it reads from a field of a component it looked up (returnsLookedUp()).
  bool entityHelper(TSNode call, const Scan& scan)
  {
    const TSNode arguments = field(call, "arguments");

    if (namedCount(arguments) != 1 ||
        !loopEntity(namedChild(arguments, 0), scan))
      return false;

    TSNode function = field(call, "function");

    while (kind(function) == Kind::QualifiedIdentifier)
      function = field(function, "name");

    if (kind(function) != Kind::Identifier)
      return false;

    for (const TSNode definition : ownDefinitions(call))
    {
      TSNode declared = memberName(definition);

      while (kind(declared) == Kind::QualifiedIdentifier)
        declared = field(declared, "name");

      const TSNode type = typeOf(definition);

      if (text(declared) != text(function) ||
          namedCount(parametersOf(definition)) != 1 ||
          !entityType(type, definition))
        continue;

      if (returnsLookedUp(field(definition, "body")))
        return true;
    }

    return false;
  }

  // Whether a function body returns a field of a component it looked up:
  // `return t->owner;` (or a ternary's branch, `t ? t->owner : {}`) for a
  // pointer it set from a getComponent call, or of the call itself.
  bool returnsLookedUp(TSNode body) const
  {
    bool reads = false;
    walkTree(body,
             [&](TSNode node)
             {
               if (kind(node) == Kind::LambdaExpression)
                 return Next::Skip;

               if (kind(node) != Kind::ReturnStatement || namedCount(node) != 1)
                 return Next::Descend;

               const TSNode returned = unparenthesised(namedChild(node, 0));
               reads =
                   kind(returned) == Kind::ConditionalExpression
                       ? lookedUpField(field(returned, "consequence"), body) ||
                             lookedUpField(field(returned, "alternative"), body)
                       : lookedUpField(returned, body);
               return reads ? Next::Stop : Next::Skip;
             });
    return reads;
  }

  // Whether `node` is a field chain of a getComponent call, or of a pointer
  // or reference declared in `body` from one.
  bool lookedUpField(TSNode node, TSNode body) const
  {
    node = unparenthesised(node);

    if (kind(node) != Kind::FieldExpression)
      return false;

    while (kind(node) == Kind::FieldExpression)
      node = unparenthesised(field(node, "argument"));

    if (kind(node) == Kind::Identifier)
    {
      const TSNode declaration = declarationOf(node, text(node));

      if (kind(declaration) != Kind::Declaration || !within(declaration, body))
        return false;

      const TSNode init = field(declaration, "declarator");
      node = unparenthesised(kind(init) == Kind::InitDeclarator
                                 ? field(init, "value")
                                 : field(declaration, "value"));

      if (kind(node) == Kind::PointerExpression &&
          text(field(node, "operator")) == "*")
        node = unparenthesised(field(node, "argument"));
    }

    TSNode templateArguments;
    return kind(node) == Kind::CallExpression &&
           f.calleeName(node, templateArguments) == "getComponent";
  }

  // Whether `node` is the reverse-scan loop's own entity.
  bool loopEntity(TSNode node, const Scan& scan) const
  {
    node = unparenthesised(node);
    return kind(node) == Kind::Identifier && text(node) == scan.entity &&
           same(declarationOf(node, scan.entity), scan.loop);
  }

  /*
   * Whether the statements run on a match only act on it: `return e;` or
   * `return true;`, `found = e;` or `found.push_back(e);` (also emplace_back,
   * insert, push, emplace) for the loop's entity `e` and a variable from
   * outside the loop, counting into one (`++count`, `count += 1`), an
   * assignment to the link the test read (`door->owner = {}`), and `break;`.
   * At least one that isn't a break.
   */
  bool matchActions(const std::vector<TSNode>& statements,
                    const Scan& scan) const
  {
    bool acts = false;

    for (const TSNode statement : statements)
    {
      if (kind(statement) == Kind::BreakStatement)
        continue;

      // `return e;`, or `return true;` for whether any points at it.
      if (kind(statement) == Kind::ReturnStatement)
      {
        if (namedCount(statement) != 1 ||
            (!loopEntity(namedChild(statement, 0), scan) &&
             text(namedChild(statement, 0)) != "true"))
          return false;

        acts = true;
        continue;
      }

      const TSNode expression = kind(statement) == Kind::ExpressionStatement
                                    ? unparenthesised(namedChild(statement, 0))
                                    : TSNode{};

      // A count of them: `++count`, `count++`, `count += 1`.
      const bool counted = (kind(expression) == Kind::UpdateExpression &&
                            text(field(expression, "operator")) == "++" &&
                            outsideName(field(expression, "argument"), scan)) ||
                           (kind(expression) == Kind::AssignmentExpression &&
                            text(field(expression, "operator")) == "+=" &&
                            text(field(expression, "right")) == "1" &&
                            outsideName(field(expression, "left"), scan));

      if (counted)
      {
        acts = true;
        continue;
      }

      if (kind(expression) == Kind::AssignmentExpression &&
          text(field(expression, "operator")) == "=")
      {
        const TSNode left = unparenthesised(field(expression, "left"));

        if (!sameSpelling(text(left), text(scan.link)) &&
            !(outsideName(left, scan) &&
              loopEntity(field(expression, "right"), scan)))
          return false;

        acts = true;
        continue;
      }

      if (kind(expression) != Kind::CallExpression)
        return false;

      TSNode templateArguments;
      const std::string_view callee =
          f.calleeName(expression, templateArguments);
      const TSNode arguments = field(expression, "arguments");

      if ((callee != "push_back" && callee != "emplace_back" &&
           callee != "insert" && callee != "push" && callee != "emplace") ||
          namedCount(arguments) != 1 ||
          !loopEntity(namedChild(arguments, 0), scan) ||
          !outsideName(f.receiverOf(expression), scan))
        return false;

      acts = true;
    }

    return acts;
  }

  // Whether `node` is a variable from outside the loop, or a field of one
  // (`this->m_found`, `result.list`).
  bool outsideName(TSNode node, const Scan& scan) const
  {
    if (!plainChain(node))
      return false;

    const std::string_view root = rootOf(node);

    if (root.empty())
      return true;

    TSNode first = node;

    while (kind(first) == Kind::FieldExpression)
      first = field(first, "argument");

    const TSNode declaration = declarationOf(first, root);
    return root != scan.entity && !within(declaration, scan.loop);
  }

  // -------------------------------------------------- setup-in-constructor

  // A file the set-up fix edits: its text and lines, and its path (empty for
  // the linted file).
  struct Doc
  {
    std::string_view source;
    const Lines* lines;
    std::filesystem::path file;

    std::string_view text(TSNode node) const
    {
      return codegen::nodeText(source, node);
    }
    TextEdit edit(uint32_t from, uint32_t to, std::string replacement) const
    {
      return lines->edit(from, to, std::move(replacement), file);
    }
  };

  // A file the rules read besides the linted one (a header): its text,
  // lines and tree.
  struct ReadFile
  {
    std::filesystem::path path;
    std::string text;
    Lines lines;
    std::unique_ptr<TSTree, TreeDeleter> tree;
  };
  std::vector<std::unique_ptr<ReadFile>> readFiles; // read this run

  // `path` read (through LintFile::read) and parsed once a run, its query
  // aliases added to the file's; null when it can't be read.
  const ReadFile* readFile(const std::filesystem::path& path)
  {
    const std::filesystem::path normal = path.lexically_normal();

    for (const std::unique_ptr<ReadFile>& known : readFiles)
      if (known->path == normal)
        return known->tree ? known.get() : nullptr;

    // A parser for the files it reads, made once.
    static const ParserPtr parser = makeCppParser();
    ReadFile& file = *readFiles.emplace_back(std::make_unique<ReadFile>());
    file.path = normal;
    file.text = (*f.read)(normal);

    if (file.text.empty())
      return nullptr;

    file.tree.reset(codegen::parseCpp(parser.get(), file.text));

    if (!file.tree)
      return nullptr;

    file.lines.set(file.text);
    findQueryAliases(file.tree.get(), file.text, file.path, f.aliases);
    return &file;
  }

  std::optional<std::vector<std::filesystem::path>> includedFiles;

  // The files the linted file includes with "...", each found beside it or
  // under an include folder of a folder above it, in order.
  const std::vector<std::filesystem::path>& includes()
  {
    if (includedFiles)
      return *includedFiles;

    includedFiles.emplace();
    const std::filesystem::path folder = f.path->parent_path();
    std::error_code error;

    for (std::size_t at = f.source.find("#include"); at != std::string::npos;
         at = f.source.find("#include", at + 8))
    {
      const std::size_t open = f.source.find('"', at);
      const std::size_t line = f.source.find('\n', at);

      if (open == std::string::npos || open > line)
        continue;

      const std::size_t close = f.source.find('"', open + 1);

      if (close == std::string::npos || close > line)
        continue;

      const std::filesystem::path included(
          std::string(f.source.substr(open + 1, close - open - 1)));
      std::vector<std::filesystem::path> candidates = {folder / included};
      std::filesystem::path above = folder;

      for (int depth = 0; depth < 10 && !above.empty(); ++depth)
      {
        candidates.push_back(above / included);
        candidates.push_back(above / "include" / included);

        if (above == above.parent_path())
          break;

        above = above.parent_path();
      }

      for (const std::filesystem::path& candidate : candidates)
        if (std::filesystem::is_regular_file(candidate, error))
        {
          includedFiles->push_back(candidate.lexically_normal());
          break;
        }
    }

    return *includedFiles;
  }

  // A class as found in its header.
  struct ClassHeader
  {
    std::string owner;
    const ReadFile* file = nullptr;
    TSNode node{};
  };
  std::vector<std::unique_ptr<ClassHeader>> classHeaders; // found this run

  // The header declaring class `owner`: the project index's, else one the
  // file includes that declares it. Null when there's none.
  const ClassHeader* classHeader(std::string_view owner)
  {
    for (const std::unique_ptr<ClassHeader>& known : classHeaders)
      if (known->owner == owner)
        return ts_node_is_null(known->node) ? nullptr : known.get();

    ClassHeader& header =
        *classHeaders.emplace_back(std::make_unique<ClassHeader>());
    header.owner = std::string(owner);
    const auto find = [&](const std::filesystem::path& path)
    {
      header.file = readFile(path);
      header.node = header.file
                        ? classIn(ts_tree_root_node(header.file->tree.get()),
                                  header.file->text,
                                  owner)
                        : TSNode{};
      return !ts_node_is_null(header.node);
    };

    if (const std::filesystem::path known = f.index->headerOf(owner);
        !known.empty())
      find(known);
    else
    {
      const std::string classMark = "class " + std::string(owner);
      const std::string structMark = "struct " + std::string(owner);

      for (const std::filesystem::path& path : includes())
      {
        const ReadFile* file = readFile(path);

        if (file &&
            (file->text.find(classMark) != std::string::npos ||
             file->text.find(structMark) != std::string::npos) &&
            find(path))
          break;
      }
    }

    return ts_node_is_null(header.node) ? nullptr : &header;
  }

  // The class called `owner` with a body in a tree, or null.
  TSNode classIn(TSNode root, std::string_view source, std::string_view owner)
  {
    TSNode found{};
    walkTree(root,
             [&](TSNode node)
             {
               const Kind k = kind(node);

               if (k == Kind::ClassSpecifier &&
                   codegen::nodeText(source, field(node, "name")) == owner &&
                   !ts_node_is_null(field(node, "body")))
               {
                 found = node;
                 return Next::Stop;
               }

               // Classes sit in namespaces and templates, not in functions.
               const bool holds =
                   k == Kind::TranslationUnit ||
                   k == Kind::NamespaceDefinition ||
                   k == Kind::TemplateDeclaration || k == Kind::Declaration ||
                   std::strcmp(typeName(node), "declaration_list") == 0;
               return holds ? Next::Descend : Next::Skip;
             });
    return found;
  }

  // Whether a class's base clause names SFS's System.
  bool derivesFromSystem(TSNode classNode, const Doc& doc) const
  {
    const bool usingSfs =
        doc.source.find("using namespace sfs;") != std::string_view::npos;
    bool inSfs = false;

    for (TSNode up = parent(classNode); !ts_node_is_null(up); up = parent(up))
      inSfs = inSfs || (kind(up) == Kind::NamespaceDefinition &&
                        codegen::isSfsNamespace(doc.text(field(up, "name"))));

    const uint32_t count = namedCount(classNode);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode clause = namedChild(classNode, i);

      if (kind(clause) != Kind::BaseClassClause)
        continue;

      const uint32_t bases = namedCount(clause);

      for (uint32_t b = 0; b < bases; ++b)
      {
        const std::string_view base = doc.text(namedChild(clause, b));

        if (spelledAs(base, {"sfs::System"}) ||
            (spelledAs(base, {"System"}) && (usingSfs || inSfs)))
          return true;
      }
    }

    return false;
  }

  // A member function's declarator name in a class body member, or null.
  TSNode memberName(TSNode member) const
  {
    return field(functionDeclarator(member), "declarator");
  }

  // The function declarator of a function's definition or declaration,
  // through the pointer and reference declarators of its return type; null
  // when there's none.
  TSNode functionDeclarator(TSNode function) const
  {
    TSNode declarator = field(function, "declarator");

    while (!ts_node_is_null(declarator) &&
           kind(declarator) != Kind::FunctionDeclarator)
    {
      const uint32_t count = namedCount(declarator);
      declarator = kind(declarator) == Kind::ReferenceDeclarator && count > 0
                       ? namedChild(declarator, count - 1)
                       : field(declarator, "declarator");
    }

    return declarator;
  }

  // The comment lines directly above `node` in its parent, each on its own
  // lines: where removing `node` with them starts.
  uint32_t commentsAbove(TSNode node, const Lines& lines) const
  {
    uint32_t from = start(node);

    for (TSNode before = prevNamed(node); kind(before) == Kind::Comment;
         before = prevNamed(before))
    {
      if (!lines.startsLine(start(before)) ||
          lines.point(end(before)).row + 1 != lines.point(from).row)
        break;

      from = start(before);
    }

    return from;
  }

  // The edit removing a class member with the comment lines above it, as
  // whole lines; when that leaves its access section empty, the section's
  // label goes too.
  TextEdit removeMember(TSNode member, const Doc& doc) const
  {
    const Lines& lines = *doc.lines;
    TSNode first = member;

    for (TSNode before = prevNamed(member);
         kind(before) == Kind::Comment && lines.startsLine(start(before)) &&
         lines.point(end(before)).row + 1 == lines.point(start(first)).row;
         before = prevNamed(before))
      first = before;

    uint32_t from = lines.lineStart(start(first));
    uint32_t to = lines.nextLine(end(member));
    const TSNode label = prevNamed(first);
    const TSNode next = nextNamed(member);

    if (kind(label) == Kind::AccessSpecifier &&
        lines.startsLine(start(label)) &&
        (ts_node_is_null(next) || kind(next) == Kind::AccessSpecifier))
    {
      from = lines.lineStart(start(label));

      if (!ts_node_is_null(next) && lines.startsLine(start(next)))
        to = lines.lineStart(start(next));
    }
    else if (from > 0 && to < doc.source.size() && lines.endsLine(to))
    {
      // A blank line after it goes too when one is before it, or it follows
      // a label or the opening brace: no blank lines meet or start a section.
      const std::string_view before = trimmed(doc.source.substr(
          lines.lineStart(from - 1), from - lines.lineStart(from - 1)));

      if (before.empty() || before.ends_with(':') || before.ends_with('{'))
        to = lines.nextLine(to);
    }

    return doc.edit(from, to, {});
  }

  // Where `member` goes in a class's protected section, as an edit: after
  // `protected:`, else as a new section before the one after `public:`, else
  // at the end. False when the class body's shape isn't one it can write in.
  bool addProtected(TSNode classNode,
                    const Doc& doc,
                    const std::string& member,
                    std::vector<TextEdit>& fix) const
  {
    const Lines& lines = *doc.lines;
    const TSNode body = field(classNode, "body");
    const uint32_t count = namedCount(body);
    TSNode publicSpec{};
    TSNode next{};
    std::string_view specIndent;
    bool haveSpec = false;

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = namedChild(body, i);

      if (kind(child) != Kind::AccessSpecifier)
        continue;

      if (!haveSpec)
        specIndent = lines.indentOf(start(child));

      haveSpec = true;
      const std::string_view access = trimmed(doc.text(child));

      if (access == "protected")
      {
        fix.push_back(doc.edit(lines.nextLine(start(child)),
                               lines.nextLine(start(child)),
                               member));
        return true;
      }

      if (!ts_node_is_null(publicSpec) && ts_node_is_null(next))
        next = child;

      if (access == "public")
        publicSpec = child;
    }

    if (!haveSpec)
      specIndent = lines.indentOf(start(classNode));

    if (!ts_node_is_null(next) && lines.startsLine(start(next)))
    {
      const uint32_t at = lines.lineStart(start(next));
      fix.push_back(doc.edit(
          at, at, std::string(specIndent) + "protected:\n" + member + "\n"));
      return true;
    }

    // The closing brace, on a line of its own.
    const uint32_t close = end(body) - 1;

    if (doc.source[close] != '}' || !lines.startsLine(close))
      return false;

    const uint32_t at = lines.lineStart(close);
    fix.push_back(doc.edit(
        at, at, "\n" + std::string(specIndent) + "protected:\n" + member));
    return true;
  }

  // The indentation of a class's members.
  std::string memberIndent(TSNode classNode, const Doc& doc) const
  {
    const TSNode body = field(classNode, "body");
    const uint32_t count = namedCount(body);

    for (uint32_t i = 0; i < count; ++i)
    {
      const TSNode child = namedChild(body, i);

      if (kind(child) != Kind::AccessSpecifier &&
          kind(child) != Kind::Comment && doc.lines->startsLine(start(child)))
        return std::string(doc.lines->indentOf(start(child)));
    }

    return std::string(doc.lines->indentOf(start(classNode))) + "  ";
  }

  void setupInConstructor(TSNode ctor)
  {
    const TSNode declarator = field(ctor, "declarator");
    const TSNode nameNode = field(declarator, "declarator");
    const bool outOfLine = kind(nameNode) == Kind::QualifiedIdentifier;
    std::string_view scope; // "X" of X::X, "ns::X" of ns::X::X
    std::string_view owner;

    if (outOfLine)
    {
      const std::string_view written = text(nameNode);
      const std::size_t colons = written.rfind("::");
      scope = trimmed(written.substr(0, colons));
      owner = lastName(scope);
    }
    else
      owner = text(nameNode);

    TSNode body = field(ctor, "body");
    bool tryBlock = false;

    if (ts_node_is_null(body))
    {
      const uint32_t count = namedCount(ctor);

      for (uint32_t i = 0; i < count && ts_node_is_null(body); ++i)
        if (kind(namedChild(ctor, i)) == Kind::TryStatement)
        {
          body = field(namedChild(ctor, i), "body");
          tryBlock = true;
        }
    }

    if (ts_node_is_null(body))
      return;

    // The set-up calls, unqualified or through `this`.
    std::vector<TSNode> calls;
    bool direct = true;
    walkTree(
        body,
        [&](TSNode node)
        {
          if (kind(node) != Kind::CallExpression)
            return Next::Descend;

          TSNode templateArguments;
          const std::string_view callee = f.calleeName(node, templateArguments);
          const TSNode receiver = f.receiverOf(node);
          const bool templated = !ts_node_is_null(templateArguments);

          if ((ts_node_is_null(receiver) || kind(receiver) == Kind::This) &&
              (((callee == "registerComponent" || callee == "observe") &&
                templated) ||
               (callee == "setTimeStep" && !templated)))
          {
            calls.push_back(node);
            const TSNode statement = parent(node);
            direct = direct && kind(statement) == Kind::ExpressionStatement &&
                     same(parent(statement), body);
          }

          return Next::Descend;
        });

    if (calls.empty())
      return;

    // The class: around the constructor, in this file, or in its header.
    Doc here{f.source, &fileLines(), {}};
    Doc classDoc = here;
    TSNode classNode{};

    if (!outOfLine)
    {
      const TSNode members = parent(ctor);

      if (kind(members) == Kind::FieldDeclarationList)
        classNode = parent(members);
    }
    else if (const FileClass* inFile = f.fileClass(owner))
      classNode = inFile->node;
    else if (const ClassHeader* header = classHeader(owner))
    {
      classDoc = {header->file->text, &header->file->lines, header->file->path};
      classNode = header->node;
    }

    const bool system = (!ts_node_is_null(classNode) &&
                         derivesFromSystem(classNode, classDoc)) ||
                        f.isSystemClass(owner);

    if (!system)
      return;

    std::vector<TextEdit> fix;

    if (direct && !tryBlock && !ts_node_is_null(classNode))
      moveSetUp(ctor,
                body,
                outOfLine,
                scope,
                owner,
                calls,
                classNode,
                here,
                classDoc,
                fix);

    for (const TSNode call : calls)
    {
      const std::string message =
          "A system should not set itself up in its constructor. Move its "
          "registerComponent, observe and setTimeStep calls to create(), "
          "which runs once when the system is added.";

      if (fix.empty())
        f.report(RuleId::SetupInConstructor, call, message);
      else
        f.report(RuleId::SetupInConstructor,
                 call,
                 message,
                 "Move the set-up to create()",
                 fix);
    }
  }

  // The fix of setup-in-constructor: the calls, with the comments above and
  // beside them, move to the start of create() (made if there's none), and a
  // constructor left with nothing to do goes. Leaves `fix` empty when it
  // can't be written.
  void moveSetUp(TSNode ctor,
                 TSNode body,
                 bool outOfLine,
                 std::string_view scope,
                 std::string_view owner,
                 const std::vector<TSNode>& calls,
                 TSNode classNode,
                 const Doc& here,
                 const Doc& classDoc,
                 std::vector<TextEdit>& fix)
  {
    const Lines& lines = *here.lines;

    // Not for templates.
    if (kind(parent(classNode)) == Kind::TemplateDeclaration ||
        kind(parent(ctor)) == Kind::TemplateDeclaration)
      return;

    // A call naming a constructor parameter can't leave it.
    const TSNode parameters = parametersOf(ctor);
    const uint32_t parameterCount =
        ts_node_is_null(parameters) ? 0 : namedCount(parameters);

    for (uint32_t i = 0; i < parameterCount; ++i)
    {
      const std::string_view parameter =
          f.declaredName(field(namedChild(parameters, i), "declarator"));

      for (const TSNode call : calls)
        if (!parameter.empty() && mentions(call, parameter))
          return;
    }

    // Nor one naming a local the constructor declared before it.
    for (const TSNode call : calls)
    {
      bool local = false;
      walkTree(call,
               [&](TSNode node)
               {
                 if (kind(node) == Kind::Identifier)
                   for (uint32_t i = 0; !local && i < namedCount(body); ++i)
                   {
                     const TSNode earlier = namedChild(body, i);

                     if (start(earlier) >= start(call))
                       break;

                     local = declares(earlier, text(node));
                   }

                 return local ? Next::Stop : Next::Descend;
               });

      if (local)
        return;
    }

    // One user-declared constructor, and create() in the class or this file.
    const TSNode members = field(classNode, "body");
    const uint32_t memberCount = namedCount(members);
    int constructors = 0;
    TSNode declaration{};
    TSNode createBody{};
    bool createDeclared = false;

    for (uint32_t i = 0; i < memberCount; ++i)
    {
      const TSNode member = namedChild(members, i);
      const Kind k = kind(member);

      if (k != Kind::Declaration && k != Kind::FieldDeclaration &&
          k != Kind::FunctionDefinition)
        continue;

      const TSNode name = memberName(member);
      const std::string_view spelled = classDoc.text(name);

      if (kind(name) == Kind::Identifier && spelled == owner)
      {
        bool deleted = false;
        const uint32_t parts = namedCount(member);

        for (uint32_t p = 0; p < parts; ++p)
          deleted = deleted ||
                    kind(namedChild(member, p)) == Kind::DeleteMethodClause;

        if (!deleted)
          ++constructors;

        if (k == Kind::Declaration &&
            namedCount(field(field(member, "declarator"), "parameters")) == 0)
          declaration = member;
      }
      else if (spelled == "create")
      {
        createDeclared = true;

        if (k == Kind::FunctionDefinition)
          createBody = field(member, "body");
      }
    }

    if (constructors != 1)
      return;

    Doc createDoc = classDoc;

    if (createDeclared && ts_node_is_null(createBody))
    {
      // Defined out of line: only in the constructor's file will do.
      createDoc = here;

      for (const TSNode function : definitionsIn(parent(ctor)))
      {
        const TSNode name = field(field(function, "declarator"), "declarator");

        if (kind(name) == Kind::QualifiedIdentifier &&
            text(field(name, "name")) == "create" &&
            lastName(text(field(name, "scope"))) == owner)
          createBody = field(function, "body");
      }

      if (ts_node_is_null(createBody))
        return;
    }

    // What moves: each call's statement, with the comment lines above it and
    // a comment beside it.
    std::string moved;
    std::vector<std::pair<uint32_t, uint32_t>> taken;

    for (const TSNode call : calls)
    {
      const TSNode statement = parent(call);
      uint32_t from = commentsAbove(statement, lines);
      uint32_t to = end(statement);
      const TSNode beside = nextNamed(statement);

      if (kind(beside) == Kind::Comment &&
          lines.point(start(beside)).row == lines.point(to).row)
        to = end(beside);

      const bool ownLines = lines.startsLine(from) && lines.endsLine(to);

      if (ownLines)
      {
        moved += reindent(
            f.source.substr(lines.lineStart(from), to - lines.lineStart(from)),
            "\x01");
        taken.push_back({lines.lineStart(from), lines.nextLine(to)});
      }
      else
      {
        moved += "\x01" + std::string(f.source.substr(from, to - from)) + "\n";
        uint32_t after = to;

        while (after < f.source.size() && f.source[after] == ' ')
          ++after;

        taken.push_back({from, after});
      }
    }

    // Whether the constructor is left with nothing to do, and can go.
    bool empty = true;
    const uint32_t statements = namedCount(body);

    for (uint32_t i = 0; i < statements && empty; ++i)
    {
      const TSNode statement = namedChild(body, i);
      bool goes = false;

      for (const auto& [from, to] : taken)
        goes = goes || (start(statement) >= from && end(statement) <= to);

      empty = goes;
    }

    bool initialisers = false;
    const uint32_t parts = namedCount(ctor);

    for (uint32_t i = 0; i < parts; ++i)
      initialisers = initialisers ||
                     kind(namedChild(ctor, i)) == Kind::FieldInitializerList;

    const bool removable = empty && parameterCount == 0 && !initialisers &&
                           (!outOfLine || !ts_node_is_null(declaration));

    // The moved lines indented for where they go ("\x01" marks the indent).
    const auto indented = [&](const std::string& indent)
    {
      std::string out;

      for (const char c : moved)
        if (c == '\x01')
          out += indent;
        else
          out += c;

      return out;
    };

    const std::string ctorIndent(lines.indentOf(start(ctor)));

    if (!ts_node_is_null(createBody))
    {
      const Lines& createLines = *createDoc.lines;
      const uint32_t brace = start(createBody);

      if (!createLines.endsLine(brace + 1))
        return;

      std::string indent;

      if (namedCount(createBody) > 0)
        indent =
            std::string(createLines.indentOf(start(namedChild(createBody, 0))));
      else
        indent = std::string(createLines.indentOf(brace)) + "  ";

      const uint32_t at = createLines.nextLine(brace);
      fix.push_back(createDoc.edit(at, at, indented(indent)));

      if (!removable)
        for (const auto& [from, to] : taken)
          fix.push_back(here.edit(from, to, {}));
      else if (outOfLine)
      {
        fix.push_back(removeDefinition(ctor, here));
        fix.push_back(removeMember(declaration, classDoc));
      }
      else
        fix.push_back(removeMember(ctor, here));
    }
    else if (outOfLine)
    {
      const std::string definition =
          ctorIndent + "void " + std::string(scope) + "::create()\n" +
          ctorIndent + "{\n" + indented(ctorIndent + "  ") + ctorIndent + "}";

      if (removable)
      {
        fix.push_back(
            here.edit(lines.lineStart(start(ctor)), end(ctor), definition));
        fix.push_back(removeMember(declaration, classDoc));
      }
      else
      {
        for (const auto& [from, to] : taken)
          fix.push_back(here.edit(from, to, {}));

        fix.push_back(here.edit(end(ctor), end(ctor), "\n\n" + definition));
      }

      if (!addProtected(
              classNode,
              classDoc,
              memberIndent(classNode, classDoc) + "void create() override;\n",
              fix))
        return fix.clear();
    }
    else
    {
      const std::string indent = memberIndent(classNode, classDoc);
      const std::string definition = indent + "void create() override\n" +
                                     indent + "{\n" + indented(indent + "  ") +
                                     indent + "}\n";

      if (removable)
        fix.push_back(removeMember(ctor, here));
      else
        for (const auto& [from, to] : taken)
          fix.push_back(here.edit(from, to, {}));

      if (!addProtected(classNode, classDoc, definition, fix))
        return fix.clear();
    }

    mergeTouching(fix);
  }

  // The function definitions at the top level of a tree (in namespaces too).
  std::vector<TSNode> definitionsIn(TSNode root) const
  {
    while (!ts_node_is_null(parent(root)))
      root = parent(root);

    std::vector<TSNode> found;
    std::vector<TSNode> pending = {root};

    while (!pending.empty())
    {
      const TSNode node = pending.back();
      pending.pop_back();
      const uint32_t count = namedCount(node);

      for (uint32_t i = 0; i < count; ++i)
      {
        const TSNode child = namedChild(node, i);
        const Kind k = kind(child);

        if (k == Kind::FunctionDefinition)
          found.push_back(child);
        else if (k == Kind::NamespaceDefinition ||
                 std::strcmp(typeName(child), "declaration_list") == 0)
          pending.push_back(child);
      }
    }

    return found;
  }

  // The edit removing an out-of-line definition's lines, and one blank line
  // after it so two don't meet.
  TextEdit removeDefinition(TSNode definition, const Doc& doc) const
  {
    const Lines& lines = *doc.lines;
    const uint32_t from = lines.lineStart(start(definition));
    uint32_t to = lines.nextLine(end(definition));

    if (to < doc.source.size() && lines.endsLine(to))
      to = lines.nextLine(to);

    return doc.edit(from, to, {});
  }

  // Joins an insertion with an edit that starts where it's made, file by
  // file, so no two edits of one file start at one place.
  static void mergeTouching(std::vector<TextEdit>& edits)
  {
    bool merged = true;

    while (merged)
    {
      merged = false;

      for (std::size_t i = 0; i < edits.size() && !merged; ++i)
        for (std::size_t j = 0; j < edits.size() && !merged; ++j)
        {
          const TextEdit& insert = edits[i];
          TextEdit& other = edits[j];

          if (i == j || insert.file != other.file ||
              insert.range.startRow != insert.range.endRow ||
              insert.range.startColumn != insert.range.endColumn ||
              insert.range.startRow != other.range.startRow ||
              insert.range.startColumn != other.range.startColumn)
            continue;

          other.text = insert.text + other.text;
          edits.erase(edits.begin() + static_cast<std::ptrdiff_t>(i));
          merged = true;
        }
    }
  }

  // ------------------------------------------- ancestor-search and
  // descendant-search

  /*
   * ancestor-search: a for or while loop that steps an entity up to its
   * parent (`at = hierarchy::parentOf(at)`) and tests it for a component on
   * the way (`at.hasComponent<T>()`, `at.getComponent<T>()`,
   * `at.matches<...>()`), stopping at the first match: the test is in the
   * loop's condition, or in an `if` whose body returns or breaks. Reported on
   * the loop.
   */
  void ancestorSearch(TSNode loop)
  {
    std::string_view walker;

    walkTree(loop,
             [&](TSNode node)
             {
               if (kind(node) != Kind::AssignmentExpression)
                 return Next::Descend;

               const TSNode left = field(node, "left");
               const TSNode right = unparenthesised(field(node, "right"));

               if (kind(left) == Kind::Identifier &&
                   hierarchyCall(right, "parentOf") &&
                   text(namedChild(field(right, "arguments"), 0)) == text(left))
               {
                 walker = text(left);
                 return Next::Stop;
               }

               return Next::Descend;
             });

    const TSNode test = walker.empty() ? TSNode{} : componentTest(loop, walker);

    if (ts_node_is_null(test) || !stopsAtMatch(loop, test))
      return;

    f.report(RuleId::AncestorSearch,
             loop,
             "This loop walks up the parents looking for a component. Call "
             "sfs::hierarchy::findAncestor<T>(entity) instead: it gives the "
             "entity itself or its nearest ancestor with T.");
  }

  /*
   * descendant-search: a range-for over everything below an entity
   * (`hierarchy::descendants(e)`) or its children (`hierarchy::childrenOf(e)`),
   * with no terms, whose first step tests the loop's entity for a component:
   * an `if`, with no else, whose condition does (`node.hasComponent<T>()`, a
   * lookup declared in it; one that only continues must negate the test), or
   * a lookup (`auto* t = node.getComponent<T>();`)
   * followed by an `if` with no else (`if (!t) continue;`, `if (t) ...`).
   * Reported on the test. A test of the entity's NameComponent is told to hold
   * the part in an `[[sfs::part]]` field instead.
   */
  void descendantSearch(TSNode loop)
  {
    const TSNode range = unparenthesised(field(loop, "right"));
    const bool children = hierarchyCall(range, "childrenOf");

    if (!children && !hierarchyCall(range, "descendants"))
      return;

    const std::string_view entity = f.declaredName(field(loop, "declarator"));

    if (entity.empty())
      return;

    std::vector<TSNode> statements;
    statementsOf(field(loop, "body"), statements);

    if (statements.empty())
      return;

    const TSNode first = statements[0];
    TSNode test{};

    if (kind(first) == Kind::IfStatement &&
        ts_node_is_null(field(first, "alternative")))
    {
      test = componentTest(field(first, "condition"), entity);

      // `if (node.hasComponent<T>()) continue;` skips a kind, not finds one.
      if (!ts_node_is_null(test) && onlyContinues(first) &&
          !negates(field(first, "condition"), test))
        test = TSNode{};
    }
    else if (kind(first) == Kind::Declaration && statements.size() > 1 &&
             kind(statements[1]) == Kind::IfStatement &&
             ts_node_is_null(field(statements[1], "alternative")))
      test = componentTest(first, entity);

    if (ts_node_is_null(test))
      return;

    TSNode templateArguments;
    f.calleeName(test, templateArguments);
    const std::string_view component =
        lastName(unconst(trimmed(innerText(templateArguments))));

    if (component == "NameComponent")
    {
      f.report(RuleId::DescendantSearch,
               test,
               "This loop finds a part by its name. Hold it in an entity "
               "field set in the prefab, [[sfs::part(\"Name\")]] "
               "sfs::Entity part;, and read the field.");
      return;
    }

    f.report(RuleId::DescendantSearch,
             test,
             children
                 ? "This loop tests each child for a component. Pass it to "
                   "the walk: sfs::hierarchy::childrenOf<T>(entity) for each "
                   "match, findChild<T>(entity) for the first."
                 : "This loop tests everything below an entity for a "
                   "component. Pass it to the walk: "
                   "sfs::hierarchy::descendants<T>(root) for each match, "
                   "findDescendant<T>(root) for the first.");
  }

  // Whether `call` is SFS's hierarchy::`name`(...), spelled
  // `sfs::hierarchy::name` (or `hierarchy::name` where SFS's names are
  // visible), with no template arguments.
  bool hierarchyCall(TSNode call, std::string_view name) const
  {
    if (kind(call) != Kind::CallExpression)
      return false;

    const std::string_view spelled = text(field(call, "function"));

    if (spelled.find('<') != std::string_view::npos)
      return false;

    return f.isSfsNameAt(call, spelled, "hierarchy::" + std::string(name));
  }

  // The first component test of `entity` in `node`: a hasComponent<T>(),
  // getComponent<T>() or matches<...>() call on it; null if none.
  TSNode componentTest(TSNode node, std::string_view entity) const
  {
    TSNode found{};

    walkTree(
        node,
        [&](TSNode at)
        {
          if (kind(at) != Kind::CallExpression)
            return Next::Descend;

          TSNode templateArguments;
          const std::string_view callee = f.calleeName(at, templateArguments);
          const TSNode receiver = f.receiverOf(at);

          if ((callee == "hasComponent" || callee == "getComponent" ||
               callee == "matches") &&
              !ts_node_is_null(templateArguments) &&
              kind(receiver) == Kind::Identifier && text(receiver) == entity)
          {
            found = at;
            return Next::Stop;
          }

          return Next::Descend;
        });
    return found;
  }

  // Whether a walk up the parents stops where `test` matches: the test is in
  // the loop's condition, or in an `if` inside the loop whose body returns or
  // breaks.
  bool stopsAtMatch(TSNode loop, TSNode test) const
  {
    if (within(test, field(loop, "condition")))
      return true;

    for (TSNode at = parent(test); !same(at, loop); at = parent(at))
    {
      if (ts_node_is_null(at))
        return false;

      if (kind(at) != Kind::IfStatement)
        continue;

      bool leaves = false;
      walkTree(field(at, "consequence"),
               [&](TSNode node)
               {
                 leaves = kind(node) == Kind::ReturnStatement ||
                          kind(node) == Kind::BreakStatement;
                 return leaves ? Next::Stop : Next::Descend;
               });

      if (leaves)
        return true;
    }

    return false;
  }

  // Whether an `if`'s body is only `continue;`, braced or not.
  bool onlyContinues(TSNode statement) const
  {
    std::vector<TSNode> steps;
    statementsOf(field(statement, "consequence"), steps);
    return steps.size() == 1 && kind(steps[0]) == Kind::ContinueStatement;
  }

  // Whether a condition is `!test` (parentheses aside).
  bool negates(TSNode condition, TSNode test) const
  {
    TSNode value = condition;

    if (kind(value) == Kind::ConditionClause)
      value = field(value, "value");

    value = unparenthesised(value);
    return kind(value) == Kind::UnaryExpression &&
           same(unparenthesised(field(value, "argument")), test);
  }

  // A template argument list's text without its angle brackets.
  std::string_view innerText(TSNode templateArguments) const
  {
    const std::string_view spelled = text(templateArguments);
    return spelled.size() >= 2 ? spelled.substr(1, spelled.size() - 2)
                               : std::string_view{};
  }

  void run()
  {
    for (const TSNode call : f.aliveCalls)
      isAlive(call);

    for (const TSNode call : f.hasCalls)
      hasThenGet(call);

    for (const TSNode loop : f.loops)
    {
      if (rowOf(loop, m_row))
      {
        rowLookup(loop, m_row);
        filterInLoop(loop, m_row);
        unusedRowEntity(loop, m_row);
        rowComponentCopy(loop, m_row);
      }

      if (namedRowOf(loop, m_named))
      {
        unusedRowComponent(loop, m_named);
        mutableRow(loop, m_named);
      }

      reverseScan(loop);
      descendantSearch(loop);
    }

    for (const TSNode loop : f.walks)
      ancestorSearch(loop);

    for (const TSNode call : f.lookups)
    {
      componentPointer(call);
      mutableLookup(call);
    }

    for (const TSNode call : f.sceneDataCalls)
      mutableLookup(call);

    for (const TSNode constructor : f.constructors)
      setupInConstructor(constructor);
  }
};

} // namespace

void runEntityRules(LintFile& file)
{
  Rules rules(file);
  rules.run();
}

} // namespace sfs::lsp::lint
