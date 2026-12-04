#include "engine/runtime/serialization/sceneSerializer.h"

#include "engine/core/assets/assetId.h"
#include "engine/core/assets/prefabRef.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/components/sceneIdComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/entityView.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/logger/logger.h"
#include "engine/core/reflection/enumSet.h"
#include "engine/core/reflection/reflection.h"
#include "engine/core/rendering/ambientOcclusion.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/colorGrading.h"
#include "engine/core/rendering/contactShadows.h"
#include "engine/core/rendering/fog.h"
#include "engine/core/rendering/lighting.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/rain.h"
#include "engine/core/rendering/sky.h"
#include "engine/core/rendering/sunShadow.h"
#include "engine/core/sceneData/ambientLighting.h"
#include "engine/core/sceneData/celestialBodies.h"
#include "engine/core/sceneData/clouds.h"
#include "engine/core/sceneData/directionalLighting.h"
#include "engine/core/sceneData/rain.h"
#include "engine/core/sceneData/shaderGlobals.h"
#include "engine/core/sceneData/wind.h"
#include "engine/core/util/atomicFile.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/rendering/space2D.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/scripting/sceneScripts.h"
#include "engine/runtime/serialization/legacyComponentNames.h"
#include "engine/runtime/serialization/prefabComponents.h"
#include "engine/runtime/serialization/unresolvedComponents.h"
#include "entityRefPaths.h"

#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <ios>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

using nlohmann::json;

namespace sfs
{

namespace
{

// The key an entity's children are nested under, beside its components.
constexpr const char* CHILDREN_KEY = "children";
constexpr const char* SCENE_DATA_KEY = "sceneData";

// A float as the double with the same shortest decimal spelling, so 0.45f is
// saved as 0.45 rather than its widened value 0.44999998807907104.
double cleanFloat(float value)
{
  char buffer[32];
  const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
  return std::strtod(std::string(buffer, result.ptr).c_str(), nullptr);
}

// --- glm <-> JSON arrays -----------------------------------------------------

template <int N>
json vecToJson(const float* values)
{
  json array = json::array();

  for (int i = 0; i < N; ++i)
    array.push_back(cleanFloat(values[i]));

  return array;
}

template <int N>
bool vecFromJson(const json& value, float* out)
{
  if (!value.is_array() || value.size() != N)
    return false;

  for (int i = 0; i < N; ++i)
  {
    if (!value[i].is_number())
      return false;

    out[i] = value[i].get<float>();
  }

  return true;
}

json toJson(const glm::vec2& v) { return vecToJson<2>(&v.x); }
json toJson(const glm::vec3& v) { return vecToJson<3>(&v.x); }

glm::vec2 vec2Or(const json& object, const char* key, glm::vec2 fallback)
{
  if (object.contains(key))
    vecFromJson<2>(object[key], &fallback.x);

  return fallback;
}

glm::vec3 vec3Or(const json& object, const char* key, glm::vec3 fallback)
{
  if (object.contains(key))
    vecFromJson<3>(object[key], &fallback.x);

  return fallback;
}

template <typename T>
T valueOr(const json& object, const char* key, T fallback)
{
  if (object.contains(key) && !object[key].is_null())
  {
    try
    {
      return object[key].get<T>();
    }
    catch (const json::exception&)
    {
    }
  }

  return fallback;
}

// --- reflected fields
// ----------------------------------------------------------

json fieldToJson(const reflect::FieldInfo& field,
                 void* object,
                 const MeshLibrary* meshes,
                 std::string_view owner);

bool fieldFromJson(const reflect::FieldInfo& field,
                   void* object,
                   const json& value,
                   MeshLibrary* meshes,
                   std::string_view owner);

// Logs a problem once per key (a type, field and value), however often the
// file holding it loads: a prefab spawned a hundred times says it once.
void logOnce(const std::string& key, const std::string& message)
{
  static std::mutex mutex;
  static std::set<std::string, std::less<>> logged;
  const std::lock_guard lock(mutex);

  if (logged.insert(key).second)
    LOG_WARN(message);
}

// Logs that a saved field's value isn't the field's kind, which keeps its
// default.
void logWrongType(std::string_view owner, std::string_view field)
{
  LOG_ERROR("Loading " + std::string(owner) + "." + std::string(field) +
            ": the saved value has the wrong type; kept the default");
}

// The asset a saved reference names: "asset:<id>", or "" for none. Anything
// else is logged once per type, field and text, and loads as none.
AssetId assetOf(const json& value,
                std::string_view owner,
                const reflect::FieldInfo& field)
{
  const std::string& text = value.get_ref<const std::string&>();

  if (text.empty())
    return {};

  if (const std::optional<AssetId> asset = AssetId::parseReference(text))
    return *asset;

  const std::string where = std::string(owner) + "." + field.name;
  logOnce("asset-ref:" + where + ":" + text,
          "Loading " + where + ": '" + text +
              "' isn't an asset reference (asset:<id>); it's left unset");
  return {};
}

// A value struct's fields, as an object (as a component's are saved).
json structToJson(const reflect::TypeInfo& type,
                  void* object,
                  const MeshLibrary* meshes)
{
  json fields = json::object();

  for (const reflect::FieldInfo& field : type.fields)
    fields[field.name] = fieldToJson(field, object, meshes, type.name);

  return fields;
}

// An enum's value, by its name; a value with none (a cast or a combination
// set in code) by its number, with one warning per type and field.
json enumToJson(const reflect::FieldInfo& field,
                void* object,
                std::string_view owner)
{
  const reflect::EnumInfo& info = *field.enumType;
  const int64_t value = info.read(field.address(object));

  if (const reflect::EnumValue* named = info.byValue(value))
    return named->name;

  const std::string where = std::string(owner) + "." + field.name;
  logOnce("enum-number:" + where,
          "Saving " + where + ": " + std::to_string(value) + " is none of " +
              info.name + "'s values, so it's saved as a number");
  return value;
}

// A set of an enum's values, as their names in declaration order; a held
// value with no name, by its number.
json enumSetToJson(const reflect::FieldInfo& field, void* object)
{
  const reflect::EnumInfo& info = *field.enumType;
  uint64_t left = field.in<EnumSetBase>(object).bits;
  json names = json::array();

  for (const reflect::EnumValue& value : info.values)
  {
    if (value.value < 0 || value.value > 63)
      continue;

    const uint64_t bit = uint64_t{1} << value.value;

    // An alias's bit is its first name's, already written.
    if ((left & bit) == 0)
      continue;

    names.push_back(value.name);
    left &= ~bit;
  }

  for (int64_t index = 0; left != 0; ++index, left >>= 1)
    if ((left & 1) != 0)
      names.push_back(index);

  return names;
}

json fieldToJson(const reflect::FieldInfo& field,
                 void* object,
                 const MeshLibrary* meshes,
                 std::string_view owner)
{
  using Kind = reflect::FieldKind;

  switch (field.kind)
  {
  case Kind::Bool:
    return field.in<bool>(object);
  case Kind::Int:
    return field.in<int32_t>(object);
  case Kind::UInt:
    return field.in<uint32_t>(object);
  case Kind::Float:
    return cleanFloat(field.in<float>(object));
  case Kind::String:
    return field.in<std::string>(object);
  case Kind::Vec2:
    return vecToJson<2>(&field.in<glm::vec2>(object).x);
  case Kind::Vec3:
    return vecToJson<3>(&field.in<glm::vec3>(object).x);
  case Kind::Vec4:
    return vecToJson<4>(&field.in<glm::vec4>(object).x);
  case Kind::Quat:
  {
    // [w, x, y, z]: the order glm's quat constructor takes.
    const glm::quat& q = field.in<glm::quat>(object);
    return json::array(
        {cleanFloat(q.w), cleanFloat(q.x), cleanFloat(q.y), cleanFloat(q.z)});
  }
  case Kind::Json:
    return field.in<json>(object);
  case Kind::AssetRef:
    return field.in<AssetRefBase>(object).asset().reference();
  case Kind::AssetRefList:
  {
    json assets = json::array();

    for (const AssetRefBase& asset : field.in<AssetRefListBase>(object).assets)
      assets.push_back(asset.asset().reference());

    return assets;
  }
  case Kind::Prefab:
    return field.in<PrefabRef>(object).asset().reference();
  case Kind::Mesh:
  {
    const MeshHandle mesh = field.in<MeshHandle>(object);
    const std::string_view name =
        meshes ? meshes->nameOf(mesh) : std::string_view();

    if (mesh.valid() && name.empty())
      LOG_ERROR("Saving field '" + field.name +
                "': the mesh has no name, so it can't be saved");

    return std::string(name);
  }
  case Kind::Enum:
    return enumToJson(field, object, owner);
  case Kind::EnumSet:
    return enumSetToJson(field, object);
  case Kind::Struct:
    return structToJson(*field.structType, field.address(object), meshes);
  case Kind::List:
  {
    void* list = field.address(object);
    const std::size_t count = field.list->size(list);
    json items = json::array();

    for (std::size_t i = 0; i < count; ++i)
      items.push_back(fieldToJson(
          *field.element, field.list->item(list, i), meshes, owner));

    return items;
  }
  case Kind::Entity:
  case Kind::EntityList:
    break; // saved in context, by SceneSerializer::saveRef
  }

  return nullptr;
}

// Loads a value struct's fields from an object: a missing key keeps its
// field's default, an unknown one is ignored, and one of the wrong type is
// logged and keeps the default, as for a component.
void structFromJson(const reflect::TypeInfo& type,
                    void* object,
                    const json& fields,
                    MeshLibrary* meshes)
{
  for (const reflect::FieldInfo& field : type.fields)
  {
    const auto it = fields.find(field.name);

    if (it != fields.end() &&
        !fieldFromJson(field, object, *it, meshes, type.name))
      logWrongType(type.name, field.name);
  }
}

// The enum value a saved name stands for, logging an unknown name once per
// type, field and name; null for one it doesn't know.
const reflect::EnumValue* namedValue(const reflect::FieldInfo& field,
                                     std::string_view name,
                                     std::string_view owner)
{
  if (const reflect::EnumValue* value = field.enumType->byName(name))
    return value;

  const std::string where = std::string(owner) + "." + field.name;
  logOnce("enum-name:" + where + ":" + std::string(name),
          "Loading " + where + ": " + field.enumType->name +
              " has no value named '" + std::string(name) +
              "'; it's left out (a set) or kept at its default");
  return nullptr;
}

// Reads a std::array's items in place, from a JSON array (checked by the
// caller). An item the file doesn't have, or has with the wrong type, keeps
// its value: the field's default, as the object was made. Items past the
// array's length are ignored. A length that isn't the array's is logged once
// per field.
bool arrayFromJson(const reflect::FieldInfo& field,
                   void* list,
                   const json& value,
                   MeshLibrary* meshes,
                   std::string_view owner)
{
  const reflect::ListOps& ops = *field.list;
  const std::size_t count = std::min(ops.fixedSize, value.size());

  if (value.size() != ops.fixedSize)
  {
    const std::string where = std::string(owner) + "." + field.name;
    logOnce(
        "array-length:" + where,
        "Loading " + where + ": saved with a length of " +
            std::to_string(value.size()) + ", not " +
            std::to_string(ops.fixedSize) +
            (value.size() < ops.fixedSize ? "; the rest keep their defaults"
                                          : "; the extra ones are ignored"));
  }

  for (std::size_t i = 0; i < count; ++i)
  {
    if (fieldFromJson(
            *field.element, ops.item(list, i), value[i], meshes, owner))
      continue;

    const std::string where = std::string(owner) + "." + field.name;
    logOnce("list-item:" + where,
            "Loading " + where + "[" + std::to_string(i) +
                "]: the saved item has the wrong type; it keeps its default");
  }

  return true;
}

// Assign `value` to the field; false if it has the wrong shape. `owner`
// names the type holding the field, for what's logged.
bool fieldFromJson(const reflect::FieldInfo& field,
                   void* object,
                   const json& value,
                   MeshLibrary* meshes,
                   std::string_view owner)
{
  using Kind = reflect::FieldKind;

  switch (field.kind)
  {
  case Kind::Bool:
    if (!value.is_boolean())
      return false;

    field.in<bool>(object) = value.get<bool>();
    return true;
  case Kind::Int:
    if (!value.is_number_integer())
      return false;

    field.in<int32_t>(object) = value.get<int32_t>();
    return true;
  case Kind::UInt:
    if (!value.is_number_unsigned())
      return false;

    field.in<uint32_t>(object) = value.get<uint32_t>();
    return true;
  case Kind::Float:
    if (!value.is_number())
      return false;

    field.in<float>(object) = value.get<float>();
    return true;
  case Kind::String:
    if (!value.is_string())
      return false;

    field.in<std::string>(object) = value.get<std::string>();
    return true;
  case Kind::Vec2:
    return vecFromJson<2>(value, &field.in<glm::vec2>(object).x);
  case Kind::Vec3:
    return vecFromJson<3>(value, &field.in<glm::vec3>(object).x);
  case Kind::Vec4:
    return vecFromJson<4>(value, &field.in<glm::vec4>(object).x);
  case Kind::Quat:
  {
    float wxyz[4];

    if (!vecFromJson<4>(value, wxyz))
      return false;

    field.in<glm::quat>(object) = glm::quat(wxyz[0], wxyz[1], wxyz[2], wxyz[3]);
    return true;
  }
  case Kind::Json:
    field.in<json>(object) = value;
    return true;
  case Kind::AssetRef:
  {
    if (!value.is_string())
      return false;

    field.in<AssetRefBase>(object).setAsset(assetOf(value, owner, field));
    return true;
  }
  case Kind::AssetRefList:
  {
    if (!value.is_array())
      return false;

    for (const json& item : value)
      if (!item.is_string())
        return false;

    std::vector<AssetRefBase> assets;
    assets.reserve(value.size());

    for (const json& item : value)
      assets.emplace_back(assetOf(item, owner, field));

    field.in<AssetRefListBase>(object).assets = std::move(assets);
    return true;
  }
  case Kind::Prefab:
    if (!value.is_string())
      return false;

    field.in<PrefabRef>(object).setAsset(assetOf(value, owner, field));
    return true;
  case Kind::Mesh:
  {
    if (!value.is_string())
      return false;

    const std::string name = value.get<std::string>();
    MeshHandle mesh;

    if (!name.empty())
    {
      mesh = meshes ? meshes->resolve(name) : MeshHandle{};

      if (!mesh.valid() && meshes)
      {
        // Keep the name (a stand-in) so saving doesn't lose it; the mesh is
        // usually one a game module provides, before the module is built
        // (then it's expected, and not an error).
        if (!meshes->missingExpected())
          LOG_ERROR("Loading field '" + field.name + "': no mesh named '" +
                    name + "'");

        mesh = meshes->missing(name);
      }
    }

    field.in<MeshHandle>(object) = mesh;
    return true;
  }
  case Kind::Enum:
  {
    void* at = field.address(object);

    if (value.is_number_integer())
    {
      // A number its type can't hold isn't written (EnumInfo::write), so the
      // field keeps its default.
      const int64_t number = value.get<int64_t>();
      field.enumType->write(at, number);

      if (field.enumType->read(at) != number)
      {
        const std::string where = std::string(owner) + "." + field.name;
        logOnce("enum-range:" + where + ":" + std::to_string(number),
                "Loading " + where + ": " + std::to_string(number) +
                    " doesn't fit in " + field.enumType->name +
                    ", so it keeps its default");
      }

      return true;
    }

    if (!value.is_string())
      return false;

    // An unknown name keeps the default: the file isn't wrong, only older or
    // newer than the enum.
    if (const reflect::EnumValue* named =
            namedValue(field, value.get<std::string>(), owner))
      field.enumType->write(at, named->value);

    return true;
  }
  case Kind::EnumSet:
  {
    if (!value.is_array())
      return false;

    uint64_t bits = 0;

    for (const json& item : value)
    {
      int64_t index = -1;

      if (item.is_number_integer())
        index = item.get<int64_t>();
      else if (!item.is_string())
        return false;
      else if (const reflect::EnumValue* named =
                   namedValue(field, item.get<std::string>(), owner))
        index = named->value;

      if (index >= 0 && index <= 63)
        bits |= uint64_t{1} << index;
    }

    field.in<EnumSetBase>(object).bits = bits;
    return true;
  }
  case Kind::Struct:
    if (!value.is_object())
      return false;

    structFromJson(*field.structType, field.address(object), value, meshes);
    return true;
  case Kind::List:
  {
    if (!value.is_array())
      return false;

    void* list = field.address(object);
    const reflect::ListOps& ops = *field.list;

    if (ops.fixedSize != 0)
      return arrayFromJson(field, list, value, meshes, owner);

    // Made afresh: every item default-made, then read.
    ops.resize(list, 0);
    ops.resize(list, value.size());

    for (std::size_t i = 0; i < value.size(); ++i)
    {
      if (fieldFromJson(
              *field.element, ops.item(list, i), value[i], meshes, owner))
        continue;

      // A prefab spawned many times would say it each time: once is enough.
      const std::string where = std::string(owner) + "." + field.name;
      logOnce("list-item:" + where,
              "Loading " + where + "[" + std::to_string(i) +
                  "]: the saved item has the wrong type; made a default one");
      ops.erase(list, i);
      ops.insert(list, i);
    }

    return true;
  }
  case Kind::Entity:
  case Kind::EntityList:
    break; // resolved once loaded, by SceneSerializer::loadFields
  }

  return false;
}

// --- render settings
// -----------------------------------------------------------

// The scene's style: "3d", or a 2D game's plane ("flat" / "isometric") and
// how it maps to the screen.
json styleToJson(const std::optional<Space2D>& space)
{
  if (!space)
    return {{"kind", "3d"}};

  return {{"kind",
           space->projection == Space2D::Projection::Isometric ? "isometric"
                                                               : "flat"},
          {"pixelsPerUnit", cleanFloat(space->pixelsPerUnit)},
          {"tilePixels", toJson(space->tilePixels)},
          {"heightPixels", cleanFloat(space->heightPixels)},
          {"yDown", space->yDown},
          {"ySort", space->ySort}};
}

void styleFromJson(const json& in, RenderSystem& render)
{
  const std::string kind = valueOr<std::string>(in, "kind", "3d");

  if (kind != "flat" && kind != "isometric")
  {
    render.clearSpace2D();
    return;
  }

  Space2D space = render.space2D().value_or(Space2D{});
  space.projection = kind == "isometric" ? Space2D::Projection::Isometric
                                         : Space2D::Projection::Flat;
  space.pixelsPerUnit = valueOr(in, "pixelsPerUnit", space.pixelsPerUnit);
  space.tilePixels = vec2Or(in, "tilePixels", space.tilePixels);
  space.heightPixels = valueOr(in, "heightPixels", space.heightPixels);
  space.yDown = valueOr(in, "yDown", space.yDown);
  space.ySort = valueOr(in, "ySort", space.ySort);
  render.setSpace2D(space);
}

// A scene's grading, its floats cleaned like the rest of the file.
json gradingToJson(const ColorGrading& grading)
{
  json out = grading.toJson();

  for (auto& [key, value] : out.items())
    if (value.is_number_float())
      value = cleanFloat(value.get<float>());
    else if (value.is_array())
      for (json& item : value)
        item = cleanFloat(item.get<float>());

  return out;
}

json renderToJson(const RenderSystem& render)
{
  const ShadowSettings& shadows = render.shadowSettings();
  const Camera& camera = render.camera();

  json out = {
      {"style", styleToJson(render.space2D())},
      {"shadows",
       {{"enabled", shadows.enabled},
        {"distance", cleanFloat(shadows.distance)},
        {"depthBias", cleanFloat(shadows.depthBias)},
        {"softness", cleanFloat(shadows.softness)},
        {"pointLights", shadows.pointLights},
        {"pointResolution", shadows.pointResolution}}},
      {"haze",
       {{"strength", cleanFloat(render.hazeSettings().strength)},
        {"distance", cleanFloat(render.hazeSettings().distance)}}},
      {"grading", gradingToJson(render.colorGrading())},
      // The visual style ("asset:<id>"; "" none): while it's set, its look
      // stands in for the scene's own (see VisualStyle).
      {"visualStyle", render.visualStyleName()},
      {"camera",
       {{"target", toJson(camera.target)},
        {"yaw", cleanFloat(camera.yaw)},
        {"pitch", cleanFloat(camera.pitch)},
        {"distance", cleanFloat(camera.distance)},
        {"orthographic", camera.projection == Camera::Projection::Orthographic},
        {"fieldOfView", cleanFloat(camera.fieldOfView)},
        {"orthoHeight", cleanFloat(camera.orthoHeight)}}},
  };
  // Newer settings only when they're not their defaults, so a scene that
  // doesn't use them saves exactly as before they existed.
  const ShadowSettings defaults;
  json& savedShadows = out["shadows"];

  if (shadows.cascades != defaults.cascades)
    savedShadows["cascades"] = shadows.cascades;

  if (shadows.cascadeDistance != defaults.cascadeDistance)
    savedShadows["cascadeDistance"] = cleanFloat(shadows.cascadeDistance);

  if (shadows.cascadeSplit != defaults.cascadeSplit)
    savedShadows["cascadeSplit"] = cleanFloat(shadows.cascadeSplit);

  if (render.skySettings() != SkySettings{})
  {
    json sky = render.skySettings().toJson();

    for (auto& [key, value] : sky.items())
      if (value.is_number_float())
        value = cleanFloat(value.get<float>());

    out["sky"] = std::move(sky);
  }

  // Each written whole once any of it isn't its default.
  const auto cleaned = [](json settings)
  {
    for (auto& [key, value] : settings.items())
      if (value.is_number_float())
        value = cleanFloat(value.get<float>());

    return settings;
  };

  if (render.ambientOcclusionSettings() != AmbientOcclusionSettings{})
    out["ambientOcclusion"] =
        cleaned(render.ambientOcclusionSettings().toJson());

  if (render.contactShadowSettings() != ContactShadowSettings{})
    out["contactShadows"] = cleaned(render.contactShadowSettings().toJson());

  if (render.fogSettings() != FogSettings{})
    out["fog"] = cleaned(render.fogSettings().toJson());

  if (render.rainSettings() != RainSettings{})
    out["rain"] = cleaned(render.rainSettings().toJson());

  if (render.temporalAntiAliasing())
    out["temporalAntiAliasing"] = true;

  // Debug settings (they do nothing in a release export; see
  // debugFeatures.h), only when one is on.
  if (render.drawColliders())
    out["debug"] = {{"drawColliders", true}};

  return out;
}

// Missing keys keep their current values, so older files load (as 3D: the
// only style there was).
void renderFromJson(const json& value, RenderSystem& render)
{
  if (const json& in = value.value("style", json::object()); in.is_object())
    styleFromJson(in, render);

  if (const json& in = value.value("shadows", json::object()); in.is_object())
  {
    ShadowSettings shadows = render.shadowSettings();
    shadows.enabled = valueOr(in, "enabled", shadows.enabled);
    shadows.distance = valueOr(in, "distance", shadows.distance);
    shadows.depthBias = valueOr(in, "depthBias", shadows.depthBias);
    shadows.softness = valueOr(in, "softness", shadows.softness);
    shadows.pointLights = valueOr(in, "pointLights", shadows.pointLights);
    shadows.pointResolution =
        valueOr(in, "pointResolution", shadows.pointResolution);
    shadows.cascades = std::clamp(
        valueOr(in, "cascades", shadows.cascades), 1u, kMaxShadowCascades);
    shadows.cascadeDistance =
        valueOr(in, "cascadeDistance", shadows.cascadeDistance);
    shadows.cascadeSplit = valueOr(in, "cascadeSplit", shadows.cascadeSplit);
    render.setShadowSettings(shadows);
  }

  // Older files have none: a flat sky.
  if (const json& in = value.value("sky", json::object()); in.is_object())
    render.setSkySettings(SkySettings::fromJson(in, render.skySettings()));

  // Older files have none: no ambient occlusion, contact shadows or fog.
  if (const json& in = value.value("ambientOcclusion", json::object());
      in.is_object())
    render.setAmbientOcclusionSettings(AmbientOcclusionSettings::fromJson(
        in, render.ambientOcclusionSettings()));

  if (const json& in = value.value("contactShadows", json::object());
      in.is_object())
    render.setContactShadowSettings(
        ContactShadowSettings::fromJson(in, render.contactShadowSettings()));

  if (const json& in = value.value("fog", json::object()); in.is_object())
    render.setFogSettings(FogSettings::fromJson(in, render.fogSettings()));

  if (const json& in = value.value("rain", json::object()); in.is_object())
    render.setRainSettings(RainSettings::fromJson(in, render.rainSettings()));

  render.setTemporalAntiAliasing(
      value.value("temporalAntiAliasing", render.temporalAntiAliasing()));
  // Saved only when on: none is off (older files, and undoing a tick).
  const json& debug = value.value("debug", json::object());
  render.setDrawColliders(debug.is_object() &&
                          valueOr(debug, "drawColliders", false));

  if (const json& in = value.value("haze", json::object()); in.is_object())
  {
    HazeSettings haze = render.hazeSettings();
    haze.strength = valueOr(in, "strength", haze.strength);
    haze.distance = valueOr(in, "distance", haze.distance);
    render.setHazeSettings(haze);
  }

  // Older files have neither: no grading (tone mapping None), no style.
  if (const json& in = value.value("grading", json::object()); in.is_object())
    render.setColorGrading(ColorGrading::fromJson(in, render.colorGrading()));

  if (const auto style = value.find("visualStyle");
      style != value.end() && style->is_string())
    render.setVisualStyle(style->get<std::string>());

  if (const json& in = value.value("camera", json::object()); in.is_object())
  {
    Camera& camera = render.camera();
    camera.target = vec3Or(in, "target", camera.target);
    camera.yaw = valueOr(in, "yaw", camera.yaw);
    camera.pitch = valueOr(in, "pitch", camera.pitch);
    camera.distance = valueOr(in, "distance", camera.distance);
    camera.projection = valueOr(in, "orthographic", false)
                            ? Camera::Projection::Orthographic
                            : Camera::Projection::Perspective;
    camera.fieldOfView = valueOr(in, "fieldOfView", camera.fieldOfView);
    camera.orthoHeight = valueOr(in, "orthoHeight", camera.orthoHeight);
  }
}

// A scene file from before its light, clouds, rain, wind and global shader
// parameters were scene data kept them in its render settings: "lighting",
// "wind" and "weather". They become its DirectionalLighting,
// AmbientLighting, CelestialBodies, Clouds, Rain, Wind and ShaderGlobals,
// each only if the scene hasn't got one (logged once).
void convertRenderSceneData(const json& value, Scene& scene)
{
  // Each block on its own: one that isn't an object is logged and skipped.
  const auto block = [&value](const char* key)
  {
    const auto it = value.find(key);

    if (it == value.end())
      return json::object();

    if (!it->is_object())
    {
      LOG_WARN(std::string("Loading a scene: its render \"") + key +
               "\" isn't an object; skipped");
      return json::object();
    }

    return *it;
  };
  const json lighting = block("lighting");
  const json wind = block("wind");
  const json weather = block("weather");
  bool converted = false;

  // The sun as the directional light; the ambient level and the sky colour as
  // the ambient light; a moon above the horizon as a physical sky's, with
  // the sun (a flat sky's moonlight is the game's to put in the directional
  // light now: its colour and strength aren't kept).
  if (!lighting.empty() && !scene.sceneData<const DirectionalLighting>())
  {
    DirectionalLighting& light = scene.addSceneData<DirectionalLighting>();
    light.direction = vec3Or(lighting, "sunDirection", light.direction);
    light.color = vec3Or(lighting, "sunColor", light.color);
    light.intensity = valueOr(lighting, "sunStrength", light.intensity);
    converted = true;
  }

  if (!lighting.empty() && !scene.sceneData<const AmbientLighting>())
  {
    AmbientLighting& ambient = scene.addSceneData<AmbientLighting>();
    ambient.intensity = valueOr(lighting, "ambient", ambient.intensity);
    ambient.skyColor = vec3Or(lighting, "skyColor", ambient.skyColor);
    converted = true;
  }

  if (const glm::vec3 moon =
          vec3Or(lighting, "moonDirection", glm::vec3(0.0f, 0.0f, -1.0f));
      moon.z > 0.0f && !scene.sceneData<const CelestialBodies>())
  {
    CelestialBodies& bodies = scene.addSceneData<CelestialBodies>();
    bodies.sunDirection = vec3Or(lighting, "sunDirection", bodies.sunDirection);
    bodies.moonDirection = moon;
    bodies.moonPhase = valueOr(lighting, "moonPhase", bodies.moonPhase);
    converted = true;
  }

  if ((lighting.contains("cloudCover") || weather.contains("cloudDarkness")) &&
      !scene.sceneData<const Clouds>())
  {
    Clouds& clouds = scene.addSceneData<Clouds>();
    clouds.cover = valueOr(lighting, "cloudCover", clouds.cover);
    clouds.darkness = valueOr(weather, "cloudDarkness", clouds.darkness);
    converted = true;
  }

  if (weather.contains("rain") && !scene.sceneData<const Rain>())
  {
    scene.addSceneData<Rain>().intensity = valueOr(weather, "rain", 0.0f);
    converted = true;
  }

  if ((!wind.empty() || weather.contains("wind")) &&
      !scene.sceneData<const Wind>())
  {
    Wind& sceneWind = scene.addSceneData<Wind>();
    sceneWind.direction = valueOr(wind, "direction", sceneWind.direction);
    sceneWind.gustiness = valueOr(wind, "gustiness", sceneWind.gustiness);

    // How hard things swayed is what shows: the speed that sways them as
    // hard (windSway()'s curve backwards). Without it, the speed the
    // weather's wind carried the clouds and rain at.
    if (const auto strength = wind.find("strength");
        strength != wind.end() && strength->is_number())
      sceneWind.speed =
          std::max(strength->get<float>(), 0.0f) / kSwayAtBreeze * kBreezeSpeed;
    else if (glm::vec2 velocity(0.0f);
             vecFromJson<2>(weather.value("wind", json()), &velocity.x))
      sceneWind.speed = glm::length(velocity);

    converted = true;
  }

  if ((weather.contains("wetness") || weather.contains("puddles")) &&
      !scene.sceneData<const ShaderGlobals>())
  {
    ShaderGlobals& globals = scene.addSceneData<ShaderGlobals>();
    setShaderGlobal(globals, "wetness", valueOr(weather, "wetness", 0.0f));
    setShaderGlobal(globals, "puddles", valueOr(weather, "puddles", 0.0f));
    converted = true;
  }

  if (converted)
    LOG_INFO("Scene's render \"lighting\", \"wind\" and \"weather\" are "
             "scene data now (DirectionalLighting, AmbientLighting, "
             "CelestialBodies, Clouds, Rain, Wind, ShaderGlobals): converted; "
             "save the scene to keep them so");
}

// Indented JSON with short scalar arrays (vectors, colours) kept on one line,
// so scene files stay compact and diff cleanly under version control.
void writePretty(std::string& out, const json& value, int depth)
{
  const auto indent = [&](int level)
  { out.append(static_cast<std::size_t>(level) * 2, ' '); };

  if (value.is_object() && !value.empty())
  {
    out += "{\n";
    std::size_t i = 0;

    for (const auto& [key, member] : value.items())
    {
      indent(depth + 1);
      out += json(key).dump() + ": ";
      writePretty(out, member, depth + 1);
      out += ++i < value.size() ? ",\n" : "\n";
    }

    indent(depth);
    out += '}';
    return;
  }

  if (value.is_array() && !value.empty())
  {
    const bool scalars =
        std::all_of(value.begin(),
                    value.end(),
                    [](const json& v) { return v.is_primitive(); });

    if (scalars)
    {
      out += '[';

      for (std::size_t i = 0; i < value.size(); ++i)
        out += (i > 0 ? ", " : "") + value[i].dump();

      out += ']';
      return;
    }

    out += "[\n";

    for (std::size_t i = 0; i < value.size(); ++i)
    {
      indent(depth + 1);
      writePretty(out, value[i], depth + 1);
      out += i + 1 < value.size() ? ",\n" : "\n";
    }

    indent(depth);
    out += ']';
    return;
  }

  out += value.dump();
}

} // namespace

SceneSerializer::SceneSerializer(const reflect::TypeRegistry& types,
                                 MeshLibrary* meshes)
    : m_types(types), m_meshes(meshes)
{
}

std::string SceneSerializer::jsonText(const json& value, int depth)
{
  std::string text;
  writePretty(text, value, depth);
  return text;
}

bool SceneSerializer::load(const json& in,
                           Scene& scene,
                           SceneScripts* scripts) const
{
  if (!in.is_object() || !in.contains("entities") || !in["entities"].is_array())
  {
    LOG_ERROR("Scene data has no entity list");
    return false;
  }

  if (valueOr(in, "formatVersion", 0) > kSceneFormatVersion)
  {
    LOG_ERROR("Scene was saved by a newer engine (format " +
              std::to_string(valueOr(in, "formatVersion", 0)) + ")");
    return false;
  }

  std::set<std::string> unresolvedTypes;
  LoadOp op;
  op.unresolvedTypes = &unresolvedTypes;

  for (const json& entry : in["entities"])
    if (entry.is_object())
      loadEntity(entry, scene, {}, op);

  resolveRefs(op.refs, scene, nullptr, nullptr, nullptr);

  if (const auto data = in.find(SCENE_DATA_KEY); data != in.end())
    loadSceneData(*data, scene);

  if (!unresolvedTypes.empty())
  {
    std::string names;

    for (const std::string& name : unresolvedTypes)
      names += (names.empty() ? "" : ", ") + name;

    LOG_INFO("Scene uses components that aren't loaded (" + names +
             "); their data is kept and loads once they're built");
  }

  if (in.contains("render"))
  {
    if (RenderSystem* render = scene.tryGetSystem<RenderSystem>())
      renderFromJson(in["render"], *render);

    if (in["render"].is_object())
      convertRenderSceneData(in["render"], scene);
  }

  if (scripts)
  {
    const auto names = [&in](const char* key, std::vector<std::string>& out)
    {
      out.clear();

      for (const json& name : in.value(key, json::array()))
        if (name.is_string())
          out.push_back(name.get<std::string>());
    };
    names("systems", scripts->systems);
    names("services", scripts->services);
  }

  return true;
}

void SceneSerializer::loadComponents(const json& entry,
                                     Entity& entity,
                                     std::set<std::string>* unresolvedTypes,
                                     std::vector<PendingRef>& pending,
                                     std::string_view source) const
{
  json unresolved = json::object();

  for (const auto& [typeName, fields] : entry.items())
  {
    if (typeName == CHILDREN_KEY || typeName.starts_with('$'))
      continue;

    const reflect::TypeInfo* type = m_types.find(typeName);

    if (!type || type->kind != reflect::TypeKind::Component)
    {
      if (type && type->kind == reflect::TypeKind::SceneData)
        LOG_ERROR("Loading an entity: " + typeName +
                  " is scene data, not a component, so it isn't added to "
                  "an entity; kept as it was saved. Move it to the scene's "
                  "\"sceneData\"");

      // Keep it rather than lose it: its module may just not be loaded.
      unresolved[typeName] = fields;

      if (unresolvedTypes)
        unresolvedTypes->insert(typeName);

      continue;
    }

    if (type->relation)
    {
      loadRelation(*type, fields, entity, unresolved, pending, source);
      continue;
    }

    type->component.add(entity);
    loadFields(
        *type, type->component.get(entity), fields, entity, &pending, source);

    // A wind zone saved before zones were local (it has no radius) blew
    // everywhere: what the scene's Wind is now.
    if (typeName == "WindZoneComponent" && fields.is_object() &&
        !fields.contains("radius"))
      LOG_WARN("Loading " + std::string(source) +
               ": a WindZoneComponent from before zones were local blew "
               "everywhere; it now blows within its radius of its entity "
               "(nowhere without a TransformComponent). Move its wind into "
               "the scene's Wind (Scene Data) and remove it");
  }

  if (!unresolved.empty())
    entity.addComponent<UnresolvedComponents>(
        UnresolvedComponents{std::move(unresolved)});
}

Entity SceneSerializer::loadEntity(const json& entry,
                                   Scene& scene,
                                   const Entity& parent,
                                   LoadOp& op) const
{
  if (entry.is_object() && entry.contains("$prefab"))
    return loadInstance(entry, scene, parent, op); // numbers its own entries

  Entity entity = scene.createEntity();

  if (op.entries)
    op.entries->push_back(entity);

  if (parent.isValid())
    hierarchy::setParent(entity, parent);

  if (!entry.is_object())
    return entity;

  loadComponents(
      entry, entity, op.unresolvedTypes, op.refs, entityRefs::SCENE_SOURCE);

  if (const std::optional<uint32_t> id = entityRefs::sceneIdOf(entry))
    entity.addComponent<SceneIdComponent>(SceneIdComponent{*id});

  if (const std::optional<uint32_t> id = entityRefs::idOf(entry))
    entity.addComponent<PrefabLinkComponent>(PrefabLinkComponent{*id});

  // After the parent's components, so children are created (and get ids)
  // after it, in saved order.
  if (const auto children = entry.find(CHILDREN_KEY);
      children != entry.end() && children->is_array())
    for (const json& child : *children)
      if (child.is_object())
        loadEntity(child, scene, entity, op);

  return entity;
}

void SceneSerializer::loadFields(const reflect::TypeInfo& type,
                                 void* object,
                                 const json& fields,
                                 const Entity& entity,
                                 std::vector<PendingRef>* pending,
                                 std::string_view source) const
{
  if (!fields.is_object())
    return;

  const auto wrongType = [&](const reflect::FieldInfo& field)
  { logWrongType(type.name, field.name); };
  // A saved reference becomes pending, resolved once its target is made.
  const auto refer =
      [&](const reflect::FieldInfo& field, uint32_t item, const json& value)
  {
    if (value.is_string())
      pending->push_back(
          {entity, &type, &field, item, value.get<std::string>(), source});
    else if (value.is_number_integer())
    {
      // An entity's id, as saved before references were paths: ids follow
      // load order, so it names nothing now (-1 was none).
      if (value.get<int64_t>() >= 0)
        LOG_WARN("Loading " + type.name + "." + field.name +
                 ": saved as an entity id, which doesn't survive a reload; "
                 "left empty, set it again");
    }
    else if (!value.is_null())
      wrongType(field);
  };

  for (const reflect::FieldInfo& field : type.fields)
  {
    const auto it = fields.find(field.name);

    if (it == fields.end())
      continue; // new field since the save: keep its default

    const json& value = *it;

    if (!reflect::isEntityField(field))
    {
      if (!fieldFromJson(field, object, value, m_meshes, type.name))
        wrongType(field);

      continue;
    }

    // Without a load to resolve them in (loadObject), they're left alone.
    if (!pending)
      continue;

    if (field.kind == reflect::FieldKind::Entity)
    {
      field.in<Entity>(object) = Entity();
      refer(field, kNoItem, value);
      continue;
    }

    if (!value.is_array())
    {
      wrongType(field);
      continue;
    }

    // Sized now and left so until its items resolve.
    auto& list = field.in<std::vector<Entity>>(object);
    list.assign(value.size(), Entity());

    for (std::size_t i = 0; i < value.size(); ++i)
      refer(field, static_cast<uint32_t>(i), value[i]);
  }
}

bool SceneSerializer::loadFile(const std::filesystem::path& path,
                               Scene& scene,
                               SceneScripts* scripts) const
{
  const std::optional<json> data = readJsonFile(path);
  return data && load(*data, scene, scripts);
}

void SceneSerializer::loadObject(const reflect::TypeInfo& type,
                                 void* object,
                                 const json& fields) const
{
  loadFields(type, object, fields, Entity(), nullptr, "");
}

void SceneSerializer::loadRelation(const reflect::TypeInfo& type,
                                   const json& component,
                                   const Entity& entity,
                                   json& unresolved,
                                   std::vector<PendingRef>& pending,
                                   std::string_view source) const
{
  // A runtime-only relationship is never saved: one in a file is from before
  // it was marked so.
  if (type.relationOps.hidden)
  {
    if (entityRefs::firstTime("hidden " + std::string(source) + " " +
                              type.name))
      LOG_WARN("Loading " + std::string(source) + ": " + type.name +
               " is a runtime-only relationship (hidden), which isn't "
               "saved; skipped");

    return;
  }

  if (!component.is_object())
  {
    if (entityRefs::firstTime("not an object " + std::string(source) + " " +
                              type.name))
      LOG_ERROR("Loading " + std::string(source) + ": the saved " + type.name +
                " relationship isn't an object; kept as it was saved");

    unresolved[type.name] = component;
    return;
  }

  const auto target = component.find(entityRefs::TARGET_KEY);

  if (target != component.end() && target->is_string())
  {
    pending.push_back({entity,
                       &type,
                       nullptr,
                       kNoItem,
                       target->get<std::string>(),
                       source,
                       component});
    return;
  }

  // One a prefab couldn't name (outside it) was saved with a null target.
  if (entityRefs::firstTime("untargeted " + std::string(source) + " " +
                            type.name))
    LOG_WARN("Loading " + std::string(source) + ": a " + type.name +
             " has no target, so it isn't added; kept as it was saved");

  unresolved[type.name] = keptRelation(
      type, component, target == component.end() ? json(nullptr) : *target);
}

void SceneSerializer::loadSceneData(const json& data, Scene& scene) const
{
  if (!data.is_object())
  {
    LOG_ERROR("Loading a scene: its \"sceneData\" isn't an object; skipped");
    return;
  }

  std::string unregistered;
  // Kept rather than lost, to be saved back as read.
  const auto keep = [&scene](const std::string& typeName, const json& fields)
  {
    UnresolvedSceneData* unresolved = scene.sceneData<UnresolvedSceneData>();

    if (!unresolved)
      unresolved = &scene.addSceneData<UnresolvedSceneData>();

    unresolved->types[typeName] = fields;
  };

  for (const auto& [typeName, fields] : data.items())
  {
    const reflect::TypeInfo* type = m_types.find(typeName);

    if (!type)
    {
      // Its module may just not be loaded.
      keep(typeName, fields);
      unregistered += (unregistered.empty() ? "" : ", ") + typeName;
      continue;
    }

    if (type->kind != reflect::TypeKind::SceneData)
    {
      LOG_ERROR("Loading a scene's scene data: " + typeName +
                " isn't scene data (marked [[sfs::scene_data]]); kept as it "
                "was saved, not added");
      keep(typeName, fields);
      continue;
    }

    if (scene.sceneDataOf(*type))
    {
      LOG_WARN("Loading a scene's scene data: the scene has a " + typeName +
               " already; kept it, skipped the file's");
      continue;
    }

    if (void* made = scene.addSceneData(*type))
      loadObject(*type, made, fields);
  }

  if (!unregistered.empty())
    LOG_INFO("Scene uses scene data that isn't loaded (" + unregistered +
             "); its data is kept and loads once it's built");
}

std::optional<json>
SceneSerializer::readJsonFile(const std::filesystem::path& path)
{
  std::ifstream in(path, std::ios::binary);

  if (!in)
  {
    LOG_ERROR("Can't open " + path.string());
    return std::nullopt;
  }

  json data = json::parse(in, nullptr, false);

  if (data.is_discarded())
  {
    LOG_ERROR("Not valid JSON: " + path.string());
    return std::nullopt;
  }

  upgradeComponentNames(data);
  return data;
}

json SceneSerializer::save(Scene& scene,
                           const SceneScripts& scripts,
                           bool prefabContent) const
{
  // Every scene id a reference needs is given before any entry is written.
  SaveOp op;
  giveSceneIds(scene, op);
  const uint32_t given = op.given;
  RefContext refs;
  refs.sceneIds = true;
  refs.op = &op;
  // Entities of a prefab whose content is open on its own keep their prefab
  // ids (an editor's undo snapshot of it must not renumber them).
  const SavedIds ids = prefabContent ? SavedIds::All : SavedIds::None;
  json entities = json::array();

  for (const Entity& root : scene.roots())
    entities.push_back(saveSubtree(root, ids, refs));

  // One its holder list didn't have yet (made or changed since the last
  // flush) got its id while the entries were written, perhaps after its
  // holder's: write them again.
  if (op.given != given)
  {
    entities.clear();

    for (const Entity& root : scene.roots())
      entities.push_back(saveSubtree(root, ids, refs));
  }

  json out = {{"formatVersion", kSceneFormatVersion},
              {"systems", scripts.systems},
              {"entities", std::move(entities)}};

  // A prefab holds no scene data: it's the scene's.
  if (!prefabContent)
    if (json data = saveSceneData(scene); !data.empty())
      out[SCENE_DATA_KEY] = std::move(data);

  if (!scripts.services.empty())
    out["services"] = scripts.services;

  if (const RenderSystem* render = scene.tryGetSystem<RenderSystem>())
    out["render"] = renderToJson(*render);

  return out;
}

json SceneSerializer::saveComponents(const Entity& entity,
                                     const RefContext& refs) const
{
  json components = json::object();

  for (const reflect::TypeInfo& type : m_types.types())
  {
    if (type.kind != reflect::TypeKind::Component)
      continue;

    // A runtime-only relationship is never saved.
    if (type.relation && type.relationOps.hidden)
      continue;

    void* object = type.component.get(entity);

    if (!object)
      continue;

    json fields = saveFields(type, object, entity, &refs);

    // Its target, as a handle: a save gives a target it names a scene id.
    if (type.relation)
      fields[entityRefs::TARGET_KEY] =
          saveRef(detail::EntityAccess::registry(entity)->getEntity(
                      type.relationOps.target(entity)),
                  refs,
                  entity,
                  type,
                  nullptr,
                  kNoItem);

    components[type.name] = std::move(fields);
  }

  // Components that didn't load (type not registered, or a relationship
  // whose target wasn't there) go back out as read.
  if (UnresolvedComponents* unresolvedComponents =
          entity.getComponent<UnresolvedComponents>())
    for (const auto& [name, fields] : unresolvedComponents->components.items())
    {
      if (components.contains(name))
        continue;

      json& saved = components[name] = fields;
      const auto target = saved.find(entityRefs::TARGET_KEY);

      if (target == saved.end() || !target->is_string())
        continue;

      // A relationship's target is kept as its entity fields' are.
      if (const reflect::TypeInfo* type = m_types.find(name);
          type && type->relation)
        *target = keptRef(target->get<std::string>(), refs, entity);
    }

  return components;
}

json SceneSerializer::saveEntity(const Entity& entity) const
{
  // Its entries numbered in the order loadEntity() makes them, for
  // references inside the branch ("#n"): plain entities, instance roots and
  // what was added to an instance, each before what's below it.
  std::unordered_map<Entity::EntityId, uint32_t> branch;
  const std::function<void(const Entity&)> number = [&](const Entity& at)
  {
    branch.emplace(at.getId(), static_cast<uint32_t>(branch.size()));

    if (at.hasComponent<MissingPrefabComponent>())
      return;

    if (at.hasComponent<PrefabInstanceComponent>())
    {
      for (const Entity& added : addedTops(at))
        number(added);

      return;
    }

    for (const Entity& child : hierarchy::childrenOf(at))
      number(child);
  };
  number(entity);
  SaveOp op;
  RefContext refs;
  refs.branch = &branch;
  refs.op = &op;
  return saveSubtree(entity, SavedIds::None, refs);
}

json SceneSerializer::saveFields(const reflect::TypeInfo& type,
                                 void* object,
                                 const Entity& entity,
                                 const RefContext* refs) const
{
  json fields = json::object();

  for (const reflect::FieldInfo& field : type.fields)
  {
    if (refs && refs->op && reflect::isEntityField(field))
      forgetSetRefs(entity, type, field, object);

    if (field.kind == reflect::FieldKind::Entity)
      fields[field.name] = refs ? saveRef(field.in<Entity>(object),
                                          *refs,
                                          entity,
                                          type,
                                          &field,
                                          kNoItem)
                                : json(nullptr);
    else if (field.kind == reflect::FieldKind::EntityList)
    {
      const auto& targets = field.in<std::vector<Entity>>(object);
      json list = json::array();

      for (std::size_t i = 0; i < targets.size(); ++i)
        list.push_back(refs ? saveRef(targets[i],
                                      *refs,
                                      entity,
                                      type,
                                      &field,
                                      static_cast<uint32_t>(i))
                            : json(nullptr));

      fields[field.name] = std::move(list);
    }
    else
      fields[field.name] = fieldToJson(field, object, m_meshes, type.name);
  }

  return fields;
}

bool SceneSerializer::saveFile(Scene& scene,
                               const std::filesystem::path& path,
                               const SceneScripts& scripts) const
{
  return writeJsonFile(save(scene, scripts), path);
}

json SceneSerializer::saveObject(const reflect::TypeInfo& type,
                                 void* object) const
{
  return saveFields(type, object, Entity(), nullptr);
}

json SceneSerializer::saveSceneData(Scene& scene) const
{
  json data = json::object();

  for (const reflect::TypeInfo& type : m_types.types())
    if (type.kind == reflect::TypeKind::SceneData)
      if (void* object = scene.sceneDataOf(type))
        data[type.name] = saveObject(type, object);

  // Those that didn't load (type not registered) go back out as read.
  if (const UnresolvedSceneData* unresolved =
          scene.sceneData<const UnresolvedSceneData>())
    for (const auto& [name, fields] : unresolved->types.items())
      if (!data.contains(name))
        data[name] = fields;

  return data;
}

json SceneSerializer::saveSubtree(const Entity& entity,
                                  SavedIds ids,
                                  const RefContext& refs) const
{
  json entry;

  if (const MissingPrefabComponent* missingPrefab =
          entity.getComponent<const MissingPrefabComponent>())
  {
    // An instance whose prefab didn't load goes back out as it was read,
    // but a copy's isn't the scene's entry, so it takes no scene id.
    entry = missingPrefab->entry;
    ids = SavedIds::None; // its "$id" is in what was read

    if (!refs.sceneIds)
      entry.erase(entityRefs::SCENE_ID_KEY);
  }
  else if (entity.hasComponent<PrefabInstanceComponent>())
    // The prefab, and how this one differs.
    entry = instanceEntry(entity, instanceContext(entity, refs));
  else
  {
    entry = saveComponents(entity, refs);
    json children = json::array();

    for (const Entity& child : hierarchy::childrenOf(entity))
      children.push_back(saveSubtree(child, ids, refs));

    if (!children.empty())
      entry[CHILDREN_KEY] = std::move(children);
  }

  const PrefabLinkComponent* link =
      entity.getComponent<const PrefabLinkComponent>();

  if (ids != SavedIds::None && link)
  {
    const uint32_t id = link->id;

    if (ids == SavedIds::All ||
        ((id & kAddedNodeIdBit) != 0 && (id & kModelNodeIdBit) == 0))
      entry["$id"] = id;
  }

  if (const SceneIdComponent* sceneId =
          entity.getComponent<const SceneIdComponent>();
      refs.sceneIds && sceneId)
    entry[entityRefs::SCENE_ID_KEY] = sceneId->id;

  return entry;
}

bool SceneSerializer::writeJsonFile(const json& data,
                                    const std::filesystem::path& path)
{
  std::string text;
  writePretty(text, data, 0);
  text += '\n';
  // Never half a scene on disk, whatever happens while it's written.
  return writeFileAtomically(path, text);
}

} // namespace sfs
