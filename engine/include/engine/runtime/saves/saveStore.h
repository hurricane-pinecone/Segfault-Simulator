#pragma once

#include <filesystem>
#include <string_view>

namespace sfs
{

namespace reflect
{
struct TypeInfo;
} // namespace reflect

namespace detail
{

/**
 * The folder the game's saves go in, process-wide: set by the host (the
 * player, the editor: Game::setSaveFolder()) before the game plays. Empty
 * until then (a tool or test), when saves().available() is false.
 * @param folder the folder (made when the first save is written); empty: none
 */
void setSaveFolder(const std::filesystem::path& folder);

/** @return the folder the game's saves go in; empty when the host set none */
std::filesystem::path saveFolder();

/**
 * The reflected type a type key names (componentTypeKey<T>()), found in the
 * type registry by its readable name, its namespaces dropped one at a time
 * ("game::Progress", then "Progress"), as codegen registers types by their
 * name in their namespace.
 * @param typeKey the type's key
 * @return the type, or null when it isn't reflected
 */
const reflect::TypeInfo* reflectedType(std::string_view typeKey);

/**
 * Whether a save's name is one the store takes: 1 to 64 letters, digits,
 * '-', '_' and '.', not starting with '.', so it can't name a file outside
 * the folder.
 * @param name the save's name
 * @return whether it's valid
 */
bool validSaveName(std::string_view name);

/**
 * Reads a save into an object of its type: the fields the file has are set,
 * the rest keep their values (a save made before a field was added loads).
 * @param name the save's name
 * @param type the object's reflected type
 * @param object the object
 * @return whether there was a save of that name, of that type, that could be
 *         read (a missing one is no error; a broken one is logged)
 */
bool readSave(std::string_view name,
              const reflect::TypeInfo& type,
              void* object);

/**
 * Removes a save.
 * @param name the save's name
 * @return whether there was one, and it's gone
 */
bool removeSave(std::string_view name);

/**
 * Whether there's a save of a name.
 * @param name the save's name
 * @return whether its file is there
 */
bool saveExists(std::string_view name);

/**
 * Writes an object's reflected fields as a save, whole or not at all: to a
 * file beside it first, then moved over the old one, so a crash mid-write
 * leaves the last save as it was.
 * @param name the save's name
 * @param type the object's reflected type
 * @param object the object
 * @return whether it was written (a failure is logged)
 */
bool writeSave(std::string_view name,
               const reflect::TypeInfo& type,
               const void* object);

} // namespace detail

} // namespace sfs
