#include "../testHarness.h"
#include "sfs/codegen/attributes.h"
#include "sfs/codegen/generator.h"
#include "sfs/codegen/model.h"
#include "sfs/codegen/parser.h"
#include "sfs/codegen/rules.h"
#include "sfs/codegen/valueTypes.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace sfs::codegen;

namespace
{
constexpr std::string_view SHIELD = R"(
#pragma once
namespace game {
struct Helper { float notMe = 0.0f; };
struct [[sfs::component]] Shield
{
  [[sfs::range(0, 1)]] float strength = 0.5f;
  [[sfs::color]] glm::vec3 tint{1.0f};
  std::string kind = "steel";
  float a, b;
  [[sfs::hide]] int debug = 0;
  static constexpr int kMax = 4;
  const int fixed = 1;
  void charge(float dt) { strength += dt; }
  void declaredOnly();
private:
  [[sfs::show]] int secret = 3;
  float hidden;
};
}
)";

constexpr std::string_view PLAYER = R"(
class Player : public sfs::GameObject
{
public:
  float speed = 5.0f;
  Thing* target = nullptr;
  std::vector<int> items;
protected:
  void onUpdate(double dt) override {}
};
)";

const FieldModel* findField(const TypeModel& type, std::string_view name)
{
  const auto it =
      std::find_if(type.fields.begin(),
                   type.fields.end(),
                   [&](const FieldModel& f) { return f.name == name; });
  return it != type.fields.end() ? &*it : nullptr;
}

bool hasDiagnostic(const ParseResult& result,
                   Severity severity,
                   std::string_view text)
{
  return std::any_of(result.diagnostics.begin(),
                     result.diagnostics.end(),
                     [&](const Diagnostic& d)
                     {
                       return severityOf(d) == severity &&
                              d.message.find(text) != std::string::npos;
                     });
}

// A header's types as a codegen run of it alone gives them: parsed, their
// pending fields looked up among its own declarations, and its value structs
// checked.
ParseResult parseRun(std::string_view source, const std::filesystem::path& path)
{
  ParseResult result = parseHeader(source, path);
  TypeTable table;
  table.add(result.declarations);

  if (result.type)
    resolveFields(*result.type, table, result.diagnostics);

  for (TypeModel& type : result.components)
    resolveFields(type, table, result.diagnostics);

  for (TypeModel& type : result.valueStructs)
    resolveFields(type, table, result.diagnostics);

  checkValueStructs(result.valueStructs, result.diagnostics);
  return result;
}

// The diagnostics of `rule`.
std::vector<const Diagnostic*> ofRule(const ParseResult& result, RuleId rule)
{
  std::vector<const Diagnostic*> found;

  for (const Diagnostic& d : result.diagnostics)
    if (d.rule == rule)
      found.push_back(&d);

  return found;
}

bool hasRule(const ParseResult& result, RuleId rule, std::string_view text)
{
  for (const Diagnostic* d : ofRule(result, rule))
    if (d->message.find(text) != std::string::npos)
      return true;

  return false;
}

// `source` with a diagnostic's fix applied (edits on one line each).
std::string applyFix(std::string source, const Diagnostic& diagnostic)
{
  std::vector<TextEdit> edits = diagnostic.fix;
  std::sort(edits.begin(),
            edits.end(),
            [](const TextEdit& a, const TextEdit& b)
            {
              return std::tie(a.range.startRow, a.range.startColumn) >
                     std::tie(b.range.startRow, b.range.startColumn);
            });

  for (const TextEdit& edit : edits)
  {
    std::size_t lineStart = 0;

    for (unsigned row = 0; row < edit.range.startRow; ++row)
      lineStart = source.find('\n', lineStart) + 1;

    const std::size_t from = lineStart + edit.range.startColumn;
    const std::size_t to = lineStart + edit.range.endColumn;
    source.replace(from, to - from, edit.text);
  }

  return source;
}

std::string readText(const std::filesystem::path& path)
{
  std::ifstream in(path, std::ios::binary);
  std::ostringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

// The text between a docs page's begin and end markers.
std::string docsBlock(const std::filesystem::path& page, std::string_view name)
{
  const std::string text = readText(page);
  const std::string begin = "<!-- " + std::string(name) + ":begin -->\n";
  const std::string end = "<!-- " + std::string(name) + ":end -->";
  const std::size_t from = text.find(begin);
  const std::size_t to = text.find(end);

  if (from == std::string::npos || to == std::string::npos || to < from)
    return {};

  return text.substr(from + begin.size(), to - from - begin.size());
}
} // namespace

int main()
{
  TEST("the type named after the file should be the script type")
  {
    const ParseResult result = parseHeader(SHIELD, "scripts/shield.h");
    CHECK(result.type.has_value());
    CHECK(result.type->name == std::string("Shield"));
    CHECK(result.type->qualifiedName == std::string("game::Shield"));
    CHECK(result.type->kind == TypeKind::Component);
  }

  TEST("public fields, attributes and [[sfs::show]] should be collected")
  {
    const TypeModel type = *parseHeader(SHIELD, "shield.h").type;

    const FieldModel* strength = findField(type, "strength");
    CHECK(strength != nullptr);
    CHECK(strength->kind == std::string("Float"));
    CHECK(strength->range.has_value());
    CHECK(strength->range->first == std::string("0"));
    CHECK(strength->range->second == std::string("1"));

    const FieldModel* tint = findField(type, "tint");
    CHECK(tint != nullptr);
    CHECK(tint->kind == std::string("Vec3"));
    CHECK(tint->color);

    CHECK(findField(type, "kind") != nullptr);
    CHECK(findField(type, "a") != nullptr); // both declarators of `float a, b;`
    CHECK(findField(type, "b") != nullptr);

    const FieldModel* secret = findField(type, "secret");
    CHECK(secret != nullptr);
    CHECK(!secret->isPublic);
  }

  TEST("hidden, private, static, const fields and methods should be skipped")
  {
    const TypeModel type = *parseHeader(SHIELD, "shield.h").type;
    CHECK(findField(type, "debug") == nullptr);
    CHECK(findField(type, "hidden") == nullptr);
    CHECK(findField(type, "kMax") == nullptr);
    CHECK(findField(type, "fixed") == nullptr);
    CHECK(findField(type, "charge") == nullptr);
    CHECK(findField(type, "declaredOnly") == nullptr);
    CHECK(findField(type, "notMe") == nullptr); // other types in the header
    CHECK(type.fields.size() == 6u);
  }

  TEST("class members should default to private and bases set the kind")
  {
    const ParseResult result = parseHeader(PLAYER, "Player.h");
    CHECK(result.type->kind == TypeKind::GameObject);
    CHECK(findField(*result.type, "speed") != nullptr);
  }

  TEST("a type with no base is a component only when marked")
  {
    // A class named after its file with no base is the helper the header is
    // for: not registered, and nothing to warn about.
    const ParseResult helper = parseHeader(R"(
      class TileMap
      {
      public:
        int width = 0;
      };
    )",
                                           "TileMap.h");
    CHECK(!helper.type.has_value());
    CHECK(helper.diagnostics.empty());

    // An unmarked struct is plain data, not registered, even named after the
    // file; its fields aren't read.
    const ParseResult plain =
        parseHeader("struct Health { Thing* hp; };", "Health.h");
    CHECK(!plain.type.has_value() && plain.components.empty());
    CHECK(ofRule(plain, RuleId::FieldType).empty());

    // Marked, a struct is a component, and an empty one a tag...
    const ParseResult tag =
        parseHeader("struct [[sfs::tag]] Pickable {};", "Pickable.h");
    CHECK(tag.type.has_value() && tag.type->kind == TypeKind::Component);
    CHECK(tag.diagnostics.empty());
    // ...and so is a marked class.
    const ParseResult withFields = parseHeader(
        "class [[sfs::component]] Health { public: int hp = 3; };", "Health.h");
    CHECK(withFields.type.has_value() &&
          withFields.type->kind == TypeKind::Component);
  }

  TEST("an unmarked type in a components folder should warn, with a fix "
       "marking it")
  {
    const std::string source = "struct Health { int hp = 3; };\n"
                               "struct Frozen {};\n"
                               "struct Spec : sfs::ScriptableObject {};\n";
    const ParseResult result =
        parseHeader(source, "/game/scripts/components/Health.h");
    const auto unmarked = ofRule(result, RuleId::UnmarkedComponent);
    CHECK(unmarked.size() == 2u);
    CHECK(ofRule(result, RuleId::NoScriptType).empty());

    if (unmarked.size() == 2u)
    {
      CHECK(unmarked[0]->fixTitle == "Mark Health [[sfs::component]]");
      CHECK(applyFix(source, *unmarked[0])
                .starts_with("struct [[sfs::component]] Health {"));
      // One with no data members is a tag.
      CHECK(unmarked[1]->fixTitle == "Mark Frozen [[sfs::tag]]");
      CHECK(applyFix(source, *unmarked[1])
                .find("struct [[sfs::tag]] Frozen {};") != std::string::npos);
    }

    // A header that registers anything is left alone, as is one elsewhere.
    CHECK(ofRule(parseHeader("struct [[sfs::component]] Health { int hp; };\n"
                             "struct Note { int a; };\n",
                             "/game/scripts/components/Health.h"),
                 RuleId::UnmarkedComponent)
              .empty());
    CHECK(ofRule(parseHeader(source, "/game/scripts/utils/Health.h"),
                 RuleId::UnmarkedComponent)
              .empty());
    CHECK(
        ofRule(parseHeader("// sfs-ignore-file(unmarked-component)\n" + source,
                           "/game/scripts/components/Health.h"),
               RuleId::UnmarkedComponent)
            .empty());
  }

  TEST("no-script-type should offer to mark the struct named after the file")
  {
    const std::string source = "#pragma once\nstruct Health { int hp = 3; };\n";
    const ParseResult result = parseHeader(source, "Health.h");
    const auto missing = ofRule(result, RuleId::NoScriptType);
    CHECK(missing.size() == 1u);

    if (missing.size() == 1u)
    {
      CHECK(missing[0]->range.startRow == 1u);
      CHECK(missing[0]->message.starts_with(
          "Health is named after its header but isn't marked"));
      CHECK(applyFix(source, *missing[0])
                .find("struct [[sfs::component]] Health {") !=
            std::string::npos);
    }

    // Nothing named after the file: the warning names no fix.
    const auto plain =
        ofRule(parseHeader("struct Note { int a; };\n", "Health.h"),
               RuleId::NoScriptType);
    CHECK(plain.size() == 1u && plain[0]->fix.empty());
  }

  TEST("[[sfs::tag]] should register an empty component, and refuse data, a "
       "base or a second marker")
  {
    const ParseResult tag = parseHeader(
        "struct [[sfs::tag]] Frozen { static constexpr int MAX = 2; void "
        "thaw(); };",
        "Frozen.h");
    CHECK(tag.diagnostics.empty());
    CHECK(tag.type && tag.type->kind == TypeKind::Component &&
          tag.type->fields.empty());

    const std::string withData =
        "struct [[sfs::tag]] Frozen { [[sfs::hide]] int since = 0; };";
    const ParseResult data = parseHeader(withData, "Frozen.h");
    const auto refused = ofRule(data, RuleId::TagDeclaration);
    CHECK(refused.size() == 1u && !data.type);
    CHECK(refused.size() == 1u &&
          applyFix(withData, *refused[0])
              .starts_with("struct [[sfs::component]] Frozen {"));

    const auto refuses = [](std::string_view source, std::string_view text)
    {
      const ParseResult result = parseHeader(source, "Frozen.h");
      return hasRule(result, RuleId::TagDeclaration, text) && !result.type &&
             result.components.empty();
    };
    CHECK(refuses("struct [[sfs::tag]] Frozen : Other {};",
                  "A tag has no base, but Frozen derives from Other."));
    CHECK(refuses("struct [[sfs::tag, sfs::component]] Frozen {};",
                  "both [[sfs::tag]] and [[sfs::component]]"));
    CHECK(refuses("struct [[sfs::tag, sfs::relationship]] Frozen {};",
                  "both [[sfs::tag]] and [[sfs::relationship]]"));
    CHECK(refuses("struct [[sfs::tag, sfs::scene_data]] Frozen {};",
                  "both [[sfs::tag]] and [[sfs::scene_data]]"));
    CHECK(hasRule(parseHeader("struct [[sfs::tag, sfs::event_news]] Frozen {};",
                              "Frozen.h"),
                  RuleId::EventAndComponent,
                  "Remove [[sfs::tag]] or the event attribute."));
    CHECK(hasRule(
        parseHeader("struct [[sfs::tag, sfs::reflect]] Frozen {};", "Frozen.h"),
        RuleId::ValueTypeDeclaration,
        "can't be both [[sfs::reflect]] and a component"));
  }

  TEST("an empty [[sfs::component]] should warn, with a fix making it a tag")
  {
    const std::string source = "struct [[sfs::component]] Frozen {};";
    const ParseResult result = parseHeader(source, "Frozen.h");
    const auto empty = ofRule(result, RuleId::EmptyComponent);
    CHECK(empty.size() == 1u);
    CHECK(result.type.has_value()); // still registered
    CHECK(empty.size() == 1u &&
          applyFix(source, *empty[0]) == "struct [[sfs::tag]] Frozen {};");

    // Hidden data isn't empty, and a relationship's target is its point.
    CHECK(parseHeader("struct [[sfs::component]] Cache { [[sfs::hide]] int "
                      "hits = 0; };",
                      "Cache.h")
              .diagnostics.empty());
    CHECK(
        parseHeader("struct [[sfs::relationship]] MountedOn {};", "MountedOn.h")
            .diagnostics.empty());
  }

  TEST("methods returning pointers or references should be skipped quietly")
  {
    const ParseResult result = parseHeader(R"(
      class Fields : public sfs::System
      {
      public:
        Thing* find(int id);
        const Thing& first() const;
        Thing** all();
      };
    )",
                                           "Fields.h");
    CHECK(result.type.has_value() && result.type->fields.empty());
    CHECK(result.diagnostics.empty());
  }

  TEST("unsupported field types should warn and be skipped")
  {
    const ParseResult result = parseRun(PLAYER, "Player.h");
    CHECK(findField(*result.type, "target") == nullptr);
    CHECK(hasDiagnostic(result, Severity::Warning, "pointer"));
    // A list of a plain value is a list.
    CHECK(findField(*result.type, "items")->kind == "List");
    CHECK(findField(*result.type, "items")->element == "Int");

    const ParseResult unknown = parseRun(
        "struct [[sfs::component]] Bag { Thing thing; std::map<int, int> "
        "table; };",
        "Bag.h");
    CHECK(unknown.type->fields.empty());
    CHECK(hasRule(unknown,
                  RuleId::FieldType,
                  "The editor can't edit fields of type Thing yet, so the "
                  "field thing is skipped."));
    CHECK(hasRule(unknown, RuleId::FieldType, "std::map<int, int>"));
  }

  TEST("file names should match case-insensitively")
  {
    const ParseResult result = parseHeader(PLAYER, "player.h");
    CHECK(result.type.has_value());
  }

  TEST("a header without its named type should warn")
  {
    const ParseResult result = parseHeader(PLAYER, "Enemy.h");
    CHECK(!result.type.has_value());
    CHECK(hasDiagnostic(result, Severity::Warning, "Enemy"));
  }

  TEST("an unsupported base should be an error")
  {
    const ParseResult result = parseHeader(
        "class Boss : public Monster<int> { public: int hp; };", "Boss.h");
    CHECK(hasDiagnostic(result, Severity::Error, "Monster"));
    // A plain name may be another reflected type: derivedType's
    // static_assert rejects it when compiled unless it's a scriptable object.
    const ParseResult named = parseHeader(
        "class Boss : public Monster { public: int hp; };", "Boss.h");
    CHECK(named.type && named.type->kind == TypeKind::Derived &&
          named.type->base == "Monster");
  }

  TEST("systems should be recognised and nested namespaces kept")
  {
    const ParseResult result = parseHeader(
        "namespace a::b { class Regen : public sfs::System {}; }", "regen.h");
    CHECK(result.type->kind == TypeKind::System);
    CHECK(result.type->qualifiedName == std::string("a::b::Regen"));
  }

  TEST("services should be recognised by their base")
  {
    const ParseResult qualified = parseHeader(
        "class SquadService : public sfs::Service {};", "SquadService.h");
    CHECK(qualified.type && qualified.type->kind == TypeKind::Service);
    const ParseResult plain = parseHeader(
        "using namespace sfs; class LootService : public Service {};",
        "LootService.h");
    CHECK(plain.type && plain.type->kind == TypeKind::Service);
  }

  TEST("display names should split words, acronyms and numbers")
  {
    CHECK(displayName("castsShadow", false) == std::string("Casts Shadow"));
    CHECK(displayName("MeshRendererComponent", true) ==
          std::string("Mesh Renderer"));
    CHECK(displayName("PointLight3DComponent", true) ==
          std::string("Point Light 3D"));
    CHECK(displayName("HTTPServer", false) == std::string("HTTP Server"));
    CHECK(displayName("Component", true) == std::string("Component"));
  }

  TEST("generated code should register fields and use access tags for private "
       "ones")
  {
    TypeModel type = *parseHeader(SHIELD, "/project/scripts/shield.h").type;
    GeneratorOptions options;
    options.module = "game";
    options.function = "game::registerTypes";
    options.functionHeader = "game/registration.h";
    options.includeRoot = "/project";

    const std::string code = generateRegistration({type}, options);
    CHECK(code.find("#include \"scripts/shield.h\"") != std::string::npos);
    CHECK(code.find("void game::registerTypes(") != std::string::npos);
    CHECK(code.find("componentType<game::Shield>(\"game::Shield\", "
                    "\"Shield\", \"game\")") != std::string::npos);
    CHECK(code.find("field.attributes.hasRange = true;") != std::string::npos);
    CHECK(code.find("template struct MemberAccess<Access_game_Shield_secret, "
                    "&game::Shield::secret>;") != std::string::npos);
  }

  TEST("systems and game objects should register how to instantiate them")
  {
    TypeModel player = *parseHeader(PLAYER, "/project/scripts/Player.h").type;
    TypeModel regen = *parseHeader("class Regen : public sfs::System {};",
                                   "/project/scripts/Regen.h")
                           .type;
    GeneratorOptions options;
    options.module = "game";
    options.function = "sfsRegisterModule";
    options.includeRoot = "/project/scripts";

    const std::string code = generateRegistration({player, regen}, options);
    CHECK(code.find("#include \"engine/runtime/scripting/scriptRegistry.h\"") !=
          std::string::npos);
    CHECK(code.find("std::make_unique<Player>()") != std::string::npos);
    CHECK(code.find("scene.addSystem<Regen>()") != std::string::npos);
    CHECK(code.find("sfs::scripts().add(std::move(script));") !=
          std::string::npos);
    CHECK(
        code.find("static_assert(std::is_base_of_v<sfs::GameObject, Player>") !=
        std::string::npos);
  }

  TEST("services should register how to add them, and be reflected as "
       "services")
  {
    TypeModel squad = *parseHeader("class SquadService : public sfs::Service "
                                   "{};",
                                   "/project/scripts/SquadService.h")
                           .type;
    GeneratorOptions options;
    options.module = "game";
    options.function = "sfsRegisterModule";
    options.includeRoot = "/project/scripts";

    const std::string code = generateRegistration({squad}, options);
    CHECK(code.find("#include \"engine/runtime/scripting/scriptRegistry.h\"") !=
          std::string::npos);
    CHECK(code.find("static_assert(std::is_base_of_v<sfs::Service, "
                    "SquadService>") != std::string::npos);
    CHECK(code.find("script.kind = sfs::ScriptType::Kind::Service;") !=
          std::string::npos);
    CHECK(code.find("scene.addService<SquadService>()") != std::string::npos);
    CHECK(code.find("type.kind = TypeKind::Service;") != std::string::npos);
  }

  TEST("scriptable object types and references to them should be recognised "
       "and registered")
  {
    const ParseResult item = parseHeader(R"(
      struct ItemDef : public sfs::ScriptableObject
      {
        std::string displayName;
        int value = 10;
        sfs::AssetRef<ItemDef> upgradesTo;
      };
    )",
                                         "/project/scripts/ItemDef.h");
    CHECK(item.type.has_value() &&
          item.type->kind == TypeKind::ScriptableObject);
    CHECK(item.diagnostics.empty());
    const FieldModel* upgrade = findField(*item.type, "upgradesTo");
    CHECK(upgrade && upgrade->kind == "AssetRef" &&
          upgrade->assetType == "ItemDef");

    // Spelled without sfs:: too, as a component's field.
    const ParseResult chest = parseHeader(
        "struct [[sfs::component]] Chest { AssetRef< ItemDef > loot; };",
        "Chest.h");
    const FieldModel* loot = findField(*chest.type, "loot");
    CHECK(loot && loot->kind == "AssetRef" && loot->assetType == "ItemDef");

    // A list of them.
    const ParseResult bag = parseHeader(
        "struct [[sfs::component]] Bag { sfs::AssetRefList<ItemDef> items; };",
        "Bag.h");
    const FieldModel* items = findField(*bag.type, "items");
    CHECK(items && items->kind == "AssetRefList" &&
          items->assetType == "ItemDef");

    GeneratorOptions options;
    options.module = "game";
    options.function = "sfsRegisterModule";
    options.includeRoot = "/project/scripts";
    const std::string code = generateRegistration({*item.type}, options);
    CHECK(code.find("scriptableObjectType<ItemDef>(\"ItemDef\", \"Item Def\", "
                    "\"game\")") != std::string::npos);
    CHECK(code.find("static_assert(std::is_base_of_v<sfs::ScriptableObject, "
                    "ItemDef>") != std::string::npos);
    CHECK(code.find("sfs::AssetRef<ItemDef>>") != std::string::npos);
    CHECK(code.find("field.attributes.assetType = keyOf<ItemDef>();") !=
          std::string::npos);
    const std::string bagCode = generateRegistration({*bag.type}, options);
    CHECK(bagCode.find("sfs::AssetRefList<ItemDef>>") != std::string::npos);
    CHECK(bagCode.find("FieldKind::AssetRefList") != std::string::npos);
    CHECK(bagCode.find("field.attributes.assetType = keyOf<ItemDef>();") !=
          std::string::npos);
  }

  TEST("mesh sources should be recognised and register their build function")
  {
    const ParseResult result =
        parseHeader("class GameModels : public sfs::MeshSource { public: void "
                    "build(sfs::MeshLibrary& l) override; };",
                    "/project/scripts/GameModels.h");
    CHECK(result.type->kind == TypeKind::MeshSource);

    GeneratorOptions options;
    options.module = "game";
    options.function = "sfsRegisterModule";
    options.includeRoot = "/project/scripts";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(code.find("#include \"engine/runtime/rendering/meshSource.h\"") !=
          std::string::npos);
    CHECK(code.find("script.kind = sfs::ScriptType::Kind::MeshSource;") !=
          std::string::npos);
    CHECK(code.find("GameModels source;") != std::string::npos);
    CHECK(code.find("source.build(library);") != std::string::npos);
  }

  TEST("a components-only module should not depend on the runtime")
  {
    TypeModel shield = *parseHeader(SHIELD, "/project/scripts/shield.h").type;
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({shield}, options);
    CHECK(code.find("scriptRegistry.h") == std::string::npos);
  }

  TEST("[[sfs::script]] should mark a field as a script reference")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::component]] Holder { [[sfs::script]] "
                    "std::string script; };",
                    "Holder.h");
    CHECK(result.type->fields.size() == 1u);
    CHECK(result.type->fields[0].script);
  }

  TEST("[[sfs::material]] should mark a field as a material reference")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::component]] Lawn { [[sfs::material]] "
                    "std::string look; };",
                    "Lawn.h");
    CHECK(result.type->fields.size() == 1u);
    CHECK(result.type->fields[0].material);
    CHECK(!result.type->fields[0].materials);
  }

  TEST(
      "[[sfs::emissionLight]] should mark a field as an emission light setting")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::component]] Lamp { [[sfs::emissionLight]] "
                    "float lightRange = "
                    "1.0f; float other; };",
                    "Lamp.h");
    CHECK(result.type->fields.size() == 2u);
    CHECK(result.type->fields[0].emissionLight);
    CHECK(!result.type->fields[1].emissionLight);
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(code.find("field.attributes.emissionLight = true;") !=
          std::string::npos);
  }

  TEST("[[sfs::showIf(field)]] should name the bool field a field shows with")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::component]] Lens { bool blur = false; "
                    "[[sfs::showIf(blur)]] "
                    "float amount = 1.0f; [[sfs::showIf]] float broken; "
                    "[[sfs::showIf(!blur)]] float sharpness = 1.0f; };",
                    "Lens.h");
    CHECK(result.type->fields.size() == 4u);
    CHECK(result.type->fields[1].showIf == "blur");
    CHECK(result.type->fields[2].showIf.empty());
    CHECK(result.type->fields[3].showIf == "!blur"); // while it's off
    CHECK(!result.diagnostics.empty()); // [[sfs::showIf]] names none
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(code.find("field.attributes.showIf = \"blur\";") !=
          std::string::npos);
  }

  TEST("a UI layer should be a game object script")
  {
    const ParseResult result = parseHeader(
        "class Hud : public sfs::ui::Layer { public: int coins = 0; };",
        "Hud.h");
    CHECK(result.type && result.type->kind == TypeKind::GameObject &&
          result.type->uiLayer);
    CHECK(result.diagnostics.empty());
    const ParseResult plain =
        parseHeader("class Player : public sfs::GameObject {};", "Player.h");
    CHECK(plain.type && !plain.type->uiLayer);
  }

  TEST("a UI header (*.ui.h) should be skipped; a plain header's marked struct "
       "with a body() is still a component")
  {
    const ParseResult view =
        parseHeader("struct Badge { std::string text; std::function<void()> "
                    "tap; sfs::ui::View body() const; };",
                    "Badge.ui.h");
    CHECK(!view.type && view.diagnostics.empty());
    const ParseResult plain = parseHeader(
        "struct [[sfs::component]] Badge { float mass = 1.0f; int body() "
        "const; };",
        "Badge.h");
    CHECK(plain.type && plain.type->kind == TypeKind::Component &&
          plain.type->fields.size() == 1u);
  }

  TEST("a UI header's structs should be found, views by their body(), with "
       "their public data members")
  {
    const UiParseResult result = parseUiHeader(R"(
#pragma once
namespace town {
struct JobRow { std::string id, what; std::string who; };
struct JobBoard
{
  std::vector<JobRow> jobs;
  static constexpr int kMost = 5;
  const int fixed = 1;
  JobRow* first = nullptr;
  sfs::ui::View body() const;
  struct Inner { int notMe; };
private:
  int secret = 0;
};
class Clock { public: std::string time; sfs::ui::View body() const { return {}; } };
template <typename T> struct Box { T value; sfs::ui::View body() const; };
}
sfs::ui::View look(sfs::ui::View view);
)",
                                               "ui/Town.ui.h");
    CHECK(result.diagnostics.empty());
    CHECK(result.types.size() == 3u);

    if (result.types.size() == 3u)
    {
      const UiTypeModel& row = result.types[0];
      CHECK(row.qualifiedName == "town::JobRow" && !row.view &&
            row.fields == std::vector<std::string>{"id", "what", "who"});
      const UiTypeModel& board = result.types[1];
      CHECK(board.name == "JobBoard" && board.view &&
            board.fields == std::vector<std::string>{"jobs"});
      const UiTypeModel& clock = result.types[2];
      CHECK(clock.view && clock.fields == std::vector<std::string>{"time"});
    }
  }

  TEST("UI previews should fill every type's fields and preview its views")
  {
    UiTypeModel row{
        "JobRow", "town::JobRow", false, {"what"}, "/p/scripts/ui/Town.ui.h"};
    UiTypeModel board{"JobBoard",
                      "town::JobBoard",
                      true,
                      {"jobs", "canBuild"},
                      "/p/scripts/ui/Town.ui.h"};
    GeneratorOptions options;
    options.module = "GameUiPreview";
    options.function = "sfsRegisterModule";
    options.includeRoot = "/p/scripts";
    const std::string code = generateUiPreviews({row, board}, options);
    CHECK(code.find("#include \"ui/Town.ui.h\"") != std::string::npos);
    CHECK(code.find("struct Placeholder<town::JobRow>") != std::string::npos);
    CHECK(code.find("placeholder(value.canBuild, \"Can Build\", item);") !=
          std::string::npos);
    CHECK(code.find("placeholderView<town::JobBoard>") != std::string::npos);
    CHECK(code.find("placeholderView<town::JobRow>") == std::string::npos);
    CHECK(code.find("void sfsRegisterModule(sfs::reflect::TypeRegistry&) {}") !=
          std::string::npos);
  }

  TEST("a scriptable object may derive from another reflected type, the "
       "engine's or the game's")
  {
    const ParseResult truck = parseHeader(R"(
      struct TruckSpec : public sfs::VehicleSpec
      {
        float hitchHeight = 0.5f;
      };
    )",
                                          "/project/scripts/TruckSpec.h");
    CHECK(truck.type.has_value() && truck.type->kind == TypeKind::Derived);
    CHECK(truck.diagnostics.empty());
    CHECK(truck.type->base == "sfs::VehicleSpec");
    CHECK(findField(*truck.type, "hitchHeight") != nullptr);

    const ParseResult fancy = parseHeader(
        "namespace game { struct FancyItem : ItemDef { int sparkle = 1; }; }",
        "/project/scripts/FancyItem.h");
    CHECK(fancy.type && fancy.type->kind == TypeKind::Derived &&
          fancy.type->base == "ItemDef");

    GeneratorOptions options;
    options.module = "game";
    options.function = "sfsRegisterModule";
    options.includeRoot = "/project/scripts";
    const std::string code = generateRegistration({*truck.type}, options);
    CHECK(code.find("derivedType<TruckSpec, sfs::VehicleSpec>("
                    "\"TruckSpec\", \"Truck Spec\", \"game\")") !=
          std::string::npos);
    CHECK(code.find("objectAs<TruckSpec>(object)->hitchHeight") !=
          std::string::npos);
    // Scriptable objects need nothing of the scripting runtime.
    CHECK(code.find("scriptRegistry.h") == std::string::npos);
  }

  TEST("a type should have one base, and not a template")
  {
    const ParseResult two = parseHeader(
        "struct Both : sfs::ScriptableObject, Other { int a = 0; };",
        "/project/scripts/Both.h");
    CHECK(hasDiagnostic(two, Severity::Error, "one base"));
    const ParseResult templated =
        parseHeader("struct Listy : std::vector<int> { int a = 0; };",
                    "/project/scripts/Listy.h");
    CHECK(hasDiagnostic(
        templated, Severity::Error, "isn't a base a script type can have"));
    CHECK(hasDiagnostic(templated, Severity::Error, "sfs::Service"));
  }

  TEST("an AssetRef to a namespaced type should name it as registered")
  {
    const ParseResult car =
        parseHeader("struct [[sfs::component]] Car { "
                    "sfs::AssetRef<sfs::VehicleSpec> spec; };",
                    "Car.h");
    const FieldModel* spec = findField(*car.type, "spec");
    CHECK(spec && spec->kind == "AssetRef" &&
          spec->assetType == "sfs::VehicleSpec");
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*car.type}, options);
    CHECK(code.find("sfs::AssetRef<sfs::VehicleSpec>>") != std::string::npos);
    CHECK(
        code.find("field.attributes.assetType = keyOf<sfs::VehicleSpec>();") !=
        std::string::npos);
  }

  TEST("an AssetRef written unqualified inside a namespace should be named "
       "in full in the generated code")
  {
    ParseResult spec =
        parseHeader("namespace game { struct ItemDef : "
                    "sfs::ScriptableObject { int value = 1; }; }",
                    "ItemDef.h");
    ParseResult chest = parseHeader(
        "namespace game { struct [[sfs::component]] Chest { "
        "sfs::AssetRef<ItemDef> loot; sfs::AssetRefList<ItemDef> spare; "
        "sfs::AssetRef<sfs::VehicleSpec> cart; }; }",
        "Chest.h");
    TypeTable table;
    table.add(spec.declarations);
    table.add(chest.declarations);
    std::vector<Diagnostic> found;
    resolveFields(*chest.type, table, found);
    CHECK(found.empty());
    const FieldModel* loot = findField(*chest.type, "loot");
    const FieldModel* spare = findField(*chest.type, "spare");
    const FieldModel* cart = findField(*chest.type, "cart");
    CHECK(loot && loot->assetType == "game::ItemDef");
    CHECK(spare && spare->assetType == "game::ItemDef");
    // A type the run doesn't declare stays as written.
    CHECK(cart && cart->assetType == "sfs::VehicleSpec");

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*chest.type}, options);
    CHECK(code.find("sfs::AssetRef<game::ItemDef>>") != std::string::npos);
    CHECK(code.find("sfs::AssetRefList<game::ItemDef>>") != std::string::npos);
    CHECK(code.find("field.attributes.assetType = keyOf<game::ItemDef>();") !=
          std::string::npos);
  }

  TEST("[[sfs::component]] types beside the file's type should be components")
  {
    const ParseResult result = parseHeader(R"(
      namespace game::parts {
      struct [[sfs::component]] Tipper { float angle = 0.0f; };
      struct [[sfs::tag]] TipBody {};
      struct NotMarked { int a = 0; };
      class [[sfs::component]] TipPivot { public: float lift = 1.0f; };
      }
    )",
                                           "Tipper.h");
    CHECK(result.diagnostics.empty());
    CHECK(result.type && result.type->name == "Tipper");
    CHECK(result.components.size() == 2);
    CHECK(result.components[0].name == "TipBody");
    CHECK(result.components[0].qualifiedName == "game::parts::TipBody");
    CHECK(result.components[0].kind == TypeKind::Component);
    CHECK(result.components[1].name == "TipPivot");
    CHECK(findField(result.components[1], "lift") != nullptr);
  }

  TEST("a header of only [[sfs::component]] types should not warn")
  {
    const ParseResult result = parseHeader(R"(
      namespace game { inline namespace v1 {
      struct [[sfs::tag]] Body {};
      class [[sfs::tag]] Pivot {};
      } }
    )",
                                           "TipParts.h");
    CHECK(result.diagnostics.empty());
    CHECK(!result.type.has_value());
    CHECK(result.components.size() == 2);
    CHECK(result.components[0].qualifiedName == "game::v1::Body");
    // A class may be a tag too.
    CHECK(result.components[1].name == "Pivot");
  }

  TEST("a marked type named after the file should be the file's type")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::component]] Body { int a = 0; };", "Body.h");
    CHECK(result.diagnostics.empty());
    CHECK(result.type && result.type->name == "Body");
    CHECK(result.components.empty());
  }

  TEST("an event type should not be a component, and may be named after its "
       "header")
  {
    const ParseResult named = parseHeader(R"(
      namespace game {
      struct [[sfs::event_news]] DoorOpened { int x = 0; int y = 0; };
      }
    )",
                                          "DoorOpened.h");
    CHECK(named.diagnostics.empty());
    CHECK(!named.type.has_value());
    CHECK(named.components.empty());

    const ParseResult beside = parseHeader(R"(
      struct [[sfs::component]] Shield { float strength = 0.0f; };
      struct [[sfs::event_entity_news]] ShieldBroken { int amount = 0; };
      struct [[sfs::event_response]] ShieldRestored { int amount = 0; };
    )",
                                           "Shield.h");
    CHECK(beside.diagnostics.empty());
    CHECK(beside.type && beside.type->name == "Shield");
    CHECK(beside.components.empty());

    const ParseResult onlyEvents =
        parseHeader("struct [[sfs::event_news]] Opened {};\n"
                    "struct [[sfs::event_request(Closed)]] Closing {};",
                    "DoorEvents.h");
    CHECK(onlyEvents.diagnostics.empty());
    CHECK(!onlyEvents.type.has_value());
    CHECK(onlyEvents.components.empty());
  }

  TEST("a type marked both [[sfs::component]] and an event attribute should "
       "warn and be an event")
  {
    const ParseResult result = parseHeader(
        "struct [[sfs::component, sfs::event_news]] Opened { int door = 0; };",
        "Opened.h");
    CHECK(!result.type.has_value());
    CHECK(result.components.empty());
    CHECK(hasDiagnostic(result,
                        Severity::Warning,
                        "The event Opened can't be a component too"));
  }

  TEST("event traits should give each kind, a request's responses by "
       "qualified name and the ancestors nearest first")
  {
    const ParseResult parsed = parseHeader(R"(
      namespace game {
      struct [[sfs::event_news]] HitEvent { int amount = 0; };
      struct [[sfs::event_news]] DamageEvent : HitEvent {};
      struct [[sfs::event_news]] FireDamageEvent : public DamageEvent {};
      struct [[sfs::event_entity_news]] AlertedEvent { float level = 0; };
      class [[sfs::event_response]] PathFoundResponse {};
      namespace nav { struct [[sfs::event_response]] PathFailedResponse {}; }
      struct [[sfs::event_request(PathFoundResponse,
                                  failure = nav::PathFailedResponse,
                                  progress = OtherResponse)]] PathRequest {};
      }
      namespace { struct [[sfs::event_news]] LocalEvent {}; }
    )",
                                           "Events.h");
    CHECK(parsed.diagnostics.empty());
    CHECK(parsed.events.size() == 8u);
    std::vector<Diagnostic> problems;
    const std::string traits =
        generateEventTraits(parsed.events, parsed.plainTypes, problems);
    CHECK(problems.empty());
    const auto has = [&](std::string_view text)
    {
      const bool found = traits.find(text) != std::string::npos;

      if (!found)
        std::fprintf(
            stderr, "the traits lack:\n%s\n", std::string(text).c_str());

      return found;
    };
    CHECK(has("#pragma once\n// IWYU pragma: private, include "
              "\"engine/core/events/eventTraits.h\"\n\n"
              "#include <engine/core/events/eventTraits.h>\n"));
    CHECK(has("namespace game { struct HitEvent; }\n"));
    CHECK(has("namespace game { class PathFoundResponse; }\n"));
    CHECK(has("namespace game { namespace nav { struct PathFailedResponse; } "
              "}\n"));
    CHECK(has("namespace { struct LocalEvent; }\n"));
    CHECK(has("template <>\nstruct EventTraits<::game::HitEvent>\n{\n"
              "  static constexpr EventKind kind = EventKind::News;\n"
              "  using Ancestors = TypeList<>;\n};\n"));
    CHECK(has("struct EventTraits<::game::DamageEvent>\n{\n"
              "  static constexpr EventKind kind = EventKind::News;\n"
              "  using Ancestors = TypeList<::game::HitEvent>;\n};\n"));
    CHECK(has("struct EventTraits<::game::FireDamageEvent>\n{\n"
              "  static constexpr EventKind kind = EventKind::News;\n"
              "  using Ancestors = TypeList<::game::DamageEvent, "
              "::game::HitEvent>;\n};\n"));
    CHECK(has("struct EventTraits<::game::AlertedEvent>\n{\n"
              "  static constexpr EventKind kind = EventKind::EntityNews;\n"));
    CHECK(has("struct EventTraits<::game::PathFoundResponse>\n{\n"
              "  static constexpr EventKind kind = EventKind::Response;\n"));
    // The roles in the order success, progress, failure. A response codegen
    // doesn't see (the engine's, or one the compiler will report) is named
    // in the request's namespaces.
    CHECK(has("struct EventTraits<::game::PathRequest>\n{\n"
              "  static constexpr EventKind kind = EventKind::Request;\n"
              "  using Success = ::game::PathFoundResponse;\n"
              "  using Progress = ::game::OtherResponse;\n"
              "  using Failure = ::game::nav::PathFailedResponse;\n"
              "  using Ancestors = TypeList<>;\n};\n"));
    CHECK(has("struct EventTraits<::LocalEvent>\n{\n"));
    CHECK(has("} // namespace sfs::detail\n"));

    // No events: only the include.
    std::vector<Diagnostic> none;
    CHECK(generateEventTraits({}, {}, none) ==
          "// Generated by sfs-codegen from the event attributes: what the "
          "compiler\n// checks each event type against "
          "(engine/core/events/eventTraits.h).\n// Every file of the target "
          "includes it first: never include it by hand.\n#pragma once\n"
          "// IWYU pragma: private, include "
          "\"engine/core/events/eventTraits.h\"\n\n"
          "#include <engine/core/events/eventTraits.h>\n");
    CHECK(none.empty());
  }

  TEST("lookupCandidates should give the names a spelling may mean, "
       "innermost first")
  {
    CHECK(
        (lookupCandidates("Found", {"game", "", "nav"}) ==
         std::vector<std::string>{"game::nav::Found", "game::Found", "Found"}));
    CHECK((lookupCandidates("nav::Found", {"game"}) ==
           std::vector<std::string>{"game::nav::Found", "nav::Found"}));
    CHECK((lookupCandidates("::Found", {"game"}) ==
           std::vector<std::string>{"Found"}));
    CHECK((lookupCandidates("Found", {}) == std::vector<std::string>{"Found"}));
    // A nested namespace's parts are each a scope.
    CHECK((lookupCandidates("Found", {"a::b"}) ==
           std::vector<std::string>{"a::b::Found", "a::Found", "Found"}));
    CHECK((lookupCandidates("Found", {"game", "a::inline b"}) ==
           std::vector<std::string>{
               "game::a::b::Found", "game::a::Found", "game::Found", "Found"}));
  }

  TEST("a virtual event base should be read as a base, its ancestors each "
       "once")
  {
    const ParseResult parsed = parseHeader(
        "struct [[sfs::event_news]] HitEvent {};\n"
        "struct [[sfs::event_news]] FireEvent : virtual HitEvent {};\n"
        "struct [[sfs::event_news]] IceEvent : virtual public HitEvent {};\n"
        "struct [[sfs::event_news]] SteamEvent : FireEvent, IceEvent {};",
        "Events.h");
    CHECK(parsed.events.size() == 4u);
    CHECK(parsed.events.size() == 4u &&
          (parsed.events[1].bases ==
           std::vector<EventBase>{{"HitEvent", true}}) &&
          (parsed.events[3].bases ==
           std::vector<EventBase>{{"FireEvent", false}, {"IceEvent", false}}));
    std::vector<Diagnostic> problems;
    const std::string traits =
        generateEventTraits(parsed.events, parsed.plainTypes, problems);
    CHECK(problems.empty());
    CHECK(traits.find("struct EventTraits<::SteamEvent>\n{\n"
                      "  static constexpr EventKind kind = EventKind::News;\n"
                      "  using Ancestors = TypeList<::FireEvent, ::IceEvent, "
                      "::HitEvent>;\n") != std::string::npos);
  }

  TEST("a script type's event handle members should be skipped without a "
       "field-type warning")
  {
    // Unqualified where SFS's names are visible, and through an alias.
    const ParseResult open = parseRun(R"(
      using namespace sfs;
      using Moves = EventConsumer<Moved>;
      class Mover : public System
      {
      public:
        EventConsumer<Moved> moved;
        std::vector<Responder<PathRequest>> working;
        Moves aliased;
        MyResponder<Thing> other;
      };
    )",
                                      "Mover.h");
    CHECK(open.type && open.type->fields.empty());
    CHECK(ofRule(open, RuleId::FieldType).size() == 1u);
    CHECK(hasRule(open, RuleId::FieldType, "MyResponder"));
    // A typedef, and a name brought in with `using sfs::X;`; without either,
    // an unqualified Responder may be anyone's, so it's warned about.
    const ParseResult named = parseRun(R"(
      typedef sfs::EventConsumer<Moved> Moves;
      using sfs::EventRequester;
      class Mover : public sfs::System
      {
      public:
        Moves moved;
        EventRequester<PathRequest> paths;
        Responder<PathRequest> notSfs;
      };
    )",
                                       "Mover.h");
    CHECK(ofRule(named, RuleId::FieldType).size() == 1u);
    CHECK(hasRule(named, RuleId::FieldType, "Responder<PathRequest>"));
    const ParseResult result = parseRun(R"(
      class Mover : public sfs::System
      {
      public:
        sfs::EventConsumer<Moved> moved;
        sfs::EventRequester<PathRequest> paths;
        sfs::EventBroadcast<Moved> news;
        std::vector<sfs::Responder<PathRequest>> working;
        Thing other;
      };
    )",
                                        "Mover.h");
    CHECK(result.type && result.type->fields.empty());
    CHECK(ofRule(result, RuleId::FieldType).size() == 1u);
    CHECK(hasRule(result, RuleId::FieldType, "Thing"));
  }

  TEST("a request's roles should be traits, absent ones void")
  {
    const ParseResult parsed = parseHeader(
        "struct [[sfs::event_response]] PathFound {};\n"
        "struct [[sfs::event_response]] PathFailed {};\n"
        "struct [[sfs::event_request(PathFound)]] Simple {};\n"
        "struct [[sfs::event_request(PathFound, failure = PathFailed)]] "
        "WithFailure {};\n",
        "Paths.h");
    CHECK(parsed.diagnostics.empty());
    CHECK(parsed.events.size() == 4u &&
          parsed.events[3].success == "PathFound" &&
          parsed.events[3].progress.empty() &&
          parsed.events[3].failure == "PathFailed");
    std::vector<Diagnostic> problems;
    const std::string traits =
        generateEventTraits(parsed.events, parsed.plainTypes, problems);
    CHECK(problems.empty());
    CHECK(traits.find("struct EventTraits<::Simple>\n{\n"
                      "  static constexpr EventKind kind = "
                      "EventKind::Request;\n"
                      "  using Success = ::PathFound;\n"
                      "  using Progress = void;\n"
                      "  using Failure = void;\n"
                      "  using Ancestors = TypeList<>;\n};\n") !=
          std::string::npos);
    CHECK(traits.find("  using Success = ::PathFound;\n"
                      "  using Progress = void;\n"
                      "  using Failure = ::PathFailed;\n") !=
          std::string::npos);
  }

  TEST("a request's malformed roles should be event-declaration errors")
  {
    const auto problem = [](std::string_view roles)
    {
      const ParseResult parsed =
          parseHeader("struct [[sfs::event_response]] Found {};\n"
                      "struct [[sfs::event_response]] Failed {};\n"
                      "struct [[sfs::event_request" +
                          std::string(roles) + "]] Ask {};\n",
                      "Ask.h");
      std::vector<Diagnostic> found = parsed.diagnostics;
      generateEventTraits(parsed.events, parsed.plainTypes, found);
      std::string messages;

      for (const Diagnostic& d : found)
      {
        CHECK(d.rule == RuleId::EventDeclaration);
        messages += d.message + "\n";
      }

      return messages;
    };
    const std::string form = " Write [[sfs::event_request(Success, progress "
                             "= Progress, failure = Failure)]].\n";
    CHECK(problem("()") ==
          "A request names its success response first." + form);
    CHECK(problem("(failure = Failed)") ==
          "A request names its success response first, before failure = "
          "Failed." +
              form);
    CHECK(problem("(Found, Failed)") ==
          "A request has one success response, named first; Failed needs a "
          "role (progress = or failure =)." +
              form);
    CHECK(problem("(Found, progres = Failed)") ==
          "A request has no role progres; its roles are progress and "
          "failure. Use progress if that's what you meant." +
              form);
    CHECK(problem("(Found, failure = Failed, failure = Found)") ==
          "The request names its failure response twice. Name each role "
          "once." +
              form);
    CHECK(problem("(Found, failure = 3)") ==
          "A request's arguments are its success response type, then roles "
          "written role = Type, but failure = 3 is neither." +
              form);
    CHECK(problem("(success = Found)") ==
          "A request's success response is written bare, first: (Found, "
          "...), not success = Found." +
              form);
    CHECK(problem("(Found, fail = Failed)") ==
          "A request has no role fail; its roles are progress and failure. "
          "Use failure if that's what you meant." +
              form);

    for (const std::string_view broken :
         {"(Found, failure = )", "(Found, failure: Failed)", "(Found,)"})
      CHECK(problem(broken) ==
            "A request's arguments are its success response type, then roles "
            "written role = Type, but " +
                std::string(broken) + " isn't that." + form);

    CHECK(problem("(Found, failure = Found)") ==
          "Ask names Found as its success and its failure response, but a "
          "type plays one role in a request. Give each role a type of its "
          "own.\n");
    // Either order, and one type in roles of two requests, are fine.
    CHECK(problem("(Found, failure = Failed, progress = Other)").empty());
    const ParseResult two =
        parseHeader("struct [[sfs::event_response]] Found {};\n"
                    "struct [[sfs::event_request(Found)]] AskA {};\n"
                    "struct [[sfs::event_request(Found)]] AskB {};\n",
                    "Asks.h");
    std::vector<Diagnostic> none;
    generateEventTraits(two.events, two.plainTypes, none);
    CHECK(two.diagnostics.empty() && none.empty());
  }

  TEST("a request in a nested namespace should find a response in an outer "
       "one")
  {
    const ParseResult parsed = parseHeader(
        "namespace game { struct [[sfs::event_response]] Upper {}; }\n"
        "namespace game::nav { struct [[sfs::event_request(Upper)]] "
        "AskUpper {}; }\n",
        "Nested.h");
    std::vector<Diagnostic> problems;
    const std::string traits =
        generateEventTraits(parsed.events, parsed.plainTypes, problems);
    CHECK(problems.empty());
    CHECK(traits.find("using Success = ::game::Upper;") != std::string::npos);
  }

  TEST("a request's responses should be looked up through namespace "
       "aliases, using-declarations and using-directives")
  {
    const std::string header = R"(
namespace a::b
{
struct [[sfs::event_response]] Mid { int m = 0; };
struct [[sfs::event_response]] Other { int o = 0; };
}
namespace ab = a::b;
struct [[sfs::event_request(ab::Mid)]] AskAlias { int g = 0; };
namespace q
{
using a::b::Mid;
struct [[sfs::event_request(Mid)]] AskUsingDecl { int g = 0; };
}
namespace r
{
using namespace a::b;
struct [[sfs::event_request(Other)]] AskUsingDir { int g = 0; };
}
using namespace sfs;
struct [[sfs::event_request(sfs::EngineResponse)]] AskEngine { int g = 0; };
)";
    const ParseResult parsed = parseHeader(header, "Asks.h");
    std::vector<Diagnostic> problems = parsed.diagnostics;
    const std::string traits =
        generateEventTraits(parsed.events, parsed.plainTypes, problems);
    CHECK(problems.empty());

    for (const Diagnostic& d : problems)
      std::fprintf(stderr, "%s\n", d.message.c_str());

    const auto successOf = [&](std::string_view request)
    {
      const std::size_t at =
          traits.find("EventTraits<::" + std::string(request) + ">");
      const std::size_t from = traits.find("Success = ", at);
      return at == std::string::npos
                 ? std::string()
                 : traits.substr(from, traits.find(';', from) - from);
    };
    CHECK(successOf("AskAlias") == "Success = ::a::b::Mid");
    CHECK(successOf("q::AskUsingDecl") == "Success = ::a::b::Mid");
    CHECK(successOf("r::AskUsingDir") == "Success = ::a::b::Other");
    CHECK(successOf("AskEngine") == "Success = ::sfs::EngineResponse");

    // The traits compile against the engine's header, forced in before the
    // declarations as a build does, and name the real types.
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "sfsCodegenTraitsCompile";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "Asks.cpp")
        << header.substr(0, header.find("using namespace sfs;")) +
               "#include <type_traits>\n"
               "template <typename R, typename A>\n"
               "constexpr bool succeeds = std::is_same_v<\n"
               "    typename sfs::detail::EventTraits<R>::Success, A>;\n"
               "static_assert(succeeds<AskAlias, a::b::Mid>);\n"
               "static_assert(succeeds<q::AskUsingDecl, a::b::Mid>);\n"
               "static_assert(succeeds<r::AskUsingDir, a::b::Other>);\n";
    // Without the engine-type request, which needs the engine's types.
    std::ofstream(dir / "traits.h")
        << traits.substr(0,
                         traits.find("template <>\nstruct "
                                     "EventTraits<::AskEngine>")) +
               "} // namespace sfs::detail\n";
    // The build's own compiler checks the syntax: cl.exe takes its own flags
    // and prints its errors to stdout.
#if defined(_MSC_VER)
    const std::string command =
        "\"" SFS_CXX_COMPILER
        "\" /nologo /std:c++latest /Zs /EHsc /I\"" SFS_ENGINE_INCLUDE_DIR
        "\" /FI\"" +
        (dir / "traits.h").string() + "\" \"" + (dir / "Asks.cpp").string() +
        "\" > \"" + (dir / "errors.txt").string() + "\"";
#else
    const std::string command =
        "\"" SFS_CXX_COMPILER "\" -std=c++23 -fsyntax-only "
        "-Wno-attributes -I\"" SFS_ENGINE_INCLUDE_DIR "\" -include \"" +
        (dir / "traits.h").string() + "\" \"" + (dir / "Asks.cpp").string() +
        "\" 2> \"" + (dir / "errors.txt").string() + "\"";
#endif
    const int status = testing::runCommand(command);
    CHECK(status == 0);

    if (status != 0)
      std::fprintf(stderr, "%s\n", readText(dir / "errors.txt").c_str());

    std::filesystem::remove_all(dir);
  }

  TEST("a request's response named through a using name no scanned header "
       "declares should be an event-declaration error")
  {
    const auto problemsOf = [](std::string_view header)
    {
      const ParseResult parsed = parseHeader(header, "Asks.h");
      std::vector<Diagnostic> problems;
      generateEventTraits(parsed.events, parsed.plainTypes, problems);
      return problems;
    };
    const auto declared =
        problemsOf("namespace q { using a::b::Missing; struct "
                   "[[sfs::event_request(Missing)]] AskMissing {}; }\n");
    CHECK(declared.size() == 1u &&
          declared[0].rule == RuleId::EventDeclaration &&
          declared[0].message ==
              "AskMissing lists Missing, which a using-declaration, alias or "
              "using-directive names but no scanned header declares, so its "
              "traits can't name it. Write its full name, with its "
              "namespaces.");
    CHECK(problemsOf("namespace ab = a::b;\nstruct "
                     "[[sfs::event_request(ab::Missing)]] AskAlias {};\n")
              .size() == 1u);
    CHECK(problemsOf("namespace r { using namespace a; struct "
                     "[[sfs::event_request(Missing)]] AskDir {}; }\n")
              .size() == 1u);
    // Qualified, or with no using names, it's left to the compiler.
    CHECK(problemsOf("namespace r { using namespace a; struct "
                     "[[sfs::event_request(sfs::Missing)]] AskDir {}; }\n")
              .empty());
    CHECK(
        problemsOf("struct [[sfs::event_request(Missing)]] Ask {};\n").empty());
  }

  TEST("event traits should resolve responses and bases across headers, and "
       "take one type declared twice alike as one")
  {
    const ParseResult responses = parseHeader(
        "namespace game { struct [[sfs::event_response]] DoneResponse {}; "
        "struct [[sfs::event_news]] PingEvent {}; }",
        "Responses.h");
    const ParseResult requests = parseHeader(
        "namespace game { struct [[sfs::event_request(DoneResponse)]] "
        "WorkRequest {}; struct [[sfs::event_news]] PingEvent {}; "
        "struct [[sfs::event_news]] LoudPingEvent : PingEvent {}; }",
        "Requests.h");
    std::vector<EventModel> events = responses.events;
    events.insert(events.end(), requests.events.begin(), requests.events.end());
    std::vector<Diagnostic> problems;
    const std::string traits = generateEventTraits(events, {}, problems);
    CHECK(problems.empty());
    CHECK(traits.find("using Success = ::game::DoneResponse;") !=
          std::string::npos);
    CHECK(traits.find("using Ancestors = TypeList<::game::PingEvent>;") !=
          std::string::npos);
    std::size_t pings = 0;

    for (std::size_t at = traits.find("EventTraits<::game::PingEvent>");
         at != std::string::npos;
         at = traits.find("EventTraits<::game::PingEvent>", at + 1))
      ++pings;

    CHECK(pings == 1u);
  }

  TEST("event-declaration should be an error for each badly declared event")
  {
    // The event-declaration messages for `sources`, each a header of its own,
    // from parsing them and writing their traits. Other rules' are left out.
    const auto errors = [](std::initializer_list<std::string_view> sources)
    {
      std::vector<EventModel> events;
      std::vector<std::string> plainTypes;
      std::vector<Diagnostic> found;
      int n = 0;

      for (const std::string_view source : sources)
      {
        ParseResult result =
            parseHeader(source, "Events" + std::to_string(n++) + ".h");
        events.insert(events.end(), result.events.begin(), result.events.end());
        plainTypes.insert(plainTypes.end(),
                          result.plainTypes.begin(),
                          result.plainTypes.end());
        found.insert(
            found.end(), result.diagnostics.begin(), result.diagnostics.end());
      }

      generateEventTraits(events, plainTypes, found);
      std::vector<std::string> messages;

      for (const Diagnostic& d : found)
        if (d.rule == RuleId::EventDeclaration)
        {
          CHECK(severityOf(d) == Severity::Error);
          messages.push_back(d.message);
        }

      return messages;
    };
    const auto says =
        [](const std::vector<std::string>& messages, std::string_view text)
    {
      const bool found =
          messages.size() == 1u && messages[0].find(text) != std::string::npos;

      if (!found)
        std::fprintf(stderr,
                     "expected one message with: %s\n",
                     std::string(text).c_str());

      return found;
    };
    CHECK(says(errors({"struct [[sfs::event_news, sfs::event_response]] Twice "
                       "{};"}),
               "A type takes one event attribute, so this one is a second."));
    // tree-sitter's C++ grammar can't read an attribute on an enum, so only
    // a union is checked.
    CHECK(says(errors({"union [[sfs::event_news]] Value { int a; float b; };"}),
               "An event attribute goes on a struct, not a union."));
    CHECK(says(errors({"struct [[sfs::component]] Holder { "
                       "[[sfs::event_news]] int a = 0; };"}),
               "The attribute [[sfs::event_news]] goes on a struct, not a "
               "field."));
    const std::string_view scope = "An event is a named struct at namespace "
                                   "scope";
    CHECK(says(errors({"struct Outer { struct [[sfs::event_news]] InnerEvent "
                       "{}; int a = 0; };"}),
               scope));
    CHECK(says(errors({"void spawn() { struct [[sfs::event_news]] LocalEvent "
                       "{}; }"}),
               scope));
    CHECK(says(errors({"template <typename T> struct [[sfs::event_news]] "
                       "BoxEvent { T value; };"}),
               scope));
    CHECK(says(
        errors({"struct [[sfs::event_news]] { int a; } unnamed;"}), scope));
    CHECK(says(errors({"struct Plain {};\nstruct "
                       "[[sfs::event_request(Plain)]] AskRequest {};"}),
               "AskRequest names Plain as its success response, but Plain "
               "isn't marked [[sfs::event_response]]. A request's roles name "
               "only response types: mark it."));
    CHECK(says(errors({"struct [[sfs::event_news]] HitEvent {};",
                       "struct [[sfs::event_request(HitEvent)]] AskRequest "
                       "{};"}),
               "AskRequest names HitEvent as its success response, but "
               "HitEvent isn't marked [[sfs::event_response]]."));
    CHECK(says(errors({"struct [[sfs::event_news]] HitEvent {};\n"
                       "struct [[sfs::event_entity_news]] AimedEvent : "
                       "HitEvent {};"}),
               "AimedEvent is [[sfs::event_entity_news]] but derives from "
               "HitEvent, which is [[sfs::event_news]]. An event is the kind "
               "its event bases are."));
    CHECK(says(errors({"struct [[sfs::event_response]] DoneResponse {};\n"
                       "struct [[sfs::event_request(DoneResponse)]] "
                       "BaseRequest {};\n"
                       "struct [[sfs::event_request(DoneResponse)]] "
                       "MoreRequest : BaseRequest {};"}),
               "MoreRequest derives from BaseRequest, but requests and "
               "responses take no part in event families. Give MoreRequest "
               "the fields itself."));
    CHECK(says(errors({"struct [[sfs::event_response]] DoneResponse {};\n"
                       "struct [[sfs::event_news]] DoneEvent : DoneResponse "
                       "{};"}),
               "DoneEvent derives from DoneResponse, but requests and "
               "responses take no part in event families."));
    CHECK(says(errors({"namespace game { struct [[sfs::event_news]] PingEvent "
                       "{}; }",
                       "namespace game { struct [[sfs::event_entity_news]] "
                       "PingEvent {}; }"}),
               "The event game::PingEvent is declared twice, differently. "
               "Give each its own name."));
    CHECK(says(errors({"inline namespace v1 { struct [[sfs::event_news]] "
                       "PingEvent {}; }"}),
               "The event PingEvent is in an inline namespace, which its "
               "traits can't name. Declare it in a plain namespace."));
    CHECK(says(errors({"namespace game::inline v2 { struct "
                       "[[sfs::event_news]] PingEvent {}; }"}),
               "is in an inline namespace"));
    CHECK(says(errors({"struct [[sfs::event_news]] HitEvent {};\n"
                       "struct [[sfs::event_news]] FireEvent : HitEvent {};\n"
                       "struct [[sfs::event_news]] IceEvent : HitEvent {};\n"
                       "struct [[sfs::event_news]] SteamEvent : FireEvent, "
                       "IceEvent {};"}),
               "SteamEvent reaches the event base HitEvent twice, through two "
               "of its bases, so it can't be sent as one HitEvent. Derive "
               "from HitEvent along one path only, or as a virtual base on "
               "every path."));
    // Reached as a virtual base on every path, there's one HitEvent; a
    // plain base beside a virtual one makes two.
    CHECK(errors({"struct [[sfs::event_news]] HitEvent {};\n"
                  "struct [[sfs::event_news]] FireEvent : virtual HitEvent "
                  "{};\n"
                  "struct [[sfs::event_news]] IceEvent : public virtual "
                  "HitEvent {};\n"
                  "struct [[sfs::event_news]] SteamEvent : FireEvent, "
                  "IceEvent {};"})
              .empty());
    CHECK(says(errors({"struct [[sfs::event_news]] HitEvent {};\n"
                       "struct [[sfs::event_news]] FireEvent : virtual "
                       "HitEvent {};\n"
                       "struct [[sfs::event_news]] TwiceEvent : FireEvent, "
                       "HitEvent {};"}),
               "TwiceEvent reaches the event base HitEvent twice"));
    // A cycle of bases is reported on each of its events, as a cycle.
    const std::vector<std::string> loop =
        errors({"struct [[sfs::event_news]] LoopA : LoopB {};\n"
                "struct [[sfs::event_news]] LoopB : LoopA {};"});
    CHECK(loop.size() == 2u);
    CHECK(loop.size() == 2u &&
          loop[0] == "LoopA derives from itself through its event bases, "
                     "which C++ doesn't allow. Remove the base that closes "
                     "the loop." &&
          loop[1].starts_with("LoopB derives from itself"));
    CHECK(says(errors({"struct [[sfs::event_news]] Self : Self {};"}),
               "Self derives from itself through its event bases"));
    // Fine: a response the scanned headers don't know, a plain base.
    CHECK(errors({"struct [[sfs::event_request(EngineResponse)]] AskRequest "
                  "{};\nstruct Fields { int a; };\n"
                  "struct [[sfs::event_news]] FieldsEvent : Fields {};"})
              .empty());
  }

  TEST("nested and template [[sfs::component]] types should warn, not register")
  {
    const ParseResult result = parseHeader(R"(
      struct [[sfs::component]] Outer
      {
        struct [[sfs::component]] Inner {};
        int a = 0;
      };
      template <typename T> struct [[sfs::component]] Box { T value; };
      void make() { struct [[sfs::component]] Local {}; }
    )",
                                           "Outer.h");
    CHECK(result.type && result.type->name == "Outer");
    CHECK(result.components.empty());
    CHECK(
        hasDiagnostic(result, Severity::Warning, "component Inner is nested"));
    CHECK(hasDiagnostic(result, Severity::Warning, "component Box is nested"));
    CHECK(
        hasDiagnostic(result, Severity::Warning, "component Local is nested"));
  }

  TEST("a [[sfs::component]] type should derive from another component or "
       "from nothing")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::component]] Door {};\n"
                    "struct [[sfs::component]] SlidingDoor : Door {};\n"
                    "struct [[sfs::component]] Bad : sfs::ScriptableObject {};",
                    "Doors.h");
    CHECK(hasDiagnostic(result,
                        Severity::Error,
                        "A component derives from another component or from "
                        "nothing, but Bad derives from sfs::ScriptableObject"));
    CHECK(!hasDiagnostic(result, Severity::Error, "SlidingDoor derives from"));
    CHECK(result.components.size() == 2);
  }

  TEST("a component that derives from another may refer to entities")
  {
    const ParseResult result = parseHeader(
        "struct [[sfs::component]] SlidingDoor : Door { sfs::Entity rail; };",
        "SlidingDoor.h");
    CHECK(result.diagnostics.empty());
    CHECK(result.type && findField(*result.type, "rail") != nullptr);
  }

  TEST("[[sfs::scene_data]] should mark scene data, the file's type or another")
  {
    const ParseResult result = parseHeader(R"(
      namespace game {
      struct [[sfs::scene_data]] Scoreboard { int home = 0; };
      class [[sfs::scene_data]] Rules { public: float speed = 1.0f; };
      struct [[sfs::scene_data]] Ready {};
      struct [[sfs::tag]] Player {};
      }
    )",
                                           "Scoreboard.h");
    CHECK(result.diagnostics.empty());
    CHECK(result.type && result.type->name == "Scoreboard" &&
          result.type->kind == TypeKind::SceneData);
    CHECK(findField(*result.type, "home") != nullptr);
    CHECK(result.components.size() == 3);
    CHECK(result.components[0].name == "Rules" &&
          result.components[0].kind == TypeKind::SceneData &&
          result.components[0].classKey == "class");
    CHECK(result.components[1].name == "Ready" &&
          result.components[1].kind == TypeKind::SceneData);
    CHECK(result.components[2].name == "Player" &&
          result.components[2].kind == TypeKind::Component);

    GeneratorOptions options;
    options.module = "game";
    options.function = "game::registerTypes";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(code.find("TypeInfo type = sceneDataType<game::Scoreboard>(") !=
          std::string::npos);
  }

  TEST("[[sfs::scene_data]] anywhere but on a plain named type should be an "
       "error")
  {
    const ParseResult onEvent = parseHeader(
        "struct [[sfs::scene_data, sfs::event_news]] Scored { int points; };",
        "Scored.h");
    CHECK(hasDiagnostic(onEvent,
                        Severity::Error,
                        "The event Scored can't be [[sfs::scene_data]] too"));
    CHECK(!onEvent.type.has_value() && onEvent.components.empty());

    const ParseResult onComponent = parseHeader(
        "struct [[sfs::component, sfs::scene_data]] Score { int points; };",
        "Board.h");
    CHECK(hasDiagnostic(onComponent,
                        Severity::Error,
                        "Score can't be both [[sfs::scene_data]] and "
                        "[[sfs::component]]"));
    CHECK(onComponent.components.empty());

    const ParseResult onSystem =
        parseHeader("struct [[sfs::scene_data]] ScoreSystem : sfs::System {};",
                    "ScoreSystem.h");
    CHECK(hasDiagnostic(onSystem,
                        Severity::Error,
                        "ScoreSystem derives from sfs::System, but scene data "
                        "is a plain type with no base"));
    CHECK(!onSystem.type.has_value());

    const ParseResult onDerived = parseHeader(
        "struct [[sfs::scene_data]] Bonus : Other { int points = 0; };",
        "Board.h");
    CHECK(hasDiagnostic(onDerived,
                        Severity::Error,
                        "Bonus derives from Other, but scene data"));
    CHECK(onDerived.components.empty());

    const ParseResult nested = parseHeader(R"(
      struct Outer { struct [[sfs::scene_data]] Inner {}; int a = 0; };
      template <typename T> struct [[sfs::scene_data]] Box { T value; };
      struct [[sfs::scene_data]] { int a = 0; } unnamed;
    )",
                                           "Outer.h");
    CHECK(nested.components.empty());
    CHECK(hasDiagnostic(nested,
                        Severity::Error,
                        "The scene data type Inner is nested, a template"));
    CHECK(hasDiagnostic(nested,
                        Severity::Error,
                        "The scene data type Box is nested, a template"));
    CHECK(hasDiagnostic(nested,
                        Severity::Error,
                        "An unnamed type can't be [[sfs::scene_data]]"));

    const ParseResult onField =
        parseHeader("struct [[sfs::component]] Score { [[sfs::scene_data]] int "
                    "points = 0; };",
                    "Score.h");
    CHECK(hasDiagnostic(onField, Severity::Warning, "sfs::scene_data"));

    const ParseResult withArguments =
        parseHeader("struct [[sfs::scene_data(2)]] Score {};", "Score.h");
    CHECK(hasDiagnostic(withArguments, Severity::Warning, "sfs::scene_data"));
  }

  TEST("scene data traits should mark each type once, after declaring it")
  {
    const ParseResult parsed = parseHeader(R"(
      namespace game {
      struct [[sfs::scene_data]] Scoreboard { int home = 0; };
      class [[sfs::scene_data]] Rules { public: float speed = 1.0f; };
      struct [[sfs::tag]] Player {};
      }
      namespace { struct [[sfs::scene_data]] Local {}; }
    )",
                                           "Scoreboard.h");
    CHECK(parsed.diagnostics.empty());
    std::vector<TypeModel> types = parsed.components;
    types.push_back(*parsed.type);
    types.push_back(*parsed.type);
    const std::string traits = generateSceneDataTraits(types);
    const auto has = [&](std::string_view text)
    {
      const bool found = traits.find(text) != std::string::npos;

      if (!found)
        std::fprintf(
            stderr, "the traits lack:\n%s\n", std::string(text).c_str());

      return found;
    };
    CHECK(has("#include <engine/core/ecs/sceneData.h>\n"));
    CHECK(has("namespace game { struct Scoreboard; }\n"));
    CHECK(has("namespace game { class Rules; }\n"));
    CHECK(has("namespace { struct Local; }\n"));
    CHECK(has("template <>\nstruct SceneDataTraits<::game::Scoreboard>\n{\n"
              "  static constexpr bool MARKED = true;\n};\n"));
    CHECK(has("struct SceneDataTraits<::game::Rules>\n"));
    CHECK(has("struct SceneDataTraits<::Local>\n"));
    CHECK(traits.find("Player") == std::string::npos);
    CHECK(traits.find("SceneDataTraits<::game::Scoreboard>") ==
          traits.rfind("SceneDataTraits<::game::Scoreboard>"));
    // None marked: nothing at all.
    CHECK(generateSceneDataTraits({}).empty());
    CHECK(generateSceneDataTraits({parsed.components[1]}).empty());
  }

  TEST("[[sfs::relationship]] should read its options in any order")
  {
    const ParseResult parsed = parseHeader(R"(
      namespace game {
      struct [[sfs::relationship(hidden, on_delete_target = delete,
                                 one_to_one)]] FiredBy {};
      struct [[sfs::relationship]] MemberOf { int rank = 0; };
      struct [[sfs::relationship(on_delete_target = remove)]] Near {};
      }
    )",
                                           "FiredBy.h");
    CHECK(parsed.diagnostics.empty());
    CHECK(parsed.type && parsed.type->relation.marked);
    CHECK(parsed.type->relation.deleteSources);
    CHECK(parsed.type->relation.oneToOne);
    CHECK(parsed.type->relation.hidden);
    CHECK(parsed.type->kind == TypeKind::Component);
    CHECK(parsed.components.size() == 2u);
    const RelationModel& member = parsed.components[0].relation;
    CHECK(member.marked && !member.deleteSources && !member.oneToOne &&
          !member.hidden);
    CHECK(parsed.components[0].fields.size() == 1u);
    CHECK(parsed.components[1].relation.marked);
    CHECK(!parsed.components[1].relation.deleteSources);
  }

  TEST("a misdeclared [[sfs::relationship]] should be an error")
  {
    const auto errs = [](std::string_view source, std::string_view says)
    {
      const ParseResult result = parseHeader(source, "Link.h");
      return hasDiagnostic(result, Severity::Error, says);
    };
    CHECK(errs("struct [[sfs::relationship(one_too_one)]] Link {};",
               "Use one_to_one if that's what you meant."));
    CHECK(errs("struct [[sfs::relationship(on_delete_target = keep)]] Link {};",
               "on_delete_target is remove"));
    CHECK(errs("struct [[sfs::relationship(hidden, hidden)]] Link {};",
               "names its option hidden twice"));
    CHECK(errs(
        "struct [[sfs::relationship(hidden = 1)]] Link {};", "takes no value"));
    CHECK(errs("struct [[sfs::relationship, sfs::scene_data]] Link {};",
               "both [[sfs::scene_data]] and [[sfs::relationship]]"));
    CHECK(errs("struct [[sfs::relationship, sfs::event_news]] Link {};",
               "can't be a [[sfs::relationship]] too"));
    CHECK(errs("struct [[sfs::relationship]] Link : Base {};",
               "a relationship is a plain component"));
    CHECK(errs("struct [[sfs::relationship]] [[sfs::relationship(hidden)]] "
               "Link {};",
               "A type takes one [[sfs::relationship]]"));
    CHECK(errs("struct Outer { struct [[sfs::relationship]] Inner {}; };",
               "The relationship Inner is nested"));
    CHECK(errs("inline namespace v1 { struct [[sfs::relationship]] Link {}; }",
               "in an inline namespace"));
    CHECK(errs("struct [[sfs::relationship]] {} link;",
               "An unnamed type can't be [[sfs::relationship]]"));

    const ParseResult empty =
        parseHeader("struct [[sfs::relationship()]] Link {};", "Link.h");
    CHECK(empty.diagnostics.empty());
    CHECK(empty.type && empty.type->relation.marked);
  }

  TEST("relationship traits should give each type its options, once")
  {
    const ParseResult parsed = parseHeader(R"(
      namespace game {
      struct [[sfs::relationship(one_to_one, on_delete_target = delete)]]
      MountedOn {};
      struct [[sfs::relationship(hidden)]] MemberOf { int rank = 0; };
      struct [[sfs::tag]] Player {};
      }
    )",
                                           "MountedOn.h");
    CHECK(parsed.diagnostics.empty());
    std::vector<TypeModel> types = parsed.components;
    types.push_back(*parsed.type);
    types.push_back(*parsed.type);
    const std::string traits = generateRelationTraits(types);
    const auto has = [&](std::string_view text)
    {
      const bool found = traits.find(text) != std::string::npos;

      if (!found)
        std::fprintf(
            stderr, "the traits lack:\n%s\n", std::string(text).c_str());

      return found;
    };
    CHECK(has("#include <engine/core/ecs/relationTraits.h>\n"));
    CHECK(has("namespace game { struct MountedOn; }\n"));
    CHECK(has("template <>\nstruct RelationTraits<::game::MountedOn>\n{\n"
              "  static constexpr bool MARKED = true;\n"
              "  static constexpr OnDeleteTarget ON_DELETE_TARGET = "
              "OnDeleteTarget::Delete;\n"
              "  static constexpr bool ONE_TO_ONE = true;\n"
              "  static constexpr bool HIDDEN = false;\n};\n"));
    CHECK(has("struct RelationTraits<::game::MemberOf>\n{\n"
              "  static constexpr bool MARKED = true;\n"
              "  static constexpr OnDeleteTarget ON_DELETE_TARGET = "
              "OnDeleteTarget::Remove;\n"
              "  static constexpr bool ONE_TO_ONE = false;\n"
              "  static constexpr bool HIDDEN = true;\n};\n"));
    CHECK(traits.find("Player") == std::string::npos);
    CHECK(traits.find("RelationTraits<::game::MountedOn>") ==
          traits.rfind("RelationTraits<::game::MountedOn>"));
    CHECK(generateRelationTraits({}).empty());
  }

  TEST("an unknown [[sfs::...]] attribute on a type should warn")
  {
    const ParseResult result =
        parseHeader("struct [[sfs::compnent]] Body {};", "Body.h");
    CHECK(hasDiagnostic(
        result, Severity::Warning, "There is no attribute [[sfs::compnent]]."));
  }

  TEST("two types of one name should be an error, in a header or across them")
  {
    const ParseResult inOne = parseHeader(R"(
      namespace a { struct [[sfs::component]] Body {}; }
      namespace b { struct [[sfs::component]] Body {}; }
    )",
                                          "Parts.h");
    CHECK(inOne.components.size() == 1);
    CHECK(hasDiagnostic(
        inOne, Severity::Error, "More than one type is named Body"));

    const ParseResult first =
        parseHeader("struct [[sfs::tag]] Body {};", "/p/Body.h");
    const ParseResult second =
        parseHeader("struct [[sfs::component]] Body {};", "/p/Parts.h");
    const std::vector<Diagnostic> clash =
        checkNames({*first.type, second.components[0]});
    CHECK(clash.size() == 1);
    CHECK(severityOf(clash[0]) == Severity::Error);
    CHECK(clash[0].file == std::filesystem::path("/p/Parts.h"));
    CHECK(clash[0].message.find("/p/Body.h") != std::string::npos);
    CHECK(checkNames({*first.type}).empty());
  }

  TEST("a header's several types should be included once, the file's first")
  {
    const ParseResult result = parseHeader(R"(
      struct [[sfs::component]] TipBody {};
      struct [[sfs::component]] Tipper { float angle = 0.0f; };
    )",
                                           "/project/scripts/Tipper.h");
    std::vector<TypeModel> types{*result.type};
    types.insert(
        types.end(), result.components.begin(), result.components.end());
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    options.includeRoot = "/project/scripts";
    const std::string code = generateRegistration(types, options);
    const std::size_t include = code.find("#include \"Tipper.h\"");
    CHECK(include != std::string::npos);
    CHECK(code.find("#include \"Tipper.h\"", include + 1) == std::string::npos);
    const std::size_t tipper = code.find("componentType<Tipper>");
    const std::size_t body = code.find(
        "componentType<TipBody>(\"TipBody\", \"Tip Body\", \"game\")");
    CHECK(tipper != std::string::npos && body != std::string::npos &&
          tipper < body);
  }

  TEST("a single-type header's generated code should be unchanged")
  {
    const ParseResult result = parseHeader(
        "struct [[sfs::component]] Health { int hp = 3; };", "/s/Health.h");
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    options.includeRoot = "/s";
    const std::string code = generateRegistration({*result.type}, options);
    const std::string expected =
        "// Generated by sfs-codegen -- do not edit.\n"
        "#include \"engine/core/reflection/reflection.h\"\n"
        "#include \"engine/core/reflection/registration.h\"\n\n"
        "\n"
        "#include \"Health.h\"\n"
        "\n#include <cstdint>\n";
    CHECK(code.starts_with(expected));
  }

  TEST("entity fields should be the Entity and EntityList kinds")
  {
    const ParseResult result = parseRun(
        "namespace game { struct [[sfs::component]] Rig { sfs::Entity arm; "
        "std::vector<sfs::Entity> blades; Entity bare; "
        "std::vector<Entity> bareList; std::array<sfs::Entity, 2> pair; "
        "[[sfs::hide]] sfs::Entity hidden; }; }",
        "Rig.h");
    CHECK(result.type->fields.size() == 2u);
    CHECK(findField(*result.type, "arm")->kind == "Entity");
    CHECK(findField(*result.type, "blades")->kind == "EntityList");
    // `Entity` alone is sfs::Entity only inside namespace sfs.
    CHECK(findField(*result.type, "bare") == nullptr);
    CHECK(findField(*result.type, "bareList") == nullptr);
    CHECK(findField(*result.type, "pair") == nullptr);
    CHECK(hasDiagnostic(result,
                        Severity::Warning,
                        "The field pair is an array of entity references"));

    const ParseResult engine = parseHeader(
        "namespace sfs { struct [[sfs::component]] Follow { Entity target; "
        "std::vector<Entity> also; }; }",
        "Follow.h");
    CHECK(engine.type->fields.size() == 2u);
    CHECK(engine.type->fields[0].kind == "Entity");
    CHECK(engine.type->fields[1].kind == "EntityList");
    CHECK(engine.diagnostics.empty());

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(code.find("decltype(std::declval<game::Rig&>().arm)>, "
                    "sfs::Entity>") != std::string::npos);
    CHECK(code.find("decltype(std::declval<game::Rig&>().blades)>, "
                    "std::vector<sfs::Entity>>") != std::string::npos);
    CHECK(code.find("field.kind = FieldKind::Entity;") != std::string::npos);
    CHECK(code.find("field.kind = FieldKind::EntityList;") !=
          std::string::npos);
  }

  TEST("a list of shader parameters should be a list of the reflected "
       "struct, unqualified only inside namespace sfs")
  {
    const std::string declared =
        "namespace sfs { struct [[sfs::reflect]] ShaderParameter { "
        "std::string name; glm::vec4 value; }; }\n";
    const ParseResult engine =
        parseRun(declared + "namespace sfs { struct [[sfs::scene_data]] Look { "
                            "std::vector<sfs::ShaderParameter> values; "
                            "std::vector<ShaderParameter> bare; }; }",
                 "Look.h");
    CHECK(engine.diagnostics.empty());
    const FieldModel* values = findField(*engine.type, "values");
    CHECK(values->kind == "List" && values->element == "Struct");
    CHECK(values->valueType == "ShaderParameter");
    CHECK(values->valueCppType == "sfs::ShaderParameter");
    CHECK(findField(*engine.type, "bare")->valueType == "ShaderParameter");

    // A game doesn't read the engine's headers, nor find its unqualified.
    const ParseResult game =
        parseRun("namespace game { struct [[sfs::scene_data]] Look { "
                 "std::vector<ShaderParameter> bare; }; }",
                 "Look.h");
    CHECK(game.type->fields.empty());
    CHECK(ofRule(game, RuleId::FieldType).size() == 1u);

    GeneratorOptions options;
    options.module = "engine";
    options.function = "registerTypes";
    std::vector<TypeModel> types = {*engine.type, engine.valueStructs[0]};
    const std::string code = generateRegistration(types, options);
    CHECK(code.find("decltype(std::declval<sfs::Look&>().values)>, "
                    "std::vector<sfs::ShaderParameter>>") != std::string::npos);
    CHECK(code.find("field.kind = FieldKind::List;") != std::string::npos);
    CHECK(code.find("item.structType = &struct_sfs_ShaderParameter();") !=
          std::string::npos);
    CHECK(code.find("registry.add(struct_sfs_ShaderParameter());") !=
          std::string::npos);
  }

  TEST("[[sfs::part]] should name an entity field's node; bad ones warn")
  {
    const ParseResult result = parseHeader(
        "struct [[sfs::component]] Deck { [[sfs::part(\"deck\")]] sfs::Entity "
        "deck; "
        "[[sfs::part(\"blade-*\")]] std::vector<sfs::Entity> blades; "
        "[[sfs::part]] sfs::Entity none; "
        "[[sfs::part(\"a\", \"b\")]] sfs::Entity two; "
        "[[sfs::part(3)]] sfs::Entity number; "
        "[[sfs::part(\"say \\\"hi\\\"\")]] sfs::Entity quoted; "
        "[[sfs::part(\"x\")]] float notAnEntity = 0.0f; };",
        "Deck.h");
    CHECK(result.type->fields.size() == 7u);
    CHECK(findField(*result.type, "deck")->part == "deck");
    CHECK(findField(*result.type, "blades")->part == "blade-*");
    CHECK(findField(*result.type, "none")->part.empty());
    CHECK(findField(*result.type, "two")->part.empty());
    CHECK(findField(*result.type, "number")->part.empty());
    CHECK(findField(*result.type, "quoted")->part == "say \"hi\"");
    // On another kind of field it's ignored, with a warning.
    CHECK(findField(*result.type, "notAnEntity")->part.empty());
    const auto warnings = std::count_if(
        result.diagnostics.begin(),
        result.diagnostics.end(),
        [](const Diagnostic& d)
        {
          return severityOf(d) == Severity::Warning &&
                 d.message.find("[[sfs::part]]") != std::string::npos;
        });
    CHECK(warnings == 4);

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(code.find("field.attributes.part = \"blade-*\";") !=
          std::string::npos);
    CHECK(code.find("field.attributes.part = \"say \\\"hi\\\"\";") !=
          std::string::npos);
  }

  TEST("an entity field on a scriptable object, system or game object should "
       "warn and be skipped")
  {
    for (const std::string_view base : {"sfs::ScriptableObject",
                                        "sfs::System",
                                        "sfs::GameObject",
                                        "sfs::VehicleSpec"})
    {
      const ParseResult result =
          parseHeader("struct Spec : public " + std::string(base) +
                          " { sfs::Entity target; "
                          "std::vector<sfs::Entity> list; float mass = 1; };",
                      "Spec.h");
      CHECK(result.type->fields.size() == 1u);
      CHECK(result.type->fields[0].name == "mass");
      CHECK(hasDiagnostic(result,
                          Severity::Warning,
                          "Entity reference fields belong on components"));
    }
  }

  TEST("an attribute after an enum's key should be read, the tree staying "
       "whole")
  {
    const std::string source = R"(#pragma once
// enum class [[sfs::reflect]] InAComment {};
const char* text = "enum class [[sfs::reflect]] InAString {}";
namespace game
{
enum class [[sfs::reflect]] Swing : uint8_t
{
  Inward,
  Outward,
  Open = Outward,
};
enum [[nodiscard, sfs::reflect]] Plain { A, B };
enum class [[
    sfs::reflect]] Split { One };
struct [[sfs::component]] Door
{
  enum class [[sfs::reflect]] Hinge : int { Left, Right };
  enum class Unmarked { X };
  Swing swing = Swing::Inward;
  float width = 1.0f;
};
} // namespace game
)";
    const auto masks = enumAttributeRanges(source);
    CHECK(masks.size() == 4u);
    CHECK(source.substr(masks[0].first, masks[0].second - masks[0].first) ==
          "[[sfs::reflect]]");

    const ParseResult result = parseHeader(source, "Door.h");
    CHECK(result.diagnostics.empty());
    std::vector<std::string> marked;

    for (const TypeDeclaration& declaration : result.declarations)
      if (declaration.kind == TypeDeclaration::Kind::Enum && declaration.marked)
        marked.push_back(declaration.name);

    CHECK(marked ==
          std::vector<std::string>{"Swing", "Plain", "Split", "Door::Hinge"});
    const auto swing = std::find_if(result.declarations.begin(),
                                    result.declarations.end(),
                                    [](const TypeDeclaration& d)
                                    { return d.name == "Swing"; });
    CHECK(swing->qualifiedName == "game::Swing");
    CHECK(swing->enumerators ==
          std::vector<std::string>{"Inward", "Outward", "Open"});
    // The struct after the enums is read as ever, rows kept.
    CHECK(result.type && result.type->fields.size() == 2u);
    CHECK(findField(*result.type, "width")->nameRange.startRow == 19u);
    CHECK(findField(*result.type, "swing")->pending);
  }

  TEST("an sfs attribute other than reflect on an enum should be refused")
  {
    const std::string source = "enum class [[sfs::component]] A { X };\n"
                               "enum class [[sfs::event_news]] B { X };\n"
                               "enum class [[sfs::reflct]] C { X };\n"
                               "enum class [[sfs::reflect(1)]] D { X };\n"
                               "enum [[sfs::reflect]] { Unnamed };\n"
                               "struct [[sfs::component]] Holder { int a; };\n";
    const ParseResult result = parseHeader(source, "Holder.h");
    CHECK(hasRule(result,
                  RuleId::AttributeTarget,
                  "[[sfs::component]] goes on a struct, not an enum"));
    CHECK(hasRule(result,
                  RuleId::EventDeclaration,
                  "An event attribute goes on a struct, not an enum."));
    CHECK(hasRule(result, RuleId::UnknownSfsAttribute, "[[sfs::reflect]]"));
    CHECK(hasRule(result,
                  RuleId::AttributeArguments,
                  "[[sfs::reflect]] takes no arguments"));
    CHECK(hasRule(result, RuleId::ValueTypeDeclaration, "An unnamed enum"));
    const auto typo = ofRule(result, RuleId::UnknownSfsAttribute);
    CHECK(!typo.empty() &&
          applyFix(source, *typo[0]).find("enum class [[sfs::reflect]] C") !=
              std::string::npos);
  }

  TEST("enum fields should resolve: nested, at namespace scope, qualified, "
       "through aliases")
  {
    const ParseResult result = parseRun(R"(
namespace game
{
enum class [[sfs::reflect]] Swing { Inward, Outward };
namespace terrain
{
enum class [[sfs::reflect]] Surface { Grass, Sand };
}
using Way = Swing;
struct [[sfs::component]] Door
{
  enum class [[sfs::reflect]] Hinge { Left, Right };
  using Speed = float;
  Swing swing;
  Hinge hinge;
  terrain::Surface surface;
  ::game::terrain::Surface rooted;
  Way way;
  Speed speed = 1;
  std::vector<Hinge> hinges;
  sfs::EnumSet<terrain::Surface> surfaces;
};
}
)",
                                        "Door.h");
    CHECK(result.diagnostics.empty());
    const TypeModel& door = *result.type;
    CHECK(findField(door, "swing")->kind == "Enum");
    CHECK(findField(door, "swing")->valueType == "Swing");
    CHECK(findField(door, "swing")->valueCppType == "game::Swing");
    CHECK(findField(door, "hinge")->valueType == "Door::Hinge");
    CHECK(findField(door, "hinge")->valueCppType == "game::Door::Hinge");
    CHECK(findField(door, "surface")->valueCppType == "game::terrain::Surface");
    CHECK(findField(door, "rooted")->valueCppType == "game::terrain::Surface");
    CHECK(findField(door, "way")->valueCppType == "game::Swing");
    CHECK(findField(door, "speed")->kind == "Float");
    CHECK(findField(door, "hinges")->kind == "List");
    CHECK(findField(door, "hinges")->element == "Enum");
    CHECK(findField(door, "surfaces")->kind == "EnumSet");
    CHECK(findField(door, "surfaces")->valueType == "Surface");
    CHECK(!findField(door, "surfaces")->pending);

    std::vector<TypeDeclaration> enums;

    for (const TypeDeclaration& declaration : result.declarations)
      if (declaration.kind == TypeDeclaration::Kind::Enum)
        enums.push_back(declaration);

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({door}, enums, options);
    CHECK(code.find("field.enumType = &enum_game_Swing();") !=
          std::string::npos);
    CHECK(code.find("enumInfo<game::Door::Hinge>(\n      \"Door::Hinge\"") !=
          std::string::npos);
    CHECK(code.find("{\"Left\", \"Left\", game::Door::Hinge::Left}") !=
          std::string::npos);
    // Only an enum a set holds is checked to fit in one.
    CHECK(code.find("game::terrain::Surface::Sand) <= 63") !=
          std::string::npos);
    CHECK(code.find("game::Swing::Inward) <= 63") == std::string::npos);
    CHECK(code.find("\"engine/core/reflection/enumSet.h\"") !=
          std::string::npos);
  }

  TEST("duplicate-valued enumerators should all be listed, in order")
  {
    const ParseResult result = parseRun(
        "enum class [[sfs::reflect]] Swing { Inward, Outward, Open = Outward "
        "};\nstruct [[sfs::component]] Door { Swing swing; };",
        "Door.h");
    std::vector<TypeDeclaration> enums = {result.declarations[0]};
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code =
        generateRegistration({*result.type}, enums, options);
    CHECK(code.find("{\"Outward\", \"Outward\", Swing::Outward},\n       "
                    "{\"Open\", \"Open\", Swing::Open}") != std::string::npos);
  }

  TEST("an unmarked enum or struct a field holds should be an error, with a "
       "fix marking it")
  {
    const std::string source =
        "enum class Swing { In };\nstruct Wave { float delay; };\n"
        "struct [[sfs::component]] Door { Swing swing; std::vector<Wave> "
        "waves; };";
    const ParseResult result = parseRun(source, "Door.h");
    const auto unmarked = ofRule(result, RuleId::UnmarkedValueType);
    CHECK(unmarked.size() == 2u);
    CHECK(result.type->fields.empty());
    CHECK(hasRule(result,
                  RuleId::UnmarkedValueType,
                  "The field swing holds Swing, which isn't marked "
                  "[[sfs::reflect]]"));
    CHECK(unmarked.size() == 2u &&
          applyFix(source, *unmarked[0])
              .starts_with("enum class [[sfs::reflect]] Swing { In };"));
    CHECK(unmarked.size() == 2u &&
          applyFix(source, *unmarked[1]).find("struct [[sfs::reflect]] Wave") !=
              std::string::npos);
    CHECK(severityOf(*unmarked[0]) == Severity::Error);

    // Declared in another header, the fix names that file.
    ParseResult wave = parseHeader(
        "// sfs-ignore-file(no-script-type)\nstruct Wave {};", "Types.h");
    ParseResult spawner = parseHeader(
        "struct [[sfs::component]] Spawner { Wave wave; };", "Spawner.h");
    TypeTable table;
    table.add(wave.declarations);
    table.add(spawner.declarations);
    std::vector<Diagnostic> found;
    resolveFields(*spawner.type, table, found);
    CHECK(found.size() == 1u && found[0].fix.size() == 1u &&
          found[0].fix[0].file == "Types.h" && found[0].file == "Spawner.h");
  }

  TEST("a type declared twice where it's looked up should be ambiguous")
  {
    ParseResult first = parseHeader("// sfs-ignore-file(no-script-type)\n"
                                    "enum class [[sfs::reflect]] Kind { A };",
                                    "First.h");
    ParseResult second = parseHeader("// sfs-ignore-file(no-script-type)\n"
                                     "enum class [[sfs::reflect]] Kind { B };",
                                     "Second.h");
    ParseResult user = parseHeader(
        "namespace game { enum class [[sfs::reflect]] Kind { C }; }\n"
        "struct [[sfs::component]] User { Kind kind; };",
        "User.h");
    TypeTable table;
    table.add(first.declarations);
    table.add(second.declarations);
    table.add(user.declarations);
    std::vector<Diagnostic> found;
    resolveFields(*user.type, table, found);
    CHECK(found.size() == 1u && found[0].rule == RuleId::AmbiguousType);
    CHECK(found.size() == 1u &&
          found[0].message.find("First.h:2, Second.h:2") != std::string::npos);

    // An alias of the type beside it is the same type.
    const ParseResult same = parseRun(
        "struct [[sfs::reflect]] Wave { int a; };\n"
        "typedef Wave Wave;\nstruct [[sfs::component]] Holder { Wave wave; };",
        "Holder.h");
    CHECK(same.diagnostics.empty());
    CHECK(findField(*same.type, "wave")->kind == "Struct");

    // The nearer scope's wins.
    TypeModel inner = *parseHeader("namespace game { struct [[sfs::component]] "
                                   "Inner { Kind kind; }; }",
                                   "Inner.h")
                           .type;
    found.clear();
    resolveFields(inner, table, found);
    CHECK(found.empty());
    CHECK(inner.fields.size() == 1u &&
          inner.fields[0].valueCppType == "game::Kind");
  }

  TEST("a value struct should be reflected with its fields, under its "
       "class-qualified name")
  {
    const ParseResult result = parseRun(R"(
namespace game
{
struct [[sfs::reflect]] Wave
{
  std::string name;
  [[sfs::range(0, 60)]] float delay = 5.0f;
  std::vector<glm::vec3> points;
  sfs::AssetRefList<EnemyDef> enemies;
private:
  [[sfs::show]] int secret = 0;
};
struct [[sfs::component]] Spawner
{
  struct [[sfs::reflect]] Gate { bool open = false; };
  std::vector<Wave> waves;
  Gate gate;
};
}
)",
                                        "Spawner.h");
    CHECK(result.diagnostics.empty());
    CHECK(result.valueStructs.size() == 2u);
    const TypeModel& wave = result.valueStructs[0];
    CHECK(wave.kind == TypeKind::Struct);
    CHECK(registeredName(wave) == "Wave");
    CHECK(wave.fields.size() == 5u);
    CHECK(findField(wave, "delay")->range.has_value());
    CHECK(findField(wave, "enemies")->assetType == "EnemyDef");
    CHECK(registeredName(result.valueStructs[1]) == "Spawner::Gate");
    CHECK(findField(*result.type, "waves")->valueType == "Wave");
    CHECK(findField(*result.type, "gate")->kind == "Struct");

    std::vector<TypeModel> types = {*result.type};
    types.insert(
        types.end(), result.valueStructs.begin(), result.valueStructs.end());
    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration(types, options);
    CHECK(code.find("structType<game::Spawner::Gate>(\"game::Spawner::Gate\", "
                    "\"Gate\", \"game\")") != std::string::npos);
    CHECK(code.find("field.list = &listOps<std::vector<game::Wave>>();") !=
          std::string::npos);
    CHECK(code.find("registry.add(struct_game_Wave());") != std::string::npos);
    CHECK(code.find("template struct MemberAccess<Access_game_Wave_secret, "
                    "&game::Wave::secret>;") != std::string::npos);
    // Declared before any is defined, as they hold one another.
    CHECK(code.find("const TypeInfo& struct_game_Spawner_Gate();\n") <
          code.find("// game::Wave"));
  }

  TEST("a header of only reflected types should need no script type, and a "
       "marked file type is a value struct")
  {
    const ParseResult values =
        parseRun("struct [[sfs::reflect]] Wave { float delay; };", "Wave.h");
    CHECK(values.diagnostics.empty());
    CHECK(!values.type.has_value());
    CHECK(values.valueStructs.size() == 1u);
    const ParseResult enums =
        parseRun("enum class [[sfs::reflect]] Swing { In };", "Kinds.h");
    CHECK(enums.diagnostics.empty());
  }

  TEST("[[sfs::reflect]] should mark only a named plain struct")
  {
    const ParseResult result = parseHeader(R"(
struct [[sfs::reflect]] Based : Other { int a; };
template <typename T> struct [[sfs::reflect]] Boxed { T value; };
struct [[sfs::reflect, sfs::component]] Both { int a; };
struct [[sfs::reflect, sfs::event_news]] Told { int a; };
struct [[sfs::component]] Holder { int a; };
)",
                                           "Holder.h");
    CHECK(ofRule(result, RuleId::ValueTypeDeclaration).size() == 4u);
    CHECK(result.valueStructs.empty());
    CHECK(hasRule(result, RuleId::ValueTypeDeclaration, "derives from Other"));
    CHECK(hasRule(result, RuleId::ValueTypeDeclaration, "a template"));
  }

  TEST("[[sfs::reflect]] value types nested out of public view should be an "
       "error")
  {
    const ParseResult result = parseHeader(R"(
class [[sfs::component]] Gate
{
  enum class [[sfs::reflect]] Hidden { A };
  struct [[sfs::reflect]] Secret { int a; };
public:
  enum class [[sfs::reflect]] Shown { A };
  struct [[sfs::reflect]] Open { int a; };
protected:
  enum class [[sfs::reflect]] Kept { A };
  int a = 0;
};
struct [[sfs::component]] Lock
{
  enum class [[sfs::reflect]] Visible { A };
private:
  struct Inner { struct [[sfs::reflect]] Deep { int a; }; };
  enum class Plain { A };
};
)",
                                           "Gate.h");
    const auto refused = ofRule(result, RuleId::ValueTypeDeclaration);
    CHECK(refused.size() == 4u);
    CHECK(hasRule(result,
                  RuleId::ValueTypeDeclaration,
                  "The enum Hidden is declared in a private or protected "
                  "section of its class"));
    CHECK(hasRule(result, RuleId::ValueTypeDeclaration, "The struct Secret"));
    CHECK(hasRule(result, RuleId::ValueTypeDeclaration, "The enum Kept"));
    CHECK(hasRule(result, RuleId::ValueTypeDeclaration, "The struct Deep"));
    CHECK(result.valueStructs.size() == 1u);
    std::size_t marked = 0;

    for (const TypeDeclaration& declaration : result.declarations)
      if (declaration.kind == TypeDeclaration::Kind::Enum && declaration.marked)
        ++marked;

    CHECK(marked == 2u); // Shown and Visible
  }

  TEST("a struct holding itself, or nesting past 8, should be an error")
  {
    const ParseResult cycle = parseRun(R"(
struct [[sfs::reflect]] Node { std::vector<Branch> branches; };
struct [[sfs::reflect]] Branch { Node node; };
struct [[sfs::component]] Tree { Node root; };
)",
                                       "Tree.h");
    CHECK(ofRule(cycle, RuleId::ValueStructCycle).size() == 1u);
    CHECK(hasRule(cycle, RuleId::ValueStructCycle, "leads back to"));

    std::string chain = "struct [[sfs::reflect]] S0 { int a; };\n";

    for (int i = 1; i <= 9; ++i)
      chain += "struct [[sfs::reflect]] S" + std::to_string(i) + " { S" +
               std::to_string(i - 1) + " inner; };\n";

    const ParseResult deep =
        parseRun(chain + "struct [[sfs::component]] Top { S9 s; };", "Top.h");
    const auto depth = ofRule(deep, RuleId::ValueStructDepth);
    CHECK(depth.size() == 1u);
    CHECK(hasRule(deep,
                  RuleId::ValueStructDepth,
                  "S8 holds reflected structs 9 "
                  "deep"));
    CHECK(severityOf(*depth[0]) == Severity::Error);
  }

  TEST("entity fields in a struct should be skipped with entity-in-struct")
  {
    const ParseResult result = parseRun(
        "struct [[sfs::reflect]] Point { sfs::Entity at; float weight; "
        "std::vector<sfs::Entity> others; };\nstruct [[sfs::component]] Path { "
        "std::vector<Point> "
        "points; };",
        "Path.h");
    CHECK(ofRule(result, RuleId::EntityInStruct).size() == 2u);
    CHECK(result.valueStructs[0].fields.size() == 1u);
    CHECK(severityOf(*ofRule(result, RuleId::EntityInStruct)[0]) ==
          Severity::Warning);
  }

  TEST("a list of lists, of bools or of asset references should be refused")
  {
    const ParseResult result = parseRun(R"(
using Row = std::vector<int>;
struct [[sfs::component]] Grid
{
  std::vector<std::vector<int>> cells;
  std::vector<Row> rows;
  std::vector<bool> flags;
  std::vector<sfs::AssetRef<Item>> items;
  std::vector<nlohmann::json> blobs;
};
)",
                                        "Grid.h");
    CHECK(result.type->fields.empty());
    CHECK(ofRule(result, RuleId::ListOfList).size() == 2u);
    CHECK(severityOf(*ofRule(result, RuleId::ListOfList)[0]) ==
          Severity::Error);
    CHECK(hasRule(result, RuleId::FieldType, "std::vector<bool>"));
    CHECK(hasRule(result, RuleId::FieldType, "sfs::AssetRefList<Item>"));
    CHECK(hasRule(result, RuleId::FieldType, "lists of nlohmann::json"));
  }

  TEST("a std::array should be a fixed List of its item kind, bools "
       "included, through an alias too; its length kept as written")
  {
    const ParseResult result = parseRun(R"(
namespace game
{
inline constexpr int STRIPES = 3;
enum class [[sfs::reflect]] Side { Left, Right };
struct [[sfs::reflect]] Hinge { float angle = 90.0f; };
using Stripes = std::array<glm::vec3, STRIPES>;
struct [[sfs::component]] Banner
{
  [[sfs::color]] std::array<glm::vec3, 3> colours;
  [[sfs::color]] Stripes stripes;
  std::array<bool, 4> pinned;
  std::array<Side, 2u> sides;
  std::array<Hinge, 2> hinges;
  std::array<std::string,2> names;
  std::array<sfs::PrefabRef, 2> props;
private:
  [[sfs::show]] std::array<float, 2> sway;
  [[sfs::show]] std::array<float, STRIPES> hidden;
};
}
)",
                                        "Banner.h");
    const FieldModel* colours = findField(*result.type, "colours");
    CHECK(colours && colours->kind == "List" && colours->element == "Vec3" &&
          colours->arraySize == "3" && colours->color);
    const FieldModel* stripes = findField(*result.type, "stripes");
    CHECK(stripes && stripes->element == "Vec3" &&
          stripes->arraySize == "STRIPES" && stripes->color);
    CHECK(findField(*result.type, "pinned")->element == "Bool");
    const FieldModel* sides = findField(*result.type, "sides");
    CHECK(sides->element == "Enum" && sides->arraySize == "2u" &&
          sides->valueCppType == "game::Side");
    CHECK(findField(*result.type, "hinges")->element == "Struct");
    CHECK(findField(*result.type, "names")->element == "String");
    CHECK(findField(*result.type, "props")->element == "Prefab");
    CHECK(findField(*result.type, "sway")->arraySize == "2");
    // A private field's type is spelled out in full, where a constant's name
    // may not resolve.
    CHECK(findField(*result.type, "hidden") == nullptr);
    CHECK(hasRule(result,
                  RuleId::FieldType,
                  "The private field hidden's array length, STRIPES, isn't a "
                  "number"));
    CHECK(result.diagnostics.size() == 1u);

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    std::vector<TypeModel> types = {*result.type, result.valueStructs[0]};
    const std::string code =
        generateRegistration(types, result.declarations, options);
    CHECK(code.find("#include <array>") != std::string::npos);
    CHECK(code.find("decltype(std::declval<game::Banner&>().colours)>, "
                    "std::array<glm::vec3, 3>>") != std::string::npos);
    CHECK(code.find("std::array<glm::vec3, std::tuple_size_v<std::remove_"
                    "cvref_t<decltype(std::declval<game::Banner&>().stripes)"
                    ">>>") != std::string::npos);
    CHECK(code.find("listOps<std::array<bool, 4>>()") != std::string::npos);
    CHECK(code.find("std::array<sfs::PrefabRef, 2>") != std::string::npos);
    CHECK(code.find("using type = std::array<float, 2> game::Banner::*;") !=
          std::string::npos);
  }

  TEST("an array of lists, entities or asset references should be refused")
  {
    const ParseResult result = parseRun(R"(
struct [[sfs::component]] Grid
{
  std::array<std::vector<int>, 2> cells;
  std::array<std::array<int, 2>, 2> square;
  std::array<sfs::Entity, 2> doors;
  std::array<sfs::AssetRef<Item>, 2> items;
  std::array<nlohmann::json, 2> blobs;
  std::vector<std::array<int, 2>> pairs;
};
)",
                                        "Grid.h");
    CHECK(result.type->fields.empty());
    CHECK(ofRule(result, RuleId::ListOfList).size() == 3u);
    CHECK(hasRule(result, RuleId::FieldType, "array of entity references"));
    CHECK(hasRule(result, RuleId::FieldType, "sfs::AssetRefList<Item>"));
    CHECK(hasRule(result, RuleId::FieldType, "arrays of nlohmann::json"));
  }

  TEST("a PrefabRef should be the Prefab kind, alone, in a list and in a "
       "struct, unqualified only inside namespace sfs")
  {
    const ParseResult result = parseRun(R"(
namespace game
{
struct [[sfs::reflect]] Charm { sfs::PrefabRef prefab; };
struct [[sfs::component]] Spawner
{
  sfs::PrefabRef enemy;
  std::vector<sfs::PrefabRef> extras;
  std::vector<Charm> charms;
};
}
)",
                                        "Spawner.h");
    CHECK(result.diagnostics.empty());
    CHECK(findField(*result.type, "enemy")->kind == "Prefab");
    CHECK(findField(*result.type, "extras")->kind == "List" &&
          findField(*result.type, "extras")->element == "Prefab");
    CHECK(result.valueStructs.size() == 1u &&
          result.valueStructs[0].fields[0].kind == "Prefab");
    CHECK(fieldKindOf("sfs::PrefabRef", false) == "Prefab");
    CHECK(fieldKindOf("PrefabRef", true) == "Prefab");
    CHECK(fieldKindOf("PrefabRef", false).empty());
    CHECK(fieldKindOf("std::vector<sfs::PrefabRef>", false) == "List<Prefab>");

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    std::vector<TypeModel> types = {*result.type};
    const std::string code = generateRegistration(types, options);
    CHECK(code.find("decltype(std::declval<game::Spawner&>().enemy)>, "
                    "sfs::PrefabRef>") != std::string::npos);
    CHECK(code.find("field.kind = FieldKind::Prefab;") != std::string::npos);
    CHECK(code.find("std::vector<sfs::PrefabRef>") != std::string::npos);
    CHECK(code.find("#include <array>") == std::string::npos);
  }

  TEST("a script type or event held by value should be component-as-value")
  {
    const ParseResult result = parseRun(R"(
struct [[sfs::component]] Health { int hp; };
struct [[sfs::event_news]] HurtEvent { int amount; };
struct ItemDef : sfs::ScriptableObject { int value; };
struct [[sfs::component]] Holder
{
  Health health;
  HurtEvent hurt;
  ItemDef item;
  std::vector<Health> many;
};
)",
                                        "Holder.h");
    const auto held = ofRule(result, RuleId::ComponentAsValue);
    CHECK(held.size() == 4u);
    CHECK(hasRule(result,
                  RuleId::ComponentAsValue,
                  "The field health holds Health, which is a component"));
    CHECK(hasRule(result,
                  RuleId::ComponentAsValue,
                  "Hold an sfs::AssetRef<ItemDef> to one."));
    CHECK(hasRule(result, RuleId::ComponentAsValue, "Events are sent"));
    CHECK(findField(*result.type, "health") == nullptr);
  }

  TEST("a pending field's attributes should apply once its kind is known")
  {
    const ParseResult result = parseRun(R"(
enum class [[sfs::reflect]] Swing { In };
struct [[sfs::component]] Door
{
  bool on = false;
  [[sfs::range(0, 1)]] Swing swing;
  [[sfs::showIf(on)]] Swing shown;
  [[sfs::range(0, 1)]] std::vector<float> shares;
  [[sfs::materials]] std::vector<std::string> materials;
  [[sfs::color]] std::vector<glm::vec3> tints;
  [[sfs::materials]] std::vector<int> wrong;
};
)",
                                        "Door.h");
    CHECK(hasRule(result,
                  RuleId::AttributeFieldType,
                  "[[sfs::range]] is for std::int32_t, std::uint32_t and "
                  "float fields"));
    CHECK(!findField(*result.type, "swing")->range.has_value());
    CHECK(findField(*result.type, "shown")->showIf == "on");
    CHECK(findField(*result.type, "shares")->range.has_value());
    CHECK(findField(*result.type, "materials")->materials);
    CHECK(findField(*result.type, "tints")->color);
    CHECK(!findField(*result.type, "wrong")->materials);
    CHECK(ofRule(result, RuleId::AttributeFieldType).size() == 2u);
  }

  TEST("[[sfs::part]] should take a component type, alone or with a name")
  {
    const ParseResult result = parseRun(R"(
struct [[sfs::component]] Turret
{
  [[sfs::part(GunComponent)]] std::vector<sfs::Entity> guns;
  [[sfs::part("barrel-*", sfs::PointLightComponent)]] std::vector<sfs::Entity> barrels;
  [[sfs::part(Feed, "cam")]] sfs::Entity camera;
  [[sfs::part(A, B)]] sfs::Entity two;
};
)",
                                        "Turret.h");
    CHECK(findField(*result.type, "guns")->partType == "GunComponent");
    CHECK(findField(*result.type, "guns")->part.empty());
    CHECK(findField(*result.type, "barrels")->part == "barrel-*");
    CHECK(findField(*result.type, "barrels")->partType ==
          "sfs::PointLightComponent");
    CHECK(findField(*result.type, "camera")->part == "cam");
    CHECK(findField(*result.type, "camera")->partType == "Feed");
    CHECK(findField(*result.type, "two")->partType.empty());
    CHECK(ofRule(result, RuleId::AttributeArguments).size() == 1u);

    GeneratorOptions options;
    options.module = "game";
    options.function = "registerTypes";
    const std::string code = generateRegistration({*result.type}, options);
    CHECK(
        code.find(
            "field.attributes.partType = keyOf<sfs::PointLightComponent>();") !=
        std::string::npos);
    CHECK(code.find("field.attributes.partType = keyOf<GunComponent>();") !=
          std::string::npos);
  }

  TEST("two value types of one registered name should be an error")
  {
    std::vector<TypeModel> types;
    ParseResult a = parseRun("struct [[sfs::reflect]] Wave { int a; };", "A.h");
    ParseResult b =
        parseRun("struct [[sfs::component]] Wave { int a; };", "Wave.h");
    types.push_back(a.valueStructs[0]);
    types.push_back(*b.type);
    CHECK(checkNames(types).size() == 1u);
  }

  TEST("two marked enums of one registered name should be an error")
  {
    const ParseResult door = parseRun(
        "namespace game::door { enum class [[sfs::reflect]] Mode { Open, "
        "Shut }; }",
        "/p/Door.h");
    const ParseResult lamp = parseRun(
        "namespace game::lamp { enum class [[sfs::reflect]] Mode { On, Off "
        "}; }\n"
        "struct Lamp { enum class [[sfs::reflect]] Mode { Dim, Bright }; };",
        "/p/Lamp.h");
    std::vector<TypeDeclaration> enums;

    for (const ParseResult* result : {&door, &lamp})
      for (const TypeDeclaration& declaration : result->declarations)
        if (declaration.kind == TypeDeclaration::Kind::Enum &&
            declaration.marked)
          enums.push_back(declaration);

    CHECK(enums.size() == 3u);
    const std::vector<Diagnostic> clash = checkNames({}, enums);
    CHECK(clash.size() == 1u);
    CHECK(clash[0].rule == RuleId::DuplicateType);
    CHECK(severityOf(clash[0]) == Severity::Error);
    CHECK(clash[0].file == std::filesystem::path("/p/Lamp.h"));
    CHECK(clash[0].message.find("More than one enum is named Mode") !=
          std::string::npos);
    CHECK(clash[0].message.find("/p/Door.h") != std::string::npos);
    CHECK(clash[0].message.find("game::lamp::Mode") != std::string::npos);
    // Lamp::Mode registers as "Lamp::Mode", so it clashes with neither.
    CHECK(checkNames({}, {enums[0], enums[2]}).empty());

    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "sfsCodegenEnumNameTest";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "DoorMode.h")
        << "#pragma once\n// sfs-ignore-file(no-script-type)\n"
           "namespace door { enum class [[sfs::reflect]] Mode { Open }; }\n";
    std::ofstream(dir / "LampMode.h")
        << "#pragma once\n// sfs-ignore-file(no-script-type)\n"
           "namespace lamp { enum class [[sfs::reflect]] Mode { On }; }\n";
    const std::string command =
        "\"" SFS_CODEGEN_PATH "\" --module m --function f --output \"" +
        (dir / "out.cpp").string() + "\" \"" + (dir / "DoorMode.h").string() +
        "\" \"" + (dir / "LampMode.h").string() + "\" 2> \"" +
        (dir / "err.txt").string() + "\"";
    CHECK(testing::runCommand(command) != 0);
    const std::string errors = readText(dir / "err.txt");
    CHECK(errors.find("[duplicate-type]") != std::string::npos);
    CHECK(errors.find("More than one enum is named Mode") != std::string::npos);
    std::filesystem::remove_all(dir);
  }

  TEST("sfs-codegen should fail on an unmarked struct a field holds, across "
       "headers")
  {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "sfsCodegenValueTest";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "Types.h")
        << "#pragma once\n// sfs-ignore-file(no-script-type)\n"
           "struct Wave { float delay; };\n";
    std::ofstream(dir / "Spawner.h")
        << "#pragma once\n#include \"Types.h\"\n#include <vector>\n"
           "struct [[sfs::component]] Spawner { std::vector<Wave> waves; };\n";
    const auto run = [&]
    {
      const std::string command =
          "\"" SFS_CODEGEN_PATH "\" --module m --function f --output \"" +
          (dir / "out.cpp").string() + "\" \"" + (dir / "Types.h").string() +
          "\" \"" + (dir / "Spawner.h").string() + "\" 2> \"" +
          (dir / "err.txt").string() + "\"";
      return testing::runCommand(command);
    };
    CHECK(run() != 0);
    CHECK(readText(dir / "err.txt").find("[unmarked-value-type]") !=
          std::string::npos);

    std::ofstream(dir / "Types.h")
        << "#pragma once\nstruct [[sfs::reflect]] Wave { float delay; };\n";
    CHECK(run() == 0);
    const std::string code = readText(dir / "out.cpp");
    CHECK(code.find("registry.add(struct_Wave());") != std::string::npos);
    std::filesystem::remove_all(dir);
  }

  TEST("the attribute table should be complete and consistent")
  {
    std::set<std::string_view> names;

    for (const AttributeInfo& info : attributes())
    {
      CHECK(names.insert(info.name).second);
      CHECK(!info.summary.empty());
      CHECK(findAttribute(info.name) == &info);

      for (const std::string_view kind : info.kinds)
        CHECK(kind.empty() || !cppTypeOfKind(kind).empty());

      // Snippet placeholders are numbered from 1, in order.
      int next = 1;

      for (std::size_t at = info.snippet.find("${"); at != std::string::npos;
           at = info.snippet.find("${", at + 2))
        CHECK(info.snippet.substr(at + 2, 1) == std::to_string(next++));

      CHECK((info.args == AttributeArgs::None) == info.arguments.empty());
      CHECK(info.snippet.empty() == info.arguments.empty());
    }

    CHECK(names.size() == attributes().size());
    CHECK(findAttribute("nope") == nullptr);
    CHECK(attributeFieldTypes(*findAttribute("color")) ==
          "glm::vec3 and glm::vec4");
    CHECK(attributeFieldTypes(*findAttribute("range"), "`") ==
          "`std::int32_t`, `std::uint32_t` and `float`");
    CHECK(attributeFieldTypes(*findAttribute("hide")).empty());
  }

  TEST("every attribute's example should use it, and read cleanly")
  {
    for (const AttributeInfo& info : attributes())
    {
      const std::string written = "[[sfs::" + std::string(info.name);
      CHECK(info.example.find(written) != std::string_view::npos);
      const bool type = info.target == AttributeTarget::Type;
      const std::string source =
          type ? std::string(info.example)
               : "struct [[sfs::component]] Example\n{\n" +
                     std::string(info.example) + "\n};\n";
      const ParseResult result = parseHeader(source, "Example.h");
      CHECK(result.diagnostics.empty());

      if (!result.diagnostics.empty())
        std::fprintf(stderr,
                     "%s: %s\n",
                     std::string(info.name).c_str(),
                     result.diagnostics[0].message.c_str());

      // An event registers nothing, [[sfs::reflect]] a value struct (and
      // marks an enum); the other type attributes a component.
      if (info.id == AttributeId::EventNews ||
          info.id == AttributeId::EventEntityNews ||
          info.id == AttributeId::EventRequest ||
          info.id == AttributeId::EventResponse)
        CHECK(result.components.empty() && !result.type.has_value());
      else if (info.id == AttributeId::Reflect)
        CHECK(result.valueStructs.size() == 1u &&
              result.declarations.size() == 2u &&
              result.declarations[1].marked);
      else
        CHECK(
            (type ? result.components.size() == 1u : result.type.has_value()));
    }
  }

  TEST("every attribute should have a parser case")
  {
    const ParseResult result = parseHeader(R"(
      struct [[sfs::component]] All
      {
        bool on = false;
        [[sfs::range(0, 2)]] float r = 1;
        [[sfs::color]] glm::vec3 c;
        [[sfs::hide]] int hidden = 0;
        [[sfs::script]] std::string s;
        [[sfs::texture]] std::string t;
        [[sfs::materials]] std::vector<std::string> ms;
        [[sfs::material]] std::string m;
        [[sfs::emissionLight]] float e = 0;
        [[sfs::showIf(on)]] float shown = 0;
        [[sfs::part("p")]] sfs::Entity p;
        [[sfs::part("q", GunComponent)]] std::vector<sfs::Entity> q;
      private:
        [[sfs::show]] int secret = 0;
      };
    )",
                                           "All.h");
    CHECK(result.diagnostics.empty());
    const TypeModel& type = *result.type;
    CHECK(findField(type, "r")->range.has_value());
    CHECK(findField(type, "c")->color);
    CHECK(findField(type, "hidden") == nullptr);
    CHECK(findField(type, "s")->script);
    CHECK(findField(type, "t")->texture);
    CHECK(findField(type, "ms")->materials);
    CHECK(findField(type, "m")->material);
    CHECK(findField(type, "e")->emissionLight);
    CHECK(findField(type, "shown")->showIf == "on");
    CHECK(findField(type, "p")->part == "p");
    CHECK(findField(type, "q")->partType == "GunComponent");
    CHECK(findField(type, "secret") != nullptr);
    CHECK(type.kind == TypeKind::Component);
  }

  TEST("the rule table should be complete, kebab-case and unique")
  {
    std::set<std::string_view> names;
    std::size_t index = 0;

    for (const RuleInfo& rule : rules())
    {
      CHECK(static_cast<std::size_t>(rule.id) == index++);
      CHECK(names.insert(rule.name).second);
      CHECK(!rule.summary.empty());
      CHECK(std::all_of(rule.name.begin(),
                        rule.name.end(),
                        [](char c)
                        { return (c >= 'a' && c <= 'z') || c == '-'; }));
      CHECK(&ruleInfo(rule.id) == &rule);
      CHECK(findRule(rule.name) == (rule.reserved ? nullptr : &rule));
    }

    CHECK(index == static_cast<std::size_t>(RuleId::Count));
    CHECK(!canIgnore(RuleId::DuplicateType));
    CHECK(!canIgnore(RuleId::BadIgnore));
    CHECK(canIgnore(RuleId::NoScriptType));
    CHECK(closestRule("own-entiy") == &ruleInfo(RuleId::OwnEntity));
    // Reserved rules aren't nameable, or listed, until something reports them.
    CHECK(ruleInfo(RuleId::RenamedEngineType).reserved);
    CHECK(findRule("renamed-engine-type") == nullptr);
    CHECK(closestRule("renamed-engine-typ") == nullptr);
    CHECK(ruleDocsTable().find("renamed-engine-type") == std::string::npos);
    CHECK(closestRule("something-else") == nullptr);
  }

  TEST("the entity API and event rules should follow the lint rows, tagged "
       "and ignorable")
  {
    // After stale-saved-name, in this order, before bad-ignore.
    const std::array<std::string_view, 23> names = {
        "has-then-get",
        "is-alive",
        "row-lookup",
        "setup-in-constructor",
        "component-pointer",
        "filter-in-loop",
        "unused-row-entity",
        "unused-row-component",
        "row-component-copy",
        "mutable-read",
        "event-handle-outside-create",
        "reader-on-component",
        "response-sent-twice",
        "service-reaches-registry",
        "service-update-method",
        "engine-internal",
        "system-lookup",
        "keeps-facility",
        "reverse-scan",
        "ancestor-search",
        "descendant-search",
        "unmarked-component-use",
        "wall-clock"};
    std::size_t at = static_cast<std::size_t>(RuleId::StaleSavedName);

    for (const std::string_view name : names)
    {
      const RuleInfo& rule = rules()[++at];
      CHECK(rule.name == name);
      CHECK(rule.source == RuleSource::Lint);
      CHECK(rule.severity == Severity::Warning);
      CHECK(!rule.reserved);
      CHECK(canIgnore(rule.id));
      CHECK(ruleDocsTable().find("`" + std::string(name) + "`") !=
            std::string::npos);
    }

    CHECK(rules()[at + 1].id == RuleId::BadIgnore);
    CHECK(ruleInfo(RuleId::HasThenGet).unnecessary);
    CHECK(ruleInfo(RuleId::RowLookup).unnecessary);
    CHECK(ruleInfo(RuleId::UnusedRowEntity).unnecessary);
    CHECK(ruleInfo(RuleId::UnusedRowComponent).unnecessary);
    CHECK(ruleInfo(RuleId::IsAlive).deprecated);
    CHECK(ruleInfo(RuleId::ComponentPointer).deprecated);
    CHECK(!ruleInfo(RuleId::SetupInConstructor).unnecessary &&
          !ruleInfo(RuleId::SetupInConstructor).deprecated);
  }

  TEST("every codegen diagnostic should carry its rule")
  {
    struct Case
    {
      std::string_view source;
      std::string_view file;
      RuleId rule;
    };
    const Case cases[] = {
        {"struct Other {};", "Mine.h", RuleId::NoScriptType},
        {"struct [[sfs::tag]] A {}; namespace b { struct [[sfs::tag]] A {}; }",
         "A.h",
         RuleId::DuplicateType},
        {"struct S : sfs::System, Other {};", "S.h", RuleId::ScriptBase},
        {"struct [[sfs::tag]] C {}; struct [[sfs::component]] D "
         ": sfs::System {};",
         "C.h",
         RuleId::ComponentBase},
        {"struct [[sfs::component]] S { struct [[sfs::component]] N {}; int a; "
         "};",
         "S.h",
         RuleId::ComponentNotRegistered},
        {"struct [[sfs::component]] S { int* p; };", "S.h", RuleId::FieldType},
        {"struct S : sfs::System { sfs::Entity e; };",
         "S.h",
         RuleId::EntityField},
        {"struct [[sfs::component]] S { [[sfs::hdie]] int a; };",
         "S.h",
         RuleId::UnknownSfsAttribute},
        {"struct [[sfs::component]] S { [[sfs::component]] int a; };",
         "S.h",
         RuleId::AttributeTarget},
        {"struct [[sfs::component]] S { [[sfs::range(1)]] int a; };",
         "S.h",
         RuleId::AttributeArguments},
        {"struct [[sfs::component]] S { [[sfs::color]] float a; };",
         "S.h",
         RuleId::AttributeFieldType},
        {"struct [[sfs::component]] S { [[sfs::showIf(nope)]] float a; };",
         "S.h",
         RuleId::ShowIfTarget},
        {"struct [[sfs::component, sfs::event_news]] S {};",
         "S.h",
         RuleId::EventAndComponent},
        {"struct [[sfs::event_news, sfs::event_response]] S {};",
         "S.h",
         RuleId::EventDeclaration},
        {"// sfs-ignore-file(nope)\nstruct [[sfs::tag]] S {};",
         "S.h",
         RuleId::BadIgnore},
        {"struct S { int a; };", "components/S.h", RuleId::UnmarkedComponent},
        {"struct [[sfs::tag]] S { int a; };", "S.h", RuleId::TagDeclaration},
        {"struct [[sfs::component]] S {};", "S.h", RuleId::EmptyComponent},
    };

    for (const Case& c : cases)
    {
      const ParseResult result = parseHeader(c.source, c.file);
      CHECK(result.diagnostics.size() == 1u);
      CHECK(!result.diagnostics.empty() &&
            result.diagnostics[0].rule == c.rule);
    }
  }

  TEST("an unknown attribute should suggest the closest, with a fix")
  {
    const std::string source =
        "struct [[sfs::component]] S {\n  [[sfs::hdie]] int a;\n  "
        "[[sfs::Range(0, 1)]] float b;\n  "
        "[[sfs::frobnicate]] int c; };";
    const ParseResult result = parseHeader(source, "S.h");
    const auto unknown = ofRule(result, RuleId::UnknownSfsAttribute);
    CHECK(unknown.size() == 3u);
    CHECK(unknown[0]->message ==
          "There is no attribute [[sfs::hdie]]. Use [[sfs::hide]] if that's "
          "what you meant.");
    CHECK(unknown[0]->range.startRow == 1u);
    CHECK(unknown[0]->fixTitle == "Change to [[sfs::hide]]");
    CHECK(applyFix(source, *unknown[0]).find("[[sfs::hide]] int a;") !=
          std::string::npos);
    CHECK(unknown[1]->message.find(
              "Use [[sfs::range]] if that's what you meant.") !=
          std::string::npos);
    CHECK(unknown[2]->message == "There is no attribute [[sfs::frobnicate]].");
    CHECK(unknown[2]->fix.empty());
    // The field without its attribute is still reflected.
    CHECK(findField(*result.type, "a") != nullptr);
  }

  TEST("an attribute on the wrong target should warn and be ignored")
  {
    const ParseResult onField = parseHeader(
        "struct [[sfs::component]] S { [[sfs::component]] int a; };", "S.h");
    CHECK(hasRule(
        onField,
        RuleId::AttributeTarget,
        "[[sfs::component]] goes on a type, not a field, so it's ignored "
        "here. Move it to the type."));
    CHECK(findField(*onField.type, "a") != nullptr);

    const ParseResult onType = parseHeader(
        "struct [[sfs::hide, sfs::component]] Thing { int a; };", "Thing.h");
    CHECK(hasRule(
        onType,
        RuleId::AttributeTarget,
        "[[sfs::hide]] goes on a field, not a type, so it's ignored here. "
        "Move it to a field."));
    CHECK(onType.type.has_value());
  }

  TEST("each argument shape should be checked")
  {
    const ParseResult result = parseHeader(R"(
      struct [[sfs::component]] S
      {
        bool on = false;
        [[sfs::range(0)]] float a = 0;
        [[sfs::range(0, 1)]] float b = 0;
        [[sfs::showIf(on, on)]] float c = 0;
        [[sfs::showIf(!on)]] float d = 0;
        [[sfs::showIf(1 + 2)]] float e = 0;
        [[sfs::hide()]] float f = 0;
        [[sfs::color(1)]] glm::vec3 g;
        [[sfs::part("")]] sfs::Entity h;
      };
    )",
                                           "S.h");
    CHECK(hasRule(result,
                  RuleId::AttributeArguments,
                  "[[sfs::range]] needs two arguments. Write (min, max)."));
    CHECK(!findField(*result.type, "a")->range.has_value());
    CHECK(findField(*result.type, "b")->range.has_value());
    CHECK(ofRule(result, RuleId::AttributeArguments).size() == 6u);
    CHECK(findField(*result.type, "c")->showIf.empty());
    CHECK(findField(*result.type, "d")->showIf == "!on");
    CHECK(findField(*result.type, "e")->showIf.empty());
    CHECK(hasRule(result,
                  RuleId::AttributeArguments,
                  "[[sfs::hide]] takes no arguments"));
    CHECK(findField(*result.type, "f") == nullptr); // still applied
    CHECK(hasRule(result,
                  RuleId::AttributeArguments,
                  "[[sfs::color]] takes no arguments"));
    CHECK(findField(*result.type, "g")->color);
    CHECK(hasRule(result,
                  RuleId::AttributeArguments,
                  "[[sfs::part]] takes a node name, a component type or "
                  "both."));
  }

  TEST("an attribute on a field kind it doesn't apply to should be ignored")
  {
    const ParseResult result = parseHeader(
        "struct [[sfs::component]] S { [[sfs::color]] float a = 0; "
        "[[sfs::part(\"x\")]] int b = "
        "0; [[sfs::range(0, 1)]] glm::vec3 c; [[sfs::texture]] float d = 0; "
        "[[sfs::color]] glm::vec4 ok; };",
        "S.h");
    CHECK(
        hasRule(result,
                RuleId::AttributeFieldType,
                "[[sfs::color]] is for glm::vec3 and glm::vec4 fields, so it's "
                "ignored here."));
    CHECK(
        hasRule(result,
                RuleId::AttributeFieldType,
                "[[sfs::part]] is for sfs::Entity and std::vector<sfs::Entity> "
                "fields, so it's ignored here."));
    CHECK(ofRule(result, RuleId::AttributeFieldType).size() == 4u);
    CHECK(!findField(*result.type, "a")->color);
    CHECK(findField(*result.type, "b")->part.empty());
    CHECK(!findField(*result.type, "c")->range.has_value());
    CHECK(!findField(*result.type, "d")->texture);
    CHECK(findField(*result.type, "ok")->color);
  }

  TEST("showIf should name a reflected bool field of the same type")
  {
    const ParseResult result = parseHeader(R"(
      struct [[sfs::component]] S
      {
        bool on = false;
        float level = 0;
        [[sfs::hide]] bool hidden = false;
        [[sfs::showIf(on)]] float a = 0;
        [[sfs::showIf(!missing)]] float b = 0;
        [[sfs::showIf(level)]] float c = 0;
        [[sfs::showIf(hidden)]] float d = 0;
      };
    )",
                                           "S.h");
    const auto targets = ofRule(result, RuleId::ShowIfTarget);
    CHECK(targets.size() == 3u);
    CHECK(hasRule(result,
                  RuleId::ShowIfTarget,
                  "[[sfs::showIf(!missing)]] names missing, but S has no "
                  "reflected bool field by that name."));
    // The attribute is kept: the Inspector shows a field whose switch is gone.
    CHECK(findField(*result.type, "b")->showIf == "!missing");

    const ParseResult derived = parseHeader(
        "struct Spec : sfs::VehicleSpec { [[sfs::showIf(baseFlag)]] float a "
        "= 0; };",
        "Spec.h");
    CHECK(ofRule(derived, RuleId::ShowIfTarget).empty());
  }

  TEST("diagnostics should carry the node's range; no-script-type the first "
       "line")
  {
    const ParseResult result = parseHeader(
        "#pragma once\nstruct [[sfs::component]] S {\n  int*   p;\n};", "S.h");
    const auto field = ofRule(result, RuleId::FieldType);
    CHECK(field.size() == 1u);
    CHECK(field[0]->range.startRow == 2u);
    CHECK(field[0]->range.startColumn == 5u);
    CHECK(field[0]->range.endColumn == 10u);

    const ParseResult none = parseHeader("#pragma once\n\nint x;\n", "Mine.h");
    const auto missing = ofRule(none, RuleId::NoScriptType);
    CHECK(missing.size() == 1u);
    CHECK(missing[0]->range.startRow == 0u);
    CHECK(missing[0]->range.endRow == 0u);
    CHECK(missing[0]->range.endColumn == 12u);
  }

  TEST("sfs-ignore forms should hide their rules on the right lines only")
  {
    const std::string source =
        "#pragma once\n"
        "struct [[sfs::component]] S\n"
        "{\n"
        "  int* a; // sfs-ignore(field-type)\n"
        "  int* b;\n"
        "  // sfs-ignore-next-line(field-type): a reason\n"
        "  int* c;\n"
        "  int* d; /* sfs-ignore( attribute-target ,  "
        "field-type ) */\n"
        "  int* e; // sfs-ignore(attribute-target)\n"
        "};\n";
    const ParseResult result = parseHeader(source, "S.h");
    const auto left = ofRule(result, RuleId::FieldType);
    CHECK(left.size() == 2u);
    CHECK(left.size() == 2u &&
          left[0]->message.find("field * b is") != std::string::npos);
    CHECK(left.size() == 2u &&
          left[1]->message.find("field * e is") != std::string::npos);
    CHECK(ofRule(result, RuleId::BadIgnore).empty());
    CHECK(result.suppressions.lines.size() == 4u);
    CHECK(result.suppressions.file.none());

    const ParseResult file = parseHeader(
        "#pragma once\n// sfs-ignore-file(no-script-type)\nint x;\n", "Mine.h");
    CHECK(file.diagnostics.empty());
    CHECK(file.suppressions.file.test(
        static_cast<std::size_t>(RuleId::NoScriptType)));
  }

  TEST("sfs-ignore in a string or later in a comment should not count")
  {
    const ParseResult result =
        parseHeader("const char* s = \"// sfs-ignore-file(no-script-type)\";\n"
                    "// see sfs-ignore-file(no-script-type)\n",
                    "Mine.h");
    CHECK(ofRule(result, RuleId::NoScriptType).size() == 1u);
    CHECK(result.suppressions.file.none());
  }

  TEST("errors should never be hidden")
  {
    const ParseResult result =
        parseHeader("// sfs-ignore-file(duplicate-type, script-base)\n"
                    "struct S : sfs::System, Other {};\n",
                    "S.h");
    CHECK(ofRule(result, RuleId::ScriptBase).size() == 1u);
    CHECK(hasRule(
        result,
        RuleId::BadIgnore,
        "The rule duplicate-type is an error, so it can't be ignored."));
    CHECK(hasRule(result,
                  RuleId::BadIgnore,
                  "The rule script-base is an error, so it can't be ignored."));
  }

  TEST("each bad sfs-ignore should warn, with fixes where one is clear")
  {
    const std::string source = "struct [[sfs::tag]] S {};\n"
                               "// sfs-ignore-file(own-entiy)\n"
                               "// sfs-ignore-file()\n"
                               "// sfs-ignore-next-line: no list\n"
                               "// sfs-ignore(field-type)\n"
                               "// sfs-ignore-file(field-type\n"
                               "// sfs-ignore-file(bad-ignore)\n"
                               "// sfs-ignored is another word\n";
    const ParseResult result = parseHeader(source, "S.h");
    const auto bad = ofRule(result, RuleId::BadIgnore);
    CHECK(bad.size() == 6u);

    if (bad.size() == 6u)
    {
      CHECK(bad[0]->message ==
            "There is no rule own-entiy to ignore. Use own-entity if that's "
            "what you meant.");
      CHECK(bad[0]->range.startRow == 1u);
      CHECK(bad[0]->range.startColumn == 19u);
      CHECK(applyFix(source, *bad[0]).find("sfs-ignore-file(own-entity)") !=
            std::string::npos);
      CHECK(
          bad[1]->message ==
          "This sfs-ignore comment names no rule. Name the rules it hides, as "
          "in sfs-ignore(own-entity).");
      CHECK(
          bad[2]->message ==
          "This sfs-ignore comment names no rule. Name the rules it hides, as "
          "in sfs-ignore(own-entity).");
      CHECK(bad[3]->message ==
            "This sfs-ignore comment covers only its own line, which has no "
            "code. Use sfs-ignore-next-line instead.");
      CHECK(applyFix(source, *bad[3])
                .find("// sfs-ignore-next-line(field-type)\n") !=
            std::string::npos);
      CHECK(bad[4]->message.find("isn't closed") != std::string::npos);
      CHECK(bad[5]->message ==
            "The rule bad-ignore can't be ignored. Fix the sfs-ignore comment "
            "instead.");
    }

    // A misspelt directive name hides nothing, and gets a did-you-mean.
    const std::string misspelt =
        "struct [[sfs::tag]] S {};\n// sfs-ignore-nextline(field-type)\n"
        "// sfs-ignore-all(field-type)\n";
    const ParseResult names = parseHeader(misspelt, "S.h");
    const auto namesBad = ofRule(names, RuleId::BadIgnore);
    CHECK(namesBad.size() == 2u);

    if (namesBad.size() == 2u)
    {
      CHECK(namesBad[0]->message ==
            "There is no directive sfs-ignore-nextline. Use "
            "sfs-ignore-next-line if that's what you meant.");
      CHECK(applyFix(misspelt, *namesBad[0])
                .find("// sfs-ignore-next-line(field-type)") !=
            std::string::npos);
      CHECK(namesBad[1]->message.starts_with(
          "There is no directive sfs-ignore-all."));
    }

    CHECK(names.suppressions.lines.empty());

    // bad-ignore can't hide itself.
    const ParseResult self = parseHeader(
        "struct [[sfs::tag]] S {};\n// sfs-ignore-file(bad-ignore, nope)\n",
        "S.h");
    CHECK(ofRule(self, RuleId::BadIgnore).size() == 2u);
  }

  TEST("sfs-codegen should print the rule, honour sfs-ignore and still fail "
       "on errors")
  {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "sfsCodegenCliTest";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "Quiet.h") << "#pragma once\n"
                                      "// sfs-ignore-file(no-script-type)\n"
                                      "int helper();\n";
    std::ofstream(dir / "Loud.h") << "int helper2();\n";
    const auto run = [&](const std::string& headers)
    {
      const std::string command = "\"" SFS_CODEGEN_PATH
                                  "\" --module m --function f --output \"" +
                                  (dir / "out.cpp").string() + "\" " + headers +
                                  " 2> \"" + (dir / "err.txt").string() + "\"";
      return testing::runCommand(command);
    };
    CHECK(run("\"" + (dir / "Quiet.h").string() + "\" \"" +
              (dir / "Loud.h").string() + "\"") == 0);
    const std::string printed = readText(dir / "err.txt");
    CHECK(printed.find("Quiet.h") == std::string::npos);
    CHECK(printed.find("Loud.h:1: warning: Nothing in this header is "
                       "registered") != std::string::npos);

    std::ofstream(dir / "Bad.h") << "// sfs-ignore-file(script-base)\n"
                                    "struct Bad : sfs::System, Other {};\n";
    CHECK(run("\"" + (dir / "Bad.h").string() + "\"") != 0);
    CHECK(readText(dir / "err.txt").find("error: ") != std::string::npos);
    std::filesystem::remove_all(dir);
  }

  TEST("the docs' attribute table should be the attribute table's")
  {
    const std::string block = docsBlock(
        std::filesystem::path(SFS_DOCS_DIR) / "core/reflection/index.md",
        "sfs-attributes");
    CHECK(block == attributeDocsTable());

    if (block != attributeDocsTable())
      std::fprintf(stderr,
                   "docs/core/reflection/index.md should hold:\n%s",
                   attributeDocsTable().c_str());
  }

  TEST("the docs' rule table should be the rule table's")
  {
    const std::string block = docsBlock(
        std::filesystem::path(SFS_DOCS_DIR) / "editor/sfs-lsp/index.md",
        "sfs-rules");
    CHECK(block == ruleDocsTable());

    if (block != ruleDocsTable())
      std::fprintf(stderr,
                   "docs/editor/sfs-lsp/index.md should hold:\n%s",
                   ruleDocsTable().c_str());
  }

  return testing::report("codegenTests");
}
