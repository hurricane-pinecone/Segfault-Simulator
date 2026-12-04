#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>

// Starting code for new scripts: what Scripts -> New ... writes into the
// project's scripts folder, in a header named after the type. Each template
// carries what the engine finds its kind of type by, with no registration
// needed: a base class (game objects, systems, services, scriptable
// objects), or a marker ([[sfs::component]], [[sfs::tag]], [[sfs::reflect]],
// an event's or a relationship's).
namespace scriptTemplates
{

enum class Kind
{
  GameObject,       // behaviour attached to an entity (onCreate / onUpdate)
  System,           // runs over every entity with certain components
  Service,          // runs only when its events bring it something
  Component,        // plain data on an entity
  Tag,              // a component with no data: it marks an entity
  Relationship,     // a link from an entity to another, kept both ways
  ScriptableObject, // shared data kept in .asset files
  ValueStruct,      // plain data a field or a list's items hold
  Enum,             // values a field can hold, saved by name
  NewsEvent,        // news: something happened
  EntityNewsEvent,  // news about one entity
  Request,          // a request about an entity, and its response
};

/** Every kind, in the order the New menus list them. */
std::span<const Kind> kinds();

/** Whether `name` is usable as a C++ class name. */
bool isValidName(const std::string& name);

/**
 * A kind's name in the New menus and the New Script dialog, e.g. "Value
 * Struct".
 */
const char* label(Kind kind);

/**
 * Write `<folder>/<name>.h` from the template for `kind`, `folder` being the
 * scripts folder or one inside it.
 *
 * @return the new file, or nothing (logged) if the name is invalid or a script
 * of that name (or of a type the template declares beside it, a request's
 * response) already exists anywhere in the scripts folder (type names must be
 * unique).
 */
std::optional<std::filesystem::path>
create(Kind kind,
       const std::string& name,
       const std::filesystem::path& scriptsFolder,
       const std::filesystem::path& folder);

/**
 * The name of a request's response, which its template declares beside it:
 * its name with "Request" at the end replaced by "Response" (else
 * "Response" added), e.g. OpenDoorRequest -> OpenDoorResponse.
 *
 * @param request the request's name
 * @return the response's
 */
std::string responseName(const std::string& request);

/**
 * The source a template writes for a type called `name`.
 *
 * @param kind the template
 * @param name the type's name, also the file's
 * @return the header's text
 */
std::string source(Kind kind, const std::string& name);

/**
 * Whether a separator goes above the kind in the New menus: the first of
 * each group (scripts that run, data, events).
 */
bool startsGroup(Kind kind);

} // namespace scriptTemplates
