#include "sfs/codegen/valueTypes.h"

#include "sfs/codegen/attributes.h"
#include "sfs/codegen/generator.h"
#include "sfs/codegen/model.h"
#include "sfs/codegen/parser.h"
#include "sfs/codegen/rules.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs::codegen
{

namespace
{

// How many aliases a field's type may be looked up through.
constexpr int MAX_ALIASES = 8;
// How deep reflected structs may nest.
constexpr std::size_t MAX_STRUCT_DEPTH = 8;

// What a type spelling is, once looked up: a kind and what goes with it, or,
// with no kind, why a field can't hold it.
struct Lookup
{
  // A kind name (setFieldKind()); empty when the type can't be held.
  std::string kind;
  // Enum, EnumSet, Struct, or a List of one: the type.
  std::string valueType;
  std::string valueCppType;
  // AssetRef, AssetRefList: the scriptable object type.
  std::string assetType;
  // A List that's a std::array: its length as written.
  std::string arraySize;
  // Why it can't be held: the rule, the message, and a fix.
  RuleId rule = RuleId::FieldType;
  std::string message;
  std::string fixTitle;
  std::vector<TextEdit> fix;
};

// Looks the types of one type's fields up.
class Resolver
{
public:
  Resolver(const TypeTable& table, const TypeModel& type)
      : m_table(table), m_type(type)
  {
    m_scopes = type.scopes;
    m_scopes.insert(m_scopes.end(), type.classes.begin(), type.classes.end());
    m_scopes.push_back(type.name);
  }

  // What `field`'s type is, looked up from the type's scopes.
  Lookup lookUp(const FieldModel& field)
  {
    m_field = field.name;
    return classify(field.type, m_scopes, 0);
  }

  // A type named by `written` from the type's scopes, in full, as the
  // generated code (outside them) must name it: the run's declaration of it,
  // or `written` when the run doesn't declare it (an engine type).
  std::string qualify(const std::string& written) const
  {
    for (const std::string& candidate : lookupCandidates(written, m_scopes))
      if (!m_table.find(candidate).empty())
        return candidate;

    return written;
  }

private:
  Lookup classify(std::string_view written,
                  const std::vector<std::string>& scopes,
                  int aliases)
  {
    std::string spelling = normaliseType(written);

    // An elaborated name (`struct Wave`, `enum Swing`) is the name.
    for (const std::string_view key :
         {"struct ", "class ", "enum class ", "enum struct ", "enum "})
      if (spelling.starts_with(key))
      {
        spelling.erase(0, key.size());
        break;
      }

    const bool sfs = !scopes.empty() && isSfsNamespace(scopes.front());
    Lookup found;

    if (std::string kind = fieldKindOf(spelling, sfs); !kind.empty())
    {
      if (kind == "AssetRef" || kind == "AssetRefList")
      {
        const std::string unqualified =
            spelling.starts_with("sfs::") ? spelling.substr(5) : spelling;
        found.assetType = templateArgument(unqualified, kind).value_or("");
      }

      found.kind = std::move(kind);
      return found;
    }

    if (const std::optional<std::string> item =
            templateArgument(spelling, "std::vector"))
      return listOf(*item, spelling, scopes, aliases);

    if (const auto array = arrayArguments(spelling))
      return arrayOf(array->first, array->second, spelling, scopes, aliases);

    std::optional<std::string> member =
        templateArgument(spelling, "sfs::EnumSet");

    if (!member && sfs)
      member = templateArgument(spelling, "EnumSet");

    if (member)
      return setOf(*member, spelling, scopes, aliases);

    return named(spelling, scopes, aliases);
  }

  // std::vector<item>: a list of one of the kinds a list holds.
  Lookup listOf(const std::string& item,
                const std::string& spelling,
                const std::vector<std::string>& scopes,
                int aliases)
  {
    Lookup inner = classify(item, scopes, aliases);

    if (inner.kind.empty())
      return inner;

    if (inner.kind == "Entity")
    {
      inner.kind = "EntityList";
      return inner;
    }

    if (inner.kind.starts_with("List") || inner.kind == "EntityList" ||
        inner.kind == "AssetRefList")
      return refuse(RuleId::ListOfList,
                    "The field " + m_field + " is a list of lists (" +
                        spelling +
                        "), which isn't reflected. Put the inner list in a "
                        "[[sfs::reflect]] struct and list those.");

    if (inner.kind == "Bool")
      return refuse(RuleId::FieldType,
                    "The field " + m_field +
                        " is a std::vector<bool>, which C++ packs into bits, "
                        "so it isn't reflected and is skipped. List a "
                        "[[sfs::reflect]] struct holding a bool instead.");

    if (inner.kind == "AssetRef")
      return refuse(RuleId::FieldType,
                    "The field " + m_field +
                        " is a list of asset references, so it's skipped. Use "
                        "sfs::AssetRefList<" +
                        inner.assetType + ">, which the editor lists.");

    if (!isListItemKind(inner.kind))
      return refuse(RuleId::FieldType,
                    "The editor can't edit lists of " + item +
                        ", so the field " + m_field +
                        " is skipped. List a type the editor can edit.");

    Lookup found = std::move(inner);
    found.kind = "List<" + found.kind + ">";
    return found;
  }

  // std::array<item, length>: a fixed list of one of the kinds a list holds,
  // bools included (a std::array of them is plain bools).
  Lookup arrayOf(const std::string& item,
                 const std::string& length,
                 const std::string& spelling,
                 const std::vector<std::string>& scopes,
                 int aliases)
  {
    Lookup inner = classify(item, scopes, aliases);

    if (inner.kind.empty())
      return inner;

    if (inner.kind.starts_with("List") || inner.kind == "EntityList" ||
        inner.kind == "AssetRefList")
      return refuse(RuleId::ListOfList,
                    "The field " + m_field + " is an array of lists (" +
                        spelling +
                        "), which isn't reflected. Put the inner list in a "
                        "[[sfs::reflect]] struct and hold those.");

    if (inner.kind == "Entity")
      return refuse(RuleId::FieldType,
                    "The field " + m_field +
                        " is an array of entity references, which isn't "
                        "reflected, so it's skipped. Use a "
                        "std::vector<sfs::Entity>.");

    if (inner.kind == "AssetRef")
      return refuse(RuleId::FieldType,
                    "The field " + m_field +
                        " is an array of asset references, so it's skipped. "
                        "Use sfs::AssetRefList<" +
                        inner.assetType + ">, which the editor lists.");

    if (!isListItemKind(inner.kind))
      return refuse(RuleId::FieldType,
                    "The editor can't edit arrays of " + item +
                        ", so the field " + m_field +
                        " is skipped. Hold a type the editor can edit.");

    Lookup found = std::move(inner);
    found.kind = "List<" + found.kind + ">";
    found.arraySize = length;
    return found;
  }

  // sfs::EnumSet<member>: a set of a reflected enum's values.
  Lookup setOf(const std::string& member,
               const std::string& spelling,
               const std::vector<std::string>& scopes,
               int aliases)
  {
    Lookup inner = classify(member, scopes, aliases);

    if (inner.kind.empty())
      return inner;

    if (inner.kind != "Enum")
      return refuse(RuleId::FieldType,
                    "The field " + m_field + " is an " + spelling +
                        ", but an sfs::EnumSet holds an enum's values, so it's "
                        "skipped. Use an enum marked [[sfs::reflect]].");

    inner.kind = "EnumSet";
    return inner;
  }

  // A type by name: an enum or struct of the run, or an alias of a type.
  Lookup named(const std::string& spelling,
               const std::vector<std::string>& scopes,
               int aliases)
  {
    for (const std::string& candidate : lookupCandidates(spelling, scopes))
    {
      const std::span<const TypeDeclaration* const> declarations =
          m_table.find(candidate);

      if (declarations.empty())
        continue;

      const TypeDeclaration* chosen = declarations.front();

      // An alias naming the type declared beside it (`typedef struct Wave
      // Wave;`) is the same type.
      for (const TypeDeclaration* other : declarations.subspan(1))
        if (declaredAs(*other, aliases) != declaredAs(*chosen, aliases))
        {
          std::string places;

          for (const TypeDeclaration* declaration : declarations)
            places += (places.empty() ? "" : ", ") +
                      declaration->header.filename().string() + ":" +
                      std::to_string(declaration->nameRange.startRow + 1);

          return refuse(RuleId::AmbiguousType,
                        "The field " + m_field + "'s type " + spelling +
                            " could be any of the " + candidate +
                            " declared in " + places +
                            ". Qualify it, or rename one of them.");
        }

      // An alias goes on to what it names, where that's a declaration.
      const TypeDeclaration& declaration = *declaredAs(*chosen, aliases);

      switch (declaration.kind)
      {
      case TypeDeclaration::Kind::Alias:
        if (aliases >= MAX_ALIASES)
          break;

        return classify(declaration.target, declaration.scopes, aliases + 1);
      case TypeDeclaration::Kind::Enum:
        if (!declaration.marked)
          return unmarked(declaration, "enum class");

        return value("Enum", declaration);
      case TypeDeclaration::Kind::Struct:
        if (declaration.marked)
          return value("Struct", declaration);

        if (!declaration.role.empty())
          return heldByValue(declaration);

        return unmarked(declaration, "struct");
      }
    }

    return refuse(RuleId::FieldType,
                  "The editor can't edit fields of type " + spelling +
                      " yet, so the field " + m_field +
                      " is skipped. Use a type the editor can edit.");
  }

  // The enum or struct a declaration is, through any aliases (itself when
  // it isn't an alias, or its alias leads to no one declaration).
  const TypeDeclaration* declaredAs(const TypeDeclaration& declaration,
                                    int aliases) const
  {
    const TypeDeclaration* at = &declaration;

    for (int depth = aliases;
         at->kind == TypeDeclaration::Kind::Alias && depth < MAX_ALIASES;
         ++depth)
    {
      const TypeDeclaration* next = nullptr;

      for (const std::string& candidate :
           lookupCandidates(at->target, at->scopes))
      {
        const std::span<const TypeDeclaration* const> found =
            m_table.find(candidate);

        // An alias of its own name names what's beside it.
        for (const TypeDeclaration* other : found)
          if (other != at)
          {
            next = other;
            break;
          }

        if (next || !found.empty())
          break;
      }

      if (!next)
        return at;

      at = next;
    }

    return at;
  }

  // A reflected enum's or struct's kind.
  static Lookup value(std::string_view kind, const TypeDeclaration& declaration)
  {
    Lookup found;
    found.kind = kind;
    found.valueType = declaration.name;
    found.valueCppType = declaration.qualifiedName;
    return found;
  }

  // An unmarked enum or struct: an error whose fix marks it.
  Lookup unmarked(const TypeDeclaration& declaration, std::string_view key)
  {
    Lookup found = refuse(
        RuleId::UnmarkedValueType,
        "The field " + m_field + " holds " + declaration.name +
            ", which isn't marked [[sfs::reflect]], so the editor can't show "
            "it and files can't save it. Mark it (" +
            std::string(key) + " [[sfs::reflect]] " +
            declaration.qualifiedName.substr(
                declaration.qualifiedName.rfind("::") == std::string::npos
                    ? 0
                    : declaration.qualifiedName.rfind("::") + 2) +
            "), or hide the field with [[sfs::hide]].");
    const SourceRange& name = declaration.nameRange;
    found.fixTitle = "Mark " + declaration.name + " [[sfs::reflect]]";
    found.fix.push_back(
        {{name.startRow, name.startColumn, name.startRow, name.startColumn},
         "[[sfs::reflect]] ",
         declaration.header == m_type.header ? std::filesystem::path()
                                             : declaration.header});
    return found;
  }

  // A script type or an event used as a field's value: an error.
  Lookup heldByValue(const TypeDeclaration& declaration)
  {
    std::string instead =
        "Hold an sfs::Entity that has it, or move the data into a "
        "[[sfs::reflect]] struct.";

    if (declaration.role == "a scriptable object")
      instead = "Hold an sfs::AssetRef<" + declaration.name + "> to one.";
    else if (declaration.role == "an event")
      instead = "Events are sent, never held: move the data into a "
                "[[sfs::reflect]] struct.";
    else if (declaration.role != "a component")
      instead = "Move the data it holds into a [[sfs::reflect]] struct.";

    return refuse(RuleId::ComponentAsValue,
                  "The field " + m_field + " holds " + declaration.name +
                      ", which is " + declaration.role +
                      ", so a field can't hold it by value. " + instead);
  }

  static Lookup refuse(RuleId rule, std::string message)
  {
    Lookup found;
    found.rule = rule;
    found.message = std::move(message);
    return found;
  }

  const TypeTable& m_table;
  const TypeModel& m_type;
  std::vector<std::string> m_scopes;
  std::string m_field;
};

// Walks a run's value structs for cycles and depth.
class StructGraph
{
public:
  StructGraph(std::span<const TypeModel> structs,
              std::vector<Diagnostic>& diagnostics)
      : m_structs(structs), m_diagnostics(diagnostics),
        m_state(structs.size(), State::New), m_depth(structs.size(), 1)
  {
    for (std::size_t i = 0; i < structs.size(); ++i)
      m_index.emplace(structs[i].qualifiedName, i);
  }

  void check()
  {
    for (std::size_t i = 0; i < m_structs.size(); ++i)
      if (m_state[i] == State::New)
        visit(i);

    for (std::size_t i = 0; i < m_structs.size(); ++i)
      if (m_depth[i] == MAX_STRUCT_DEPTH + 1)
        m_diagnostics.push_back(
            {RuleId::ValueStructDepth,
             m_structs[i].header,
             m_structs[i].nameRange,
             registeredName(m_structs[i]) + " holds reflected structs " +
                 std::to_string(MAX_STRUCT_DEPTH + 1) +
                 " deep, through its fields and lists, past the " +
                 std::to_string(MAX_STRUCT_DEPTH) +
                 " allowed. Flatten the data."});
  }

private:
  enum class State : uint8_t
  {
    New,
    Open,
    Done,
  };

  void visit(std::size_t i)
  {
    m_state[i] = State::Open;
    const TypeModel& type = m_structs[i];

    for (const FieldModel& field : type.fields)
    {
      if (field.kind != "Struct" &&
          (field.kind != "List" || field.element != "Struct"))
        continue;

      const auto held = m_index.find(field.valueCppType);

      if (held == m_index.end())
        continue;

      const std::size_t j = held->second;

      if (m_state[j] == State::Open)
      {
        m_diagnostics.push_back(
            {RuleId::ValueStructCycle,
             type.header,
             field.nameRange,
             registeredName(type) + "'s field " + field.name + " holds " +
                 field.valueType + ", which leads back to " +
                 registeredName(type) +
                 ", so the data would never end. Hold an entity or asset "
                 "reference instead, or break the cycle."});
        continue;
      }

      if (m_state[j] == State::New)
        visit(j);

      m_depth[i] = std::max(m_depth[i], m_depth[j] + 1);
    }

    m_state[i] = State::Done;
  }

  std::span<const TypeModel> m_structs;
  std::vector<Diagnostic>& m_diagnostics;
  std::unordered_map<std::string, std::size_t> m_index;
  std::vector<State> m_state;
  std::vector<std::size_t> m_depth;
};

bool isEntityKind(std::string_view kind)
{
  return kind == "Entity" || kind == "EntityList";
}

} // namespace

void TypeTable::add(std::span<const TypeDeclaration> declarations)
{
  for (const TypeDeclaration& declaration : declarations)
    m_byName[declaration.qualifiedName].push_back(&declaration);
}

std::span<const TypeDeclaration* const>
TypeTable::find(std::string_view qualifiedName) const
{
  const auto found = m_byName.find(qualifiedName);

  if (found == m_byName.end())
    return {};

  return found->second;
}

std::size_t TypeTable::NameHash::operator()(std::string_view name) const
{
  return std::hash<std::string_view>()(name);
}

std::string registeredName(const TypeModel& type)
{
  std::string name;

  for (const std::string& owner : type.classes)
    name += owner + "::";

  return name + type.name;
}

void setFieldKind(FieldModel& field, std::string_view kind)
{
  constexpr std::string_view LIST = "List<";

  if (kind.starts_with(LIST) && kind.ends_with('>'))
  {
    field.kind = "List";
    field.element = kind.substr(LIST.size(), kind.size() - LIST.size() - 1);
    return;
  }

  field.kind = kind;
  field.element.clear();
}

std::string attributeKind(const FieldModel& field)
{
  return field.kind == "List" ? "List<" + field.element + ">" : field.kind;
}

bool isArrayLength(std::string_view length)
{
  std::size_t digits = 0;

  while (digits < length.size() &&
         std::isdigit(static_cast<unsigned char>(length[digits])))
    ++digits;

  if (digits == 0)
    return false;

  for (const char suffix : length.substr(digits))
    if (std::string_view("uUlLzZ").find(suffix) == std::string_view::npos)
      return false;

  return true;
}

bool isListItemKind(std::string_view kind)
{
  static constexpr std::string_view ITEMS[] = {"Bool",
                                               "Int",
                                               "UInt",
                                               "Float",
                                               "String",
                                               "Vec2",
                                               "Vec3",
                                               "Vec4",
                                               "Quat",
                                               "Mesh",
                                               "Prefab",
                                               "Enum",
                                               "EnumSet",
                                               "Struct"};
  return std::find(std::begin(ITEMS), std::end(ITEMS), kind) != std::end(ITEMS);
}

void applyFieldAttribute(const PendingAttribute& attribute,
                         FieldModel& field,
                         const std::filesystem::path& header,
                         std::vector<Diagnostic>& diagnostics)
{
  const AttributeInfo& info =
      attributes()[static_cast<std::size_t>(attribute.id)];

  if (!appliesTo(info, attributeKind(field)))
  {
    diagnostics.push_back(
        {RuleId::AttributeFieldType,
         header,
         attribute.range,
         "The attribute [[sfs::" + std::string(info.name) + "]] is for " +
             attributeFieldTypes(info) +
             " fields, so it's ignored here. Remove it, or change the "
             "field's type."});
    return;
  }

  switch (attribute.id)
  {
  case AttributeId::Range:
    field.range = {attribute.first, attribute.second};
    break;
  case AttributeId::Color:
    field.color = true;
    break;
  case AttributeId::Script:
    field.script = true;
    break;
  case AttributeId::Texture:
    field.texture = true;
    break;
  case AttributeId::Materials:
    field.materials = true;
    break;
  case AttributeId::Material:
    field.material = true;
    break;
  case AttributeId::EmissionLight:
    field.emissionLight = true;
    break;
  case AttributeId::ShowIf:
    field.showIf = attribute.first;
    break;
  case AttributeId::Part:
    field.part = attribute.first;
    field.partType = attribute.second;
    break;
  case AttributeId::Hide:
  case AttributeId::Show:
  case AttributeId::Component:
  case AttributeId::Tag:
  case AttributeId::Reflect:
  case AttributeId::SceneData:
  case AttributeId::Relationship:
  case AttributeId::EventNews:
  case AttributeId::EventEntityNews:
  case AttributeId::EventRequest:
  case AttributeId::EventResponse:
    break; // read by the parser, or not a field's
  }
}

bool fieldFits(const FieldModel& field,
               const TypeModel& type,
               const SourceRange& range,
               const std::filesystem::path& header,
               std::vector<Diagnostic>& diagnostics)
{
  if (!isEntityKind(field.kind))
    return true;

  // A struct's references would need a path through the struct and its
  // lists, which loading and the Inspector don't keep yet.
  if (type.kind == TypeKind::Struct)
  {
    diagnostics.push_back(
        {RuleId::EntityInStruct,
         header,
         range,
         "A reflected struct can't hold entity references yet, so this " +
             field.type +
             " field is skipped. Keep the reference on the component, or put "
             "a component on each entity it would name."});
    return false;
  }

  // Shared assets can't point at entities, and script fields can't yet.
  if (type.kind != TypeKind::Component && !type.component)
  {
    diagnostics.push_back(
        {RuleId::EntityField,
         header,
         range,
         "Entity reference fields belong on components, so this " + field.type +
             " field is skipped. Move it to a component, which a system can "
             "then read."});
    return false;
  }

  return true;
}

void resolveFields(TypeModel& type,
                   const TypeTable& table,
                   std::vector<Diagnostic>& diagnostics)
{
  Resolver resolver(table, type);

  for (auto field = type.fields.begin(); field != type.fields.end();)
  {
    if (!field->pending)
    {
      if (!field->assetType.empty())
        field->assetType = resolver.qualify(field->assetType);

      ++field;
      continue;
    }

    Lookup found = resolver.lookUp(*field);

    if (found.kind.empty())
    {
      diagnostics.push_back({found.rule,
                             type.header,
                             field->nameRange,
                             std::move(found.message),
                             std::move(found.fixTitle),
                             std::move(found.fix)});
      field = type.fields.erase(field);
      continue;
    }

    setFieldKind(*field, found.kind);
    field->valueType = std::move(found.valueType);
    field->valueCppType = std::move(found.valueCppType);
    field->assetType = found.assetType.empty()
                           ? std::string()
                           : resolver.qualify(found.assetType);
    field->arraySize = std::move(found.arraySize);
    field->pending = false;

    // The generated code names a private field's type in full, where a
    // constant's name may not resolve.
    if (!field->isPublic && !field->arraySize.empty() &&
        !isArrayLength(field->arraySize))
    {
      diagnostics.push_back(
          {RuleId::FieldType,
           type.header,
           field->nameRange,
           "The private field " + field->name + "'s array length, " +
               field->arraySize +
               ", isn't a number, so the field is skipped. Write its length "
               "as a number, or make the field public."});
      field = type.fields.erase(field);
      continue;
    }

    for (const PendingAttribute& attribute : field->pendingAttributes)
      applyFieldAttribute(attribute, *field, type.header, diagnostics);

    field->pendingAttributes.clear();

    if (!fieldFits(*field, type, field->nameRange, type.header, diagnostics))
    {
      field = type.fields.erase(field);
      continue;
    }

    ++field;
  }
}

void checkValueStructs(std::span<const TypeModel> structs,
                       std::vector<Diagnostic>& diagnostics)
{
  StructGraph(structs, diagnostics).check();
}

} // namespace sfs::codegen
