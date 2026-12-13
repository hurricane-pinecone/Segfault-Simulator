#pragma once

#include "engine/core/ecs/facilityAccess.h"
#include "engine/core/ecs/service.h"
#include "engine/core/ecs/system.h"
#include "engine/core/logger/logger.h"
#include "engine/core/util/typeKey.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/saves/saveStore.h"
#include "engine/runtime/sceneManager/scene.h"

#include <filesystem>
#include <string>
#include <string_view>

namespace sfs
{

namespace facility
{

/**
 * The game's saves, as game code keeps them (`saves()` on a System, Service,
 * GameObject or Scene), as Unity's `Application.persistentDataPath` with
 * `JsonUtility` and Godot's `user://`: any reflected struct written to a
 * named file in the game's own folder for its user files, and read back.
 *
 *   struct [[sfs::reflect]] Progress
 *   {
 *     int coins = 0;
 *     std::vector<std::string> unlocked;
 *   };
 *
 *   saves().save("progress", progress);
 *   Progress progress;
 *   saves().load("progress", progress); // false: none yet, keep the defaults
 *
 * A save is a JSON file of the struct's fields, as a scene file holds a
 * component's, written whole or not at all. Loading sets the fields the file
 * has, so a save made before a field was added still loads. Reading and
 * writing are done there and then on the calling thread: a save is small and
 * made now and then (a run's end, a setting changed), not every frame.
 *
 * The folder is the host's (the player's, the editor's; Game::setSaveFolder()):
 * %APPDATA%\SegfaultSimulator\<game>\saves\ on Windows,
 * ~/.local/share/SegfaultSimulator/<game>/saves/ on Linux, or `--save-dir`'s.
 * Where the host gave none (a tool, a test), available() is false and the
 * calls do nothing, with one warning a run.
 *
 * A value handle: get it where it's used.
 */
class Saves
{
public:
  /** @return whether the game has a folder to keep saves in */
  bool available() const;

  /**
   * Whether there's a save of a name.
   * @param name the save's name: 1 to 64 letters, digits, '-', '_' and '.'
   * @return whether it's there
   */
  bool exists(std::string_view name) const;

  /** @return the folder the saves are kept in; empty when there's none */
  std::filesystem::path folder() const;

  /** @return the game's saves */
  static Saves in();

  /**
   * Reads a save into a reflected struct: the fields the file has are set,
   * the rest keep the values they had.
   * @tparam T a reflected type ([[sfs::reflect]], scene data, a component)
   * @param name the save's name: 1 to 64 letters, digits, '-', '_' and '.'
   * @param data what's read into
   * @return whether there was a save to read (none yet is no error; one
   *         that can't be read, or holds another type, is logged)
   */
  template <typename T>
  bool load(std::string_view name, T& data) const
  {
    const reflect::TypeInfo* type = typeOf<T>();
    return type && ready() && detail::readSave(name, *type, &data);
  }

  /**
   * Removes a save.
   * @param name the save's name
   * @return whether there was one, and it's gone
   */
  bool remove(std::string_view name) const;

  /**
   * Writes a reflected struct as a save, replacing the one of that name, whole
   * or not at all.
   * @tparam T a reflected type ([[sfs::reflect]], scene data, a component)
   * @param name the save's name: 1 to 64 letters, digits, '-', '_' and '.'
   * @param data what's saved
   * @return whether it was written (a failure is logged)
   */
  template <typename T>
  bool save(std::string_view name, const T& data) const
  {
    const reflect::TypeInfo* type = typeOf<T>();
    return type && ready() && detail::writeSave(name, *type, &data);
  }

private:
  Saves() = default;

  // Whether there's a folder; warns once a run when there isn't.
  bool ready() const;

  // T's reflected type, or null (logged once) when it isn't reflected.
  template <typename T>
  static const reflect::TypeInfo* typeOf()
  {
    const reflect::TypeInfo* type =
        detail::reflectedType(detail::componentTypeKey<T>());

    if (!type)
    {
      static bool warned = false;

      if (!warned)
        LOG_ERROR("saves() keeps reflected types: mark " +
                  detail::readableTypeName(detail::componentTypeKey<T>()) +
                  " [[sfs::reflect]]");

      warned = true;
    }

    return type;
  }
};

} // namespace facility

inline facility::Saves System::saves() const { return facility::Saves::in(); }

inline facility::Saves Service::saves() const { return facility::Saves::in(); }

inline facility::Saves GameObject::saves() const
{
  return facility::Saves::in();
}

inline facility::Saves Scene::saves() { return facility::Saves::in(); }

} // namespace sfs
