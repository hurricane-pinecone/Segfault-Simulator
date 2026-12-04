#pragma once

#include "sfs/codegen/model.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct TSParser;
struct TSTree;
struct TSNode;

namespace sfs::codegen
{

/**
 * Find a header's script types and their editable fields.
 *
 * A script type with an engine base is the class or struct named after the
 * file (compared case-insensitively, so spawnSystem.h declares SpawnSystem):
 * its base decides the kind (sfs::GameObject, sfs::System, sfs::Service,
 * sfs::MeshSource, sfs::ScriptableObject or another reflected type). A
 * component is a class or struct at namespace scope marked [[sfs::component]]
 * (`struct [[sfs::component]] Health {};`), wherever it is and however many
 * share a header: the one named after the file is ParseResult::type, the
 * others are in ParseResult::components. A type with no base and no marker is
 * plain, never registered. Fields are public data members (minus
 * [[sfs::hide]]) plus non-public ones marked [[sfs::show]]; static members
 * and methods are ignored. A pointer, reference or array field is skipped
 * with a warning.
 *
 * A marked component can't have a base; nested and template ones are warned
 * about and skipped. A header nothing of which is registered gets
 * unmarked-component on each unmarked baseless type when it's in a folder
 * named `components`, else no-script-type (with a fix marking the struct named
 * after the file, if there is one).
 * [[sfs::scene_data]] marks data the scene holds one of
 * (TypeKind::SceneData), the file's type or another, registered as
 * [[sfs::component]] registers a component; on a component, an event, a type
 * with a base, or an unnamed, nested, template or inline-namespace type it's
 * an error. [[sfs::relationship(...)]] marks a component as a relationship
 * (TypeModel::relation, with its options); on scene data, an event, a type
 * with a base, or an unnamed, nested, template or inline-namespace type, or
 * with a bad, unknown or repeated option, it's an error.
 *
 * A struct or enum marked [[sfs::reflect]] (`struct [[sfs::reflect]] Wave`,
 * `enum class [[sfs::reflect]] Swing`, at namespace scope or nested in a
 * named class, the file's type included) is a value type fields may hold: a
 * struct is in ParseResult::valueStructs with its fields, and every class,
 * struct, enum and alias declared outside functions and templates is in
 * ParseResult::declarations. A field whose type needs looking up among them
 * (an enum, a struct, an alias, a list or set of one) is left pending, for
 * resolveFields() to resolve once every header of the run is read.
 */
// A UI header (*.ui.h) is skipped: nothing in it is a script or a component.
ParseResult parseHeader(std::string_view source,
                        const std::filesystem::path& path);

/**
 * parseHeader() on a syntax tree the caller already has (sfs-lsp's, kept up to
 * date as the file is edited), instead of parsing the text again.
 *
 * @param source the header's text, which `tree` was parsed from
 * @param path the header
 * @param tree its tree-sitter C++ tree; null gives an empty result
 * @return as parseHeader(source, path)
 */
ParseResult parseHeader(std::string_view source,
                        const std::filesystem::path& path,
                        const TSTree* tree);

/**
 * The field kind (FieldModel::kind) codegen gives a field of a type, from its
 * spelling alone: what needs no lookup of the run's declarations.
 *
 * @param type the type as written, e.g. "glm::vec3" or "sfs::AssetRef<Spec>"
 * @param insideSfs whether the field is declared inside namespace sfs, where
 *   `Entity` means sfs::Entity
 * @return e.g. "Vec3" or "AssetRef", a list of one of the plain kinds as
 *   "List<Float>"; empty for any other type (an enum or struct is looked up
 *   later, by resolveFields())
 */
std::string fieldKindOf(std::string_view type, bool insideSfs);

/**
 * The byte ranges of the attributes written after an enum's key, as in
 * `enum class [[sfs::reflect]] Swing`: standard C++, which tree-sitter's C++
 * grammar can't read. parseCpp() hides them from the parser, and codegen
 * reads them from the text. Comments and string literals are skipped.
 *
 * @param source C++ text
 * @return each `[[...]]`, in order; empty when there's none
 */
std::vector<std::pair<uint32_t, uint32_t>>
enumAttributeRanges(std::string_view source);

/**
 * Parses C++ text with tree-sitter as every SFS tool must: the attributes
 * after an enum's key (enumAttributeRanges()) read as blanks, so the rest of
 * the tree is whole, and every node keeps its place in the text.
 *
 * @param parser a C++ parser
 * @param source the text
 * @param old the tree of the text before an edit, to reuse; null for none.
 *   It's left unused when the text has enum attributes, or `hadMasks` says
 *   the old text had.
 * @param hadMasks whether the old tree's text had enum attributes; on return,
 *   whether this text has (null: neither)
 * @return the new tree, which the caller deletes
 */
TSTree* parseCpp(TSParser* parser,
                 std::string_view source,
                 const TSTree* old = nullptr,
                 bool* hadMasks = nullptr);

/**
 * A std::array's item type and length, from a normalised type spelling.
 * @param type the type, e.g. "std::array<glm::vec3, 3>"
 * @return the item type ("glm::vec3") and the length as written ("3", or a
 *   constant's name), each normalised; nothing when `type` isn't
 *   `std::array<T, N>`
 */
std::optional<std::pair<std::string, std::string>>
arrayArguments(std::string_view type);

/**
 * A template's one argument, from a normalised type spelling.
 * @param type the type, e.g. "std::vector<Wave>"
 * @param name the template, e.g. "std::vector"
 * @return the argument, normalised ("Wave"); nothing when `type` isn't
 *   `name<...>`
 */
std::optional<std::string> templateArgument(std::string_view type,
                                            std::string_view name);

/** A file's whole contents; empty when it can't be read. */
std::string readFile(const std::filesystem::path& path);

/** The text of `source` a tree-sitter node covers; empty for a null node. */
std::string_view nodeText(std::string_view source, TSNode node);

/** A node's child by field name (tree-sitter's), e.g. "name". */
TSNode childField(TSNode node, std::string_view name);

/**
 * A type as written, with whitespace made canonical the way codegen compares
 * types: runs of spaces made one, none around `::`.
 * @param text the type as written, e.g. "game :: Found"
 * @return e.g. "game::Found"
 */
std::string normaliseType(std::string_view text);

/**
 * SFS's event handle types, unqualified: what a system or object keeps as a
 * member, and a component shouldn't hold.
 */
inline constexpr std::array<std::string_view, 4> kEventHandleTypes = {
    "EventConsumer",
    "EventRequester",
    "EventBroadcast",
    "Responder"};

/**
 * Reads a using-declaration, using-directive, type alias (`using` or
 * `typedef`) or namespace alias into the names a file brings into scope; any
 * other node adds nothing.
 *
 * @param node the declaration
 * @param source the file's text
 * @param file the file
 * @param scopes the namespaces around it, outermost first
 * @param out gains the name
 */
void readUsingName(TSNode node,
                   std::string_view source,
                   const std::filesystem::path& file,
                   std::vector<std::string> scopes,
                   std::vector<UsingName>& out);

/** Whether a namespace name is SFS's or inside it: "sfs" or "sfs::...". */
bool isSfsNamespace(std::string_view name);

/** The source range a tree-sitter node covers. */
SourceRange rangeOf(TSNode node);

/**
 * Find a UI header's (*.ui.h) structs and classes, at namespace scope: the
 * views (with a body() method) and what they show. Fields are the public,
 * non-static, non-const data members that aren't pointers, references or
 * arrays. Templates and nested types are left out.
 */
UiParseResult parseUiHeader(std::string_view source,
                            const std::filesystem::path& path);

/**
 * Check that no two types, and no two marked enums, share a registered
 * (unqualified) name, which would make one replace the other in the
 * reflection registry, or let saved values of one be read as the other's.
 *
 * @param types Every type of one codegen run, in header order.
 * @param enums Every marked enum of the run, in header order.
 * @return An error at each later duplicate, naming the header of the first.
 */
std::vector<Diagnostic>
checkNames(const std::vector<TypeModel>& types,
           const std::vector<TypeDeclaration>& enums = {});

} // namespace sfs::codegen
