#pragma once

#include "sfs/codegen/model.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// The value types reflected fields hold beyond the built-in kinds: enums and
// structs marked [[sfs::reflect]], sets of an enum's values, and lists. A field
// whose type needs a lookup is parsed as pending (FieldModel::pending), and
// resolveFields() looks it up among the declarations of every header of the
// run (codegen) or the project (sfs-lsp's index).
namespace sfs::codegen
{

/**
 * Sets a field's kind from a kind name: a FieldKind enumerator such as "Vec3",
 * or a list as "List<Float>" (kind "List", element "Float").
 *
 * @param field the field
 * @param kind the kind name, as fieldKindOf() gives it
 */
void setFieldKind(FieldModel& field, std::string_view kind);

/**
 * A field's kind as attributes are checked against it (appliesTo()): its kind,
 * or a list's as "List<Item>".
 */
std::string attributeKind(const FieldModel& field);

/**
 * Whether a std::array's length, as written, is a plain number ("3", "3u"),
 * which the generated code can spell anywhere; otherwise it names a constant.
 */
bool isArrayLength(std::string_view length);

/**
 * Whether a list may hold values of a field kind (not JSON, asset or entity
 * references, or a list); a std::vector can't hold bools either.
 */
bool isListItemKind(std::string_view kind);

/**
 * Applies a field attribute to a field whose kind is known, or warns
 * (attribute-field-type) that it doesn't apply to the field's type.
 *
 * @param attribute the attribute
 * @param field the field; its kind is set
 * @param header the file the field is in
 * @param diagnostics gains the warning
 */
void applyFieldAttribute(const PendingAttribute& attribute,
                         FieldModel& field,
                         const std::filesystem::path& header,
                         std::vector<Diagnostic>& diagnostics);

/**
 * Whether a field of known kind may be on `type`: entity references belong on
 * components (entity-field) and not yet in value structs (entity-in-struct).
 *
 * @param field the field
 * @param type the type declaring it
 * @param range where the field is declared
 * @param header the file it's in
 * @param diagnostics gains the warning when it may not
 * @return whether it's kept
 */
bool fieldFits(const FieldModel& field,
               const TypeModel& type,
               const SourceRange& range,
               const std::filesystem::path& header,
               std::vector<Diagnostic>& diagnostics);

/**
 * The declarations a field's type is looked up among, by qualified name: those
 * of every header of a codegen run, or of a project's scripts. It refers to the
 * declarations where they are, so they must outlive it, unchanged.
 */
class TypeTable
{
public:
  /** Adds a header's declarations (ParseResult::declarations). */
  void add(std::span<const TypeDeclaration> declarations);

  /**
   * Every declaration of `qualifiedName`, e.g. "game::Door::Swing".
   * @return them, empty when there's none
   */
  std::span<const TypeDeclaration* const>
  find(std::string_view qualifiedName) const;

private:
  // Hashes std::string and std::string_view alike.
  struct NameHash
  {
    using is_transparent = void;

    std::size_t operator()(std::string_view name) const;
  };

  std::unordered_map<std::string,
                     std::vector<const TypeDeclaration*>,
                     NameHash,
                     std::equal_to<>>
      m_byName;
};

/**
 * Looks up the types of a type's pending fields from where the type is
 * declared, as C++ does (its classes, then each enclosing namespace, following
 * aliases), and sets each one's kind: an enum or struct marked
 * [[sfs::reflect]], a set of an enum's values (sfs::EnumSet<E>), a list
 * (std::vector<T>), or a built-in kind named through an alias. Their waiting
 * attributes are applied. A field that can't be held is dropped from
 * `type.fields`, with a diagnostic: field-type for a type it doesn't know,
 * unmarked-value-type (with a fix marking the type), component-as-value,
 * ambiguous-type, list-of-list, entity-field or entity-in-struct.
 *
 * @param type the type; its pending fields are resolved or dropped
 * @param table the declarations to look up among
 * @param diagnostics gains the problems, in `type.header`
 */
void resolveFields(TypeModel& type,
                   const TypeTable& table,
                   std::vector<Diagnostic>& diagnostics);

/**
 * Checks a run's value structs, their fields resolved, for a struct that holds
 * itself through its fields and lists (value-struct-cycle) and for nesting
 * more than 8 deep (value-struct-depth).
 *
 * @param structs every value struct of the run
 * @param diagnostics gains the errors
 */
void checkValueStructs(std::span<const TypeModel> structs,
                       std::vector<Diagnostic>& diagnostics);

} // namespace sfs::codegen
