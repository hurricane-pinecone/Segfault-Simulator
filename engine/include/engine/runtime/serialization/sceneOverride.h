#pragma once

#include <nlohmann/json.hpp>

#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

class Entity;
class Scene;
class SceneSerializer;

namespace reflect
{
struct TypeInfo;
}

/**
 * A value set in a scene after its file loads and before its scripts start:
 * what a test run's `--set` and `--overrides` give (docs/runtime/headless), so
 * one scene file serves many runs. Read and written through the serializer's
 * own field reading, as the scene file's values are.
 *
 * Its target is one of:
 *
 *   "<entity path>:<Component>[.field...]"   a component's field
 *   "<entity path>:<Script>[.field...]"      a game object script's field
 *                                            (the entity's ScriptComponent)
 *   "scene:<SceneData>[.field...]"           the scene's data
 *
 * An entity path is a name, or names joined by "/" from a root down
 * (Scene::findEntity()). A field path goes into nested structs by name and
 * into lists by index ("Door:Lock.codes.2"). With no field, the value is an
 * object of fields.
 */
struct SceneOverride
{
  /**
   * Sets the value in a scene: a JSON object merges into what's there (RFC
   * 7386: its keys are set, a null takes one away, nested objects merge),
   * anything else replaces it. Scene data the scene doesn't have yet is
   * added first.
   * @param scene the scene, loaded and its scripts not started
   * @param serializer reads and writes its fields (the scene's own)
   * @return false (logged) if the target isn't there, or the value can't be
   *         set there
   */
  bool apply(Scene& scene, const SceneSerializer& serializer) const;

  /**
   * Applies overrides in order (apply()), all of them even after one fails.
   * @param overrides the overrides
   * @param scene the scene, loaded and its scripts not started
   * @param serializer reads and writes its fields
   * @return false (logged) if any couldn't be set
   */
  static bool applyAll(std::span<const SceneOverride> overrides,
                       Scene& scene,
                       const SceneSerializer& serializer);

  /**
   * Reads one from its text form, "TARGET=JSON": `Gate:Door.locked=true`,
   * `scene:Weather={"rain":0.5}`. A string value is quoted, as in JSON.
   * @param text the text
   * @return it, or what's wrong with the text
   */
  static std::expected<SceneOverride, std::string> parse(std::string_view text);

  /** Where it's set (see above). */
  std::string target;
  /** What's set there. */
  nlohmann::json value;

private:
  // A target, split up.
  struct Where
  {
    // The entity path, or "scene".
    std::string holder;
    // The component, script or scene data type.
    std::string type;
    // Fields, then nested fields or list indices, from the type down.
    std::vector<std::string> path;
  };

  // Sets the value in a reflected object (a component, scene data) through
  // the serializer.
  bool applyToObject(const reflect::TypeInfo& type,
                     void* object,
                     const Where& where,
                     const SceneSerializer& serializer) const;
  // A script's fields, as its ScriptComponent keeps them until it starts.
  bool applyToScript(const Entity& entity,
                     const reflect::TypeInfo* type,
                     const Where& where) const;
  // Puts the value at a path in `root`; making the objects the path goes
  // through when `make`; false (logged) where the path names nothing.
  bool
  put(nlohmann::json& root, std::span<const std::string> path, bool make) const;
  // Splits a target; what's wrong with it if it isn't one.
  static std::expected<Where, std::string> split(std::string_view target);
};

} // namespace sfs
