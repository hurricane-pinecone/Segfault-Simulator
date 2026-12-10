#pragma once

#include "engine/core/ecs/entity.h"

#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace sfs
{

class Scene;
class SceneSerializer;
struct RunOptions;

namespace reflect
{
struct TypeInfo;
}

/**
 * A run's state trace (docs/runtime/headless): every so many game seconds,
 * one line with the frame, the game time and hashes of the scene's state
 * (`--hash-every`, `--trace`), and the scene's whole state written out at
 * given game times (`--dump-at`, `--dump-dir`). Two runs that should be the
 * same compare line by line; the first line that differs says when they
 * parted, and dumps from both at that time say where.
 *
 * The state is every entity's reflected components, in id order, and the
 * scene's data, as the serializer reads them: what's hidden from reflection
 * (`[[sfs::hide]]`) isn't in it. An entity field is the entity's id, and a
 * relationship's target its id, so links count too. Meshes aren't in it:
 * one built at run time has no name to give.
 *
 * Its cost is a pass over every entity's components each time it's taken,
 * so take it every few seconds, not every frame. A debug feature.
 */
class StateTrace
{
public:
  /** Hashes of a scene's state. */
  struct Hashes
  {
    /** Of every entity's reflected components, in id order. */
    uint64_t entities = 0;
    /** Of the scene's data. */
    uint64_t sceneData = 0;
  };

  /**
   * After a frame: the trace's line if one is due, and a dump if one is.
   * @param scene the scene, between frames
   */
  void afterFrame(Scene& scene);

  /**
   * The run's last line, as it ends, whenever the last was.
   * @param scene the scene, as the run ends
   */
  void finish(Scene& scene);

  /**
   * Hashes a scene's state (see above).
   * @param scene the scene
   * @return its hashes
   */
  static Hashes hash(Scene& scene);

  /**
   * Starts the trace: its file opened (emptied) if it has one.
   * @param options the run's `hashEvery`, `trace`, `dumpAt` and `dumpDir`
   * @return false (logged) if the trace file can't be written
   */
  bool start(const RunOptions& options);

  /**
   * A scene's state, as a dump writes it: { "entities": [ { "id": n,
   * "<Component>": { fields }, ... }, ... ], "sceneData": { "<Type>": {
   * fields }, ... } }.
   * @param scene the scene
   * @return its state
   */
  static nlohmann::json state(Scene& scene);

private:
  // Writes the scene's state to a dump's file.
  void dump(Scene& scene, double at);
  // A component's fields, its entity references as ids.
  static nlohmann::json fieldsOf(const reflect::TypeInfo& type,
                                 void* object,
                                 const Entity& entity,
                                 const SceneSerializer& serializer);
  // Every entity's reflected components, in id order (each entity's in the
  // types' order), with their fields; then the scene's data, each with no
  // entity.
  static void
  forEachObject(Scene& scene,
                const std::function<void(const Entity& entity,
                                         const reflect::TypeInfo& type,
                                         const nlohmann::json& fields)>& visit);
  // Writes a line of the trace, after `prefix`: to its file, or the log.
  void write(Scene& scene, const char* prefix);

  // The game times dumps are due at, soonest first.
  std::vector<double> m_dumpAt;
  std::filesystem::path m_dumpDir;
  // Game seconds between lines; 0: none.
  double m_every = 0.0;
  std::ofstream m_file;
  // The game time the next line is due at.
  double m_next = 0.0;
  // The next dump's place in m_dumpAt.
  std::size_t m_nextDump = 0;
  // Whether its lines go to the log (it has no file).
  bool m_toLog = false;
};

} // namespace sfs
