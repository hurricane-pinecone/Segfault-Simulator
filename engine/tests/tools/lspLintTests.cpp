#include "../testHarness.h"
#include "document.h"
#include "lintSupport.h"
#include "lspFeatures.h"
#include "lspTestSupport.h"
#include "projectIndex.h"
#include "server.h"
#include "sfs/codegen/model.h"
#include "sfs/codegen/parser.h"
#include "sfs/codegen/rules.h"

#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace sfs::lsp;
using nlohmann::json;
using sfs::codegen::RuleId;

namespace
{

// A temporary SFS project with a few script headers, for the project index.
struct Project
{
  std::filesystem::path root =
      std::filesystem::temp_directory_path() / "sfsLspLintProject";
  ProjectIndex index;

  Project()
  {
    std::filesystem::remove_all(root);
    lspTest::writeFile(root / "project.sfsproj", "{}");
    lspTest::writeFile(root / "scripts/systems/SpawnSystem.h",
                       "#pragma once\nclass SpawnSystem : public sfs::System { "
                       "public: int map(); };\n");
    lspTest::writeFile(root / "scripts/systems/HealthSystem.h",
                       "#pragma once\nclass HealthSystem : public "
                       "sfs::System { public: void update(double) override; "
                       "};\n");
    lspTest::writeFile(root / "scripts/components/Health.h",
                       "#pragma once\nstruct [[sfs::component]] Health { "
                       "float points = 0; };\n");
    // A plain struct, for unmarked-component-use.
    lspTest::writeFile(root / "scripts/utils/Scratch.h",
                       "#pragma once\n// sfs-ignore-file(no-script-type)\n"
                       "struct Scratch { int a = 0; };\n");
    lspTest::writeFile(root / "scripts/components/Mount.h",
                       "#pragma once\nstruct [[sfs::relationship]] Mount "
                       "{};\n");
    // A system that consumes a request and responds to it, for
    // response-sent-twice.
    lspTest::writeFile(root / "scripts/systems/CombatSystem.h",
                       "#pragma once\nclass CombatSystem : public "
                       "sfs::System { void update(double) override; };\n");
    lspTest::writeFile(
        root / "scripts/systems/CombatSystem.cpp",
        "void CombatSystem::create() { m_paths = consumer<PathRequest>(); "
        "}\n"
        "void CombatSystem::update(double)\n{\n"
        "  for (auto [e, request, responder] : m_paths.read())\n"
        "    responder.respond(PathFoundResponse{1});\n}\n");
    lspTest::writeFile(
        root / "scripts/events/PathEvents.h",
        "#pragma once\n"
        "struct [[sfs::event_response]] PathFoundResponse { int outcome = 0; "
        "};\n"
        "struct [[sfs::event_request(PathFoundResponse, failure = "
        "PathFailedResponse)]] "
        "PathRequest { int goal = 0; };\n");
    index.start(root);
    index.indexAll(lspTest::parser());
  }

  ~Project() { std::filesystem::remove_all(root); }
};

const std::string kQueryHead = "using namespace sfs;\nvoid f()\n{\n";

// The fix of the first diagnostic of `rule`, applied, and the result analysed
// again.
std::unique_ptr<Document> fixed(const Document& document,
                                RuleId rule,
                                const ProjectIndex* index = nullptr)
{
  const sfs::codegen::Diagnostic* diagnostic = lspTest::first(document, rule);

  if (!diagnostic)
    return lspTest::analysed(document.text, document.path, index);

  return lspTest::analysed(lspTest::applyEdits(document.text, diagnostic->fix),
                           document.path,
                           index);
}

// Whether a document's only diagnostics are mutable-read's and
// unused-row-component's, which code a fix leaves only reading a component, or
// binding one it never uses, may well have.
bool onlyFollowUps(const Document& document)
{
  for (const sfs::codegen::Diagnostic& diagnostic : document.diagnostics)
    if (diagnostic.rule != RuleId::MutableRead &&
        diagnostic.rule != RuleId::UnusedRowComponent)
      return false;

  return true;
}

// `text` with the first fix of `rule` applied again and again, as --fix
// does, until none is left (or `passes` were applied).
std::string fixedAll(std::string text, RuleId rule, int passes = 10)
{
  for (int i = 0; i < passes; ++i)
  {
    const auto now = lspTest::analysed(text);
    const sfs::codegen::Diagnostic* next = lspTest::first(*now, rule);

    if (!next || next->fix.empty())
      break;

    text = lspTest::applyEdits(text, next->fix);
  }

  return text;
}

// Whether `code` compiles against the engine's headers with the build's own
// compiler, syntax only; what it says goes to the output when it doesn't.
bool compilesWithEngine(const std::string& name, const std::string& code)
{
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "sfsLspFixCompile";
  std::filesystem::create_directories(dir);
  const std::filesystem::path file = dir / name;
  const std::filesystem::path errors = dir / (name + ".txt");
  std::ofstream(file) << code;
#if defined(_MSC_VER)
  const std::string command =
      "\"" SFS_CXX_COMPILER
      "\" /nologo /std:c++latest /Zs /EHsc /I\"" SFS_ENGINE_INCLUDE_DIR
      "\" \"" +
      file.string() + "\" > \"" + errors.string() + "\"";
#else
  const std::string command =
      "\"" SFS_CXX_COMPILER "\" -std=c++23 -fsyntax-only -Wno-attributes "
      "-I\"" SFS_ENGINE_INCLUDE_DIR "\" \"" +
      file.string() + "\" 2> \"" + errors.string() + "\"";
#endif
  const int status = testing::runCommand(command);

  if (status != 0)
  {
    std::ifstream in(errors);
    std::stringstream printed;
    printed << in.rdbuf();
    std::printf("      %s:\n%s\n", name.c_str(), printed.str().c_str());
  }

  std::filesystem::remove(file);
  std::filesystem::remove(errors);
  return status == 0;
}

// Fixtures that make every rule report, codegen's included: each a path
// under a project's scripts/ folder and its text.
std::vector<std::pair<std::string, std::string>> everyRuleFixtures()
{
  return {
      {"t/S.h",
       "struct [[sfs::component]] S { [[sfs::hide]] int a; };\n"
       "namespace b { struct [[sfs::tag]] S {}; }\n"},
      {"t/Spec.h",
       "struct [[sfs::component]] Spec : sfs::ScriptableObject {};\n"},
      {"t/Boss.h", "struct Boss : A, B { [[sfs::hide]] int y; };\n"},
      {"t/Health.h",
       "struct [[sfs::component]] Health\n{\n  [[sfs::hdie]] int a;\n  "
       "[[sfs::component]] int b;\n"
       "  [[sfs::range(1)]] float c;\n  [[sfs::color]] float d;\n"
       "  [[sfs::showIf(nope)]] int e;\n  int* f;\n  sfs::Entity g;\n};\n"
       "struct [[sfs::component]] Outer { struct [[sfs::component]] Inner "
       "{}; };\n"},
      {"t/Helper.h", "struct Other { [[sfs::hide]] int a; };\n"},
      {"t/Both.h", "struct [[sfs::component, sfs::event_news]] Both {};\n"},
      {"t/Twice.h",
       "struct [[sfs::event_news, sfs::event_response]] Twice {};\n"},
      {"t/Scoreboard.h",
       "struct [[sfs::component, sfs::scene_data]] Scoreboard {};\n"},
      {"t/Rig.h",
       "struct Rig : sfs::GameObject { "
       "[[sfs::hide]] int a; sfs::Entity target; "
       "};\n"},
      {"t/file.cpp",
       "using namespace sfs;\nclass Mover : public sfs::System\n{\n"
       "  std::map<sfs::Entity, int> m_map;\n"
       "  Mover()\n  {\n    registerComponent<A>();\n"
       "    registerComponent<sfs::With<F>>();\n"
       "    registerComponent<Any<B, C>>();\n"
       "    registerComponent<Any<D, E>>();\n  }\n"
       "  void update(double) override\n  {\n    registerComponent<A>();\n"
       "    query<A, Any<B>>();\n    query<A, Any<A, B>>();\n"
       "    query<A, A>();\n    query<Any<A, B>, Excluding<A>>();\n"
       "    query<A, Excluding<A>>();\n"
       "    m_moved = consumer<Moved>();\n"
       "    for (auto [v, r, responder] : m_paths.read())\n"
       "      responder.respond(PathFoundResponse{});\n"
       "    for (const sfs::Entity& e : registry->query<A>())\n"
       "      e.getComponent<A>().x = 1;\n"
       "    for (const sfs::Entity& e : registry->query<A>())\n"
       "      if (e.hasComponent<B>())\n"
       "        e.getComponent<B>()->y = 1;\n  }\n"
       "  void onEntityAdded(sfs::Entity e) override { "
       "registry->destroyEntity(e); }\n"
       "};\n"
       "void take(Tree& tree);\n"
       "void f(sfs::Entity entity)\n{\n  auto& s = entity.getComponent<S>();\n"
       "  s.entity = entity;\n  if (entity.isAlive()) {}\n"
       "  if (entity.hasComponent<B>())\n    entity.getComponent<B>().y = 1;\n"
       "  take(entity.getComponent<Tree>());\n}\n"
       "[[nodiscrad]] int g();\n// sfs-ignore(own-entiy)\n"
       "struct [[sfs::component]] Holder { sfs::EventConsumer<Moved> moved; "
       "};\n"},
      {"t/rows.cpp",
       "void g()\n{\n  for (auto [e, a] : registry->query<A>())\n"
       "    a.x = 1;\n  for (A a : registry->query<A>())\n    n += a.x;\n"
       "  for (auto [e, a, health] : registry->query<A, Health>())\n"
       "    use(e, a);\n}\n"},
      {"t/reads.cpp",
       "float h(sfs::Entity e) { return e.getComponent<A>()->x; }\n"},
      {"t/Side.h", "struct [[sfs::relationship(sideways)]] Side {};\n"},
      {"t/components/Loose.h", "struct Loose { int a = 0; };\n"},
      {"t/Flag.h",
       "struct [[sfs::tag]] Flag { int a = 0; };\n"
       "struct [[sfs::component]] Empty {};\n"},
      {"t/use.cpp", "void use(sfs::Entity e) { e.addComponent<Scratch>(); }\n"},
      {"t/scan.cpp",
       "sfs::Entity riderOf(const sfs::Entity& mount)\n{\n"
       "  for (auto [rider, ride] : registry->query<const Ride>())\n"
       "    if (ride.mount == mount)\n      return rider;\n\n"
       "  return {};\n}\n"},
      {"t/walks.cpp",
       "sfs::Entity enemyOf(sfs::Entity hit)\n{\n"
       "  for (sfs::Entity at = hit; at.isValid(); "
       "at = sfs::hierarchy::parentOf(at))\n"
       "    if (at.hasComponent<Enemy>())\n      return at;\n\n"
       "  return {};\n}\n"
       "void light(sfs::Entity robot)\n{\n"
       "  for (const sfs::Entity node : sfs::hierarchy::descendants(robot))\n"
       "    if (node.hasComponent<Lamp>())\n      count(node);\n}\n"},
      {"t/events.cpp",
       "class Spinner : public sfs::GameObject\n{\n"
       "  void onCreate(sfs::Scene& scene) override { auto once = "
       "scene.events().consumer<Moved>(); }\n"
       "  void onUpdate(double) override { m_moved = "
       "scene().events().consumer<Moved>(); }\n};\n"},
      {"systems/HealthSystem.cpp",
       "void HealthSystem::update(double) { "
       "registry->getSystem<SpawnSystem>(); }\n"},
      {"t/Keeper.h",
       "class Keeper : public sfs::System\n{\n"
       "  sfs::facility::Physics3D m_physics;\n};\n"},
      {"t/Values.h",
       "enum class Plain { A };\n"
       "struct [[sfs::reflect]] Based : Other { int a; };\n"
       "struct [[sfs::reflect]] Node { std::vector<Branch> branches; };\n"
       "struct [[sfs::reflect]] Branch { Node node; };\n"
       "struct [[sfs::reflect]] Point { sfs::Entity at; };\n"
       "struct [[sfs::component]] Hp { int a; };\n"
       "namespace n { enum class [[sfs::reflect]] Kind { A }; }\n"
       "namespace n { enum class [[sfs::reflect]] Kind { B }; }\n"
       "struct [[sfs::reflect]] D0 { int a; };\n"
       "struct [[sfs::reflect]] D1 { D0 a; };\n"
       "struct [[sfs::reflect]] D2 { D1 a; };\n"
       "struct [[sfs::reflect]] D3 { D2 a; };\n"
       "struct [[sfs::reflect]] D4 { D3 a; };\n"
       "struct [[sfs::reflect]] D5 { D4 a; };\n"
       "struct [[sfs::reflect]] D6 { D5 a; };\n"
       "struct [[sfs::reflect]] D7 { D6 a; };\n"
       "struct [[sfs::reflect]] D8 { D7 a; };\n"
       "struct [[sfs::component]] Values\n{\n  Plain plain;\n"
       "  std::vector<std::vector<int>> grid;\n  Hp hp;\n  n::Kind kind;\n"
       "  Node node;\n  D8 deep;\n};\n"},
      {"t/Squad.h",
       "class Squad : public sfs::Service\n{\n"
       "  void create() override {}\n  void update(double);\n"
       "  sfs::Registry* m_registry = nullptr;\n};\n"
       "inline int g = sfs::detail::EventHost::kind;\n"},
      {"t/Timer.cpp",
       "double started() { return std::chrono::duration<double>("
       "std::chrono::steady_clock::now().time_since_epoch()).count(); }\n"},
  };
}

} // namespace

int main()
{
  TEST("sameSpelling should skip whitespace on both sides")
  {
    CHECK(lint::sameSpelling("const Door", "const Door"));
    CHECK(lint::sameSpelling("a b", "a  b"));
    CHECK(lint::sameSpelling("  a\tb ", "a b"));
    CHECK(lint::sameSpelling("std::vector<int>", "std::vector< int >"));
    CHECK(lint::sameSpelling("", "   "));
    CHECK(!lint::sameSpelling("const Door", "const Doors"));
    CHECK(!lint::sameSpelling("a b c", "a b"));
    CHECK(!lint::sameSpelling("Door", ""));
  }

  TEST("single-any should flag one-component groups, with a fix")
  {
    const auto doc = lspTest::analysed(
        "void f()\n{\n  scene().query<A, sfs::Any<B>>();\n}\n");
    CHECK(lspTest::count(*doc, RuleId::SingleAny) == 1u);
    const auto after = fixed(*doc, RuleId::SingleAny);
    CHECK(after->text.find("query<A, B>()") != std::string::npos);
    CHECK(after->diagnostics.empty());
    // A pack is not one component, and a game's own Any isn't SFS's.
    CHECK(lspTest::analysed("template <typename... Ts> void f() { query<A, "
                            "sfs::Any<Ts...>>(); }")
              ->diagnostics.empty());
    CHECK(lspTest::analysed("void f() { query<A, Any<B>>(); }")
              ->diagnostics.empty());
    CHECK(lspTest::count(
              *lspTest::analysed(kQueryHead + "  query<A, Any<B>>();\n}\n"),
              RuleId::SingleAny) == 1u);
    CHECK(
        lspTest::count(*lspTest::analysed(
                           "using sfs::Any;\nvoid f() { query<A, Any<B>>(); }"),
                       RuleId::SingleAny) == 1u);
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "namespace sfs { void f() { query<A, Any<B>>(); } }"),
              RuleId::SingleAny) == 1u);
  }

  TEST("any-always-met, duplicate-term and excluded-any-member should flag and "
       "fix")
  {
    const auto always =
        lspTest::analysed(kQueryHead + "  query<A, Any<A, B>>();\n}\n");
    CHECK(lspTest::count(*always, RuleId::AnyAlwaysMet) == 1u);
    const auto alwaysFixed = fixed(*always, RuleId::AnyAlwaysMet);
    CHECK(alwaysFixed->text.find("query<A>()") != std::string::npos);
    CHECK(alwaysFixed->diagnostics.empty());

    const auto twice = lspTest::analysed(
        kQueryHead + "  query<A, B, A>();\n  query<Any<B, C, B>>();\n"
                     "  query<A, Excluding<C>, Excluding<C, D>>();\n}\n");
    CHECK(lspTest::count(*twice, RuleId::DuplicateTerm) == 3u);
    const auto twiceFixed = fixed(*twice, RuleId::DuplicateTerm);
    CHECK(twiceFixed->text.find("query<A, B>()") != std::string::npos);

    const auto excluded = lspTest::analysed(
        kQueryHead + "  query<Any<A, B>, Excluding<A>>();\n}\n");
    CHECK(lspTest::count(*excluded, RuleId::ExcludedAnyMember) == 1u);
    const auto excludedFixed = fixed(*excluded, RuleId::ExcludedAnyMember);
    CHECK(excludedFixed->text.find("query<Any<B>, Excluding<A>>()") !=
          std::string::npos);
    CHECK(lspTest::count(*excludedFixed, RuleId::SingleAny) ==
          1u); // then single-any follows

    CHECK(lspTest::analysed(kQueryHead +
                            "  query<A, Any<B, C>, Excluding<D>>();\n}\n")
              ->diagnostics.empty());
  }

  TEST("matches-nothing should flag terms that can never match, without a fix")
  {
    const auto doc = lspTest::analysed(
        kQueryHead + "  query<A, Excluding<A>>();\n  query<Any<B, C>, "
                     "Excluding<B, C>>();\n}\n");
    CHECK(lspTest::count(*doc, RuleId::MatchesNothing) == 2u);
    const auto* first = lspTest::first(*doc, RuleId::MatchesNothing);
    CHECK(first &&
          first->message ==
              "This query matches nothing, because A is both required and "
              "excluded. Keep it in only one of the two.");
    CHECK(first && first->fix.empty());
    CHECK(lspTest::analysed(kQueryHead + "  query<A, Excluding<B>>();\n}\n")
              ->diagnostics.empty());
  }

  TEST("a system's registerComponent set should be one term list")
  {
    const std::string source =
        "class Mover : public sfs::System\n{\npublic:\n  Mover()\n  {\n"
        "    registerComponent<A>();\n    registerComponent<sfs::Any<A, "
        "B>>();\n"
        "    registerComponent<sfs::Any<C, D>>();\n  }\n};\n";
    const auto doc = lspTest::analysed(source);
    CHECK(lspTest::count(*doc, RuleId::AnyAlwaysMet) == 1u);
    CHECK(lspTest::count(*doc, RuleId::SecondAny) == 1u);
    const auto after = fixed(*doc, RuleId::AnyAlwaysMet);
    CHECK(after->text.find("sfs::Any<A, B>") == std::string::npos);
    CHECK(after->text.find("    registerComponent<A>();\n    "
                           "registerComponent<sfs::Any<C, D>>();\n") !=
          std::string::npos);
    CHECK(lspTest::count(*after, RuleId::SecondAny) == 0u);

    // create() too, and out of line.
    const auto outOfLine = lspTest::analysed(
        "class Mover : public sfs::System { void create() override; };\n"
        "void Mover::create() { registerComponent<A>(); "
        "registerComponent<A>(); }\n");
    CHECK(lspTest::count(*outOfLine, RuleId::DuplicateTerm) == 1u);
    // Not a system: nothing.
    CHECK(lspTest::analysed("class Other { Other() { registerComponent<A>(); "
                            "registerComponent<A>(); } };")
              ->diagnostics.empty());
  }

  TEST("late-register and hook-mutates should flag calls in hooks and update")
  {
    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n  void update(double) override { "
        "registerComponent<A>(); }\n"
        "  void onEntityAdded(sfs::Entity e) override { e.addComponent<B>(); "
        "registry->destroyEntity(e); }\n"
        "  void helper() { registerComponent<A>(); addComponent<B>(); }\n"
        "  void create() override { observe<A>([this](sfs::Entity e) { "
        "e.removeComponent<A>(); registerComponent<C>(); }); }\n"
        "};\n");
    CHECK(lspTest::count(*doc, RuleId::LateRegister) == 2u);
    // A hook may change its own entity's components; destroying one is flagged.
    CHECK(lspTest::count(*doc, RuleId::HookMutates) == 1u);
  }

  TEST("hook-mutates should allow a hook's own entity and flag everything else")
  {
    // Written like the engine's TransformSystem.
    const auto own = lspTest::analysed(
        "class CacheSystem : public sfs::System { void onEntityAdded(const "
        "sfs::Entity& entity) override; void onEntityRemoved(sfs::Entity "
        "entity) override; };\n"
        "void CacheSystem::onEntityAdded(const sfs::Entity& entity) { "
        "sfs::Entity(entity).addComponent<Cache>(); "
        "registry->addTag<Seen>(entity); }\n"
        "void CacheSystem::onEntityRemoved(sfs::Entity entity) { "
        "entity.removeComponent<Cache>(); }\n");
    CHECK(lspTest::count(*own, RuleId::HookMutates) == 0u);
    const auto others = lspTest::analysed(
        "class CacheSystem : public sfs::System\n{\n"
        "  void onEntityAdded(sfs::Entity entity) override\n  {\n"
        "    target.addComponent<Cache>();\n"
        "    registry->removeComponent<Cache>(other);\n"
        "    registry->createEntity();\n"
        "    registry->addSystem<More>();\n  }\n"
        "  void create() override { observe<A>(nullptr, [this](sfs::Entity e) "
        "{ e.removeComponent<B>(); registry->destroyEntity(e); }); }\n};\n");
    CHECK(lspTest::count(*others, RuleId::HookMutates) == 5u);
    const auto* first = lspTest::first(*others, RuleId::HookMutates);
    CHECK(first && first->message.starts_with(
                       "This onEntityAdded() runs while the lists are being "
                       "updated, so it should change only its own entity's "
                       "components."));
  }

  TEST("the walk should survive code nested tens of thousands deep")
  {
    std::string sum = "int f() { return 1";

    for (int i = 0; i < 60000; ++i)
      sum += "+1";

    sum += "; }\n";
    const auto deepSum = lspTest::analysed(sum, "/t/deep.cpp");
    CHECK(deepSum->diagnostics.empty());
    std::string nested = "struct Deep { int a = ";
    nested +=
        std::string(30000, '(') + "1" + std::string(30000, ')') + "; };\n";
    const auto deepHeader = lspTest::analysed(nested, "/t/Deep.h");
    CHECK(deepHeader->tree != nullptr);
    const sfs::codegen::ParseResult codegen = sfs::codegen::parseHeader(
        "struct [[sfs::component]] Deep { int a = " + std::string(30000, '(') +
            "1" + std::string(30000, ')') + "; };\n",
        "Deep.h");
    CHECK(codegen.type.has_value());
  }

  TEST("system-lookup should flag every system lookup in a project's code, "
       "and nothing outside one")
  {
    Project project;
    const std::string source =
        "class HealthSystem : public sfs::System { void update(double) "
        "override; };\n"
        "void HealthSystem::update(double)\n{\n  auto& spawns = "
        "registry->getSystem<SpawnSystem>();\n"
        "  auto* render = registry->tryGetSystem<sfs::RenderSystem>();\n  "
        "registry->hasSystem<HealthSystem>();\n}\n"
        "class Squad : public sfs::Service { void create() override { "
        "auto* s = tryGetSystem<SpawnSystem>(); } };\n"
        "class Door : public sfs::GameObject { void onUpdate(double) override "
        "{ scene().getSystem<SpawnSystem>(); } };\n"
        "class Level : public sfs::Scene { void onInit() override { "
        "forEachSystem([](sfs::System&) {}); } };\n"
        "void freeFunction(sfs::Scene& scene) { "
        "scene.tryGetSystem<SpawnSystem>(); }\n"
        "void physicsOnly() { auto p = sfs::facility::Physics3D{}; "
        "getSystems(); }\n"
        "class Arena : public sfs::StandardScene { void onInit() override { "
        "auto& render = renderSystem(); } };\n"
        "void tally(Inventory& inventory) { inventory.hasSystem(); }\n";
    const auto doc =
        lspTest::analysed(source,
                          project.root / "scripts/systems/HealthSystem.cpp",
                          &project.index);
    // (A game's own inventory.hasSystem() isn't a lookup: no registry or
    // scene receives it.)
    CHECK(lspTest::count(*doc, RuleId::SystemLookup) == 8u);
    const auto* found = lspTest::first(*doc, RuleId::SystemLookup);
    CHECK(found && found->range.startRow == 3u &&
          found->message ==
              "Game code should not look systems up, as this getSystem() "
              "does. Use the engine's facilities (physics(), navigation(), "
              "graphics(), ...) for engine features; read game state from "
              "components and scene data, and send what one part tells "
              "another as an event.");
    // A util's lookup is flagged as anyone's.
    const auto util =
        lspTest::analysed("inline void reach(sfs::Registry& registry) { "
                          "registry.tryGetSystem<SpawnSystem>(); }\n",
                          project.root / "scripts/utils/Reach.h",
                          &project.index);
    CHECK(lspTest::count(*util, RuleId::SystemLookup) == 1u);
    // The SFS tree isn't a project: no index, no lint.
    CHECK(lspTest::count(*lspTest::analysed(source, "engine/src/health.cpp"),
                         RuleId::SystemLookup) == 0u);
    // The retired rule reports nothing.
    CHECK(lspTest::count(*doc, RuleId::SystemReadsSystem) == 0u);
  }

  TEST("wall-clock should flag every read of the wall clock in a project's "
       "code, keep quiet for the time facility and a stopwatch, and check "
       "nothing outside a project")
  {
    Project project;
    const std::string source =
        "#include <chrono>\n"
        "class SpawnSystem : public sfs::System { void update(double) "
        "override; };\n"
        "void SpawnSystem::update(double)\n{\n"
        "  const auto started = std::chrono::steady_clock::now();\n"
        "  const auto stamp = std::chrono::system_clock::now();\n"
        "  auto fine = std::chrono::high_resolution_clock::now();\n"
        "  using namespace std::chrono;\n"
        "  auto bare = steady_clock::now();\n"
        "  const unsigned ticks = SDL_GetTicks();\n"
        "  const auto counter = ::SDL_GetPerformanceCounter();\n"
        "  auto due = sfs::nav::PlanScheduler::Clock::now();\n"
        "  const double now = time().gameTime();\n"
        "  const double real = time().realTime();\n"
        "  const sfs::Stopwatch watch;\n"
        "  const double ms = watch.milliseconds();\n"
        "  const auto when = time().realNow();\n"
        "  const double later = schedule.now();\n"
        "  const double clock = Clock::now();\n"
        "}\n";
    const auto doc =
        lspTest::analysed(source,
                          project.root / "scripts/systems/SpawnSystem.cpp",
                          &project.index);
    // A game's own clock (schedule.now(), Clock::now()) isn't the wall clock.
    CHECK(lspTest::count(*doc, RuleId::WallClock) == 7u);
    const auto* found = lspTest::first(*doc, RuleId::WallClock);
    CHECK(found && found->range.startRow == 4u &&
          found->message ==
              "Game code should not read the wall clock, as this "
              "std::chrono::steady_clock::now() does: a run on a fixed frame "
              "time would play differently each time. Time gameplay by the "
              "time() facility's gameTime() or frame(); realTime() only for "
              "what follows the player's own time, such as a display's "
              "refresh, and diagnostics with sfs::Stopwatch.");
    // The C library's reads, and a now() on the file's alias of a clock; the
    // facility's time(), a game's own clock() and an alias of something else
    // are not.
    const auto cLibrary =
        lspTest::analysed("#include <ctime>\n"
                          "using Ticks = std::chrono::steady_clock;\n"
                          "typedef std::chrono::system_clock Wall;\n"
                          "using Score = int;\n"
                          "void SpawnSystem::update(double)\n{\n"
                          "  const auto a = std::time(nullptr);\n"
                          "  const auto b = ::time(nullptr);\n"
                          "  const auto c = time(nullptr);\n"
                          "  const auto d = std::clock();\n"
                          "  timespec ts;\n"
                          "  clock_gettime(CLOCK_MONOTONIC, &ts);\n"
                          "  std::timespec_get(&ts, TIME_UTC);\n"
                          "  timeval tv;\n"
                          "  gettimeofday(&tv, nullptr);\n"
                          "  const auto e = Ticks::now();\n"
                          "  const auto f = Wall::now();\n"
                          "  const double g = time().gameTime();\n"
                          "  const double h = clock();\n"
                          "  const double i = Score::now();\n"
                          "}\n",
                          project.root / "scripts/systems/SpawnSystem.cpp",
                          &project.index);
    CHECK(lspTest::count(*cLibrary, RuleId::WallClock) == 9u);
    // A game object's and a util's reads are flagged as a system's.
    const auto object = lspTest::analysed(
        "class Blinker : public sfs::GameObject { void onUpdate(double) "
        "override { const auto t = SDL_GetTicksNS(); } };\n"
        "inline double secondsNow() { return std::chrono::duration<double>("
        "std::chrono::steady_clock::now().time_since_epoch()).count(); }\n",
        project.root / "scripts/objects/Blinker.h",
        &project.index);
    CHECK(lspTest::count(*object, RuleId::WallClock) == 2u);
    // An sfs-ignore comment hides one, as any warning.
    const auto ignored = lspTest::analysed(
        "double stamp() { return std::chrono::duration<double>("
        "std::chrono::system_clock::now().time_since_epoch()).count(); } "
        "// sfs-ignore(wall-clock): a report's date\n",
        project.root / "scripts/objects/Report.cpp",
        &project.index);
    CHECK(lspTest::count(*ignored, RuleId::WallClock) == 0u);
    // The SFS tree isn't a project: the engine's own clocks are its business.
    CHECK(lspTest::count(*lspTest::analysed(source, "engine/src/spawn.cpp"),
                         RuleId::WallClock) == 0u);
  }

  TEST("keeps-facility should flag a facility kept in a member, and not one "
       "in a local, a parameter or a plain struct")
  {
    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  sfs::facility::Physics3D m_physics;\n"
        "  void update(double) override { const sfs::facility::Physics3D p "
        "= physics(); }\n};\n"
        "class Squad : public sfs::Service\n{\n"
        "  std::optional<sfs::facility::Navigation> m_navigation;\n"
        "  void create() override {}\n};\n"
        "class Door : public sfs::GameObject\n{\n"
        "  sfs::facility::Meshes m_meshes;\n"
        "  void use(sfs::facility::Meshes meshes);\n};\n"
        "class Level : public sfs::StandardScene\n{\n"
        "  sfs::facility::Graphics m_graphics;\n};\n"
        "struct [[sfs::component]] Crane\n{\n"
        "  sfs::facility::Prefabs prefabs;\n};\n"
        "struct World\n{\n  sfs::facility::Physics3D physics;\n};\n"
        "class Hand : public sfs::System\n{\n"
        "  static sfs::facility::Cameras s_cameras;\n"
        "  myfacility::Thing m_thing;\n};\n");
    // (s_cameras is the fifth: a static one outlives every scene.)
    CHECK(lspTest::count(*doc, RuleId::KeepsFacility) == 6u);
    const auto* first = lspTest::first(*doc, RuleId::KeepsFacility);
    CHECK(first && first->range.startRow == 2u &&
          first->message ==
              "A facility is valid for the step that got it, so Mover should "
              "not keep one. Get it where you use it, and hand workers its "
              "snapshots.");
    // Spelled without sfs:: where SFS's names are visible.
    const auto visible = lspTest::analysed(
        "using namespace sfs;\nclass Mover : public System { "
        "facility::DebugDraw m_draw; };\n"
        "namespace other { struct facility { struct X {}; }; "
        "class Bin : public sfs::System { other::facility::X m_x; }; }\n"
        "namespace facility { struct Armory {}; }\n"
        "class Fort : public System { facility::Armory m_armory; };\n");
    CHECK(lspTest::count(*visible, RuleId::KeepsFacility) == 1u);
    // A UI layer is a game object.
    const auto layer = lspTest::analysed(
        "class Hud : public sfs::ui::Layer { sfs::facility::Graphics m_g; };\n"
        "class Bar : public Hud { sfs::facility::Cameras m_c; };\n");
    CHECK(lspTest::count(*layer, RuleId::KeepsFacility) == 2u);
    // Names brought in by using-declarations, using-directives and aliases.
    const auto brought = lspTest::analysed(
        "using sfs::facility::Navigation;\n"
        "using Draw = sfs::facility::DebugDraw;\n"
        "typedef sfs::facility::Meshes MeshAccess;\n"
        "class A : public sfs::System { Navigation m_n; Draw m_d; "
        "MeshAccess m_m; };\n"
        "namespace ns { using namespace sfs::facility; "
        "class B : public sfs::Service { std::optional<Physics3D> m_p; }; }\n");
    CHECK(lspTest::count(*brought, RuleId::KeepsFacility) == 4u);
  }

  TEST("per-entity-map should flag maps keyed by entity in systems")
  {
    const auto doc =
        lspTest::analysed("class Mover : public sfs::System\n{\n  "
                          "std::unordered_map<sfs::Entity, int> m_a;\n"
                          "  std::set<sfs::Entity::EntityId> m_b;\n  static "
                          "std::map<sfs::Entity, int> s_c;\n"
                          "  std::map<int, sfs::Entity> m_d;\n  "
                          "std::vector<sfs::Entity> m_e;\n};\n"
                          "struct Plain { std::map<sfs::Entity, int> m; };\n");
    CHECK(lspTest::count(*doc, RuleId::PerEntityMap) == 2u);
  }

  TEST("event-handle-outside-create should flag a system's consumer or "
       "requester made outside create() or not kept")
  {
    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  sfs::EventRequester<PathRequest> m_paths;\n"
        "  std::vector<sfs::EventConsumer<Hit>> m_hits;\n"
        "  sfs::EventConsumer<Moved> kept;\n"
        "  Mover() { m_moved = consumer<Moved>(); }\n"
        "  void create() override\n  {\n"
        "    m_moved = consumer<Moved>();\n"
        "    m_paths = requester<PathRequest>()\n"
        "                  .onResponse(found)\n"
        "                  .ignoreFailure();\n"
        "    this->kept = consumer<Moved>();\n"
        "    kept = this->consumer<Moved>();\n"
        "    m_hits.push_back(consumer<Hit>());\n"
        "    auto local = consumer<Moved>();\n"
        "    consumer<Moved>().read();\n"
        "    observe<A>([this](sfs::Entity e) { m_moved = consumer<Moved>(); "
        "});\n"
        "    m_pool.consumer<Moved>();\n"
        "    // sfs-ignore-next-line(event-handle-outside-create): a test\n"
        "    auto ignored = consumer<Moved>();\n  }\n"
        "  void update(double) override { m_moved = consumer<Moved>(); }\n"
        "};\n");
    CHECK(lspTest::count(*doc, RuleId::EventHandleOutsideCreate) == 5u);
    const auto* first = lspTest::first(*doc, RuleId::EventHandleOutsideCreate);
    CHECK(first && first->range.startRow == 6u &&
          first->message ==
              "This consumer<Moved>() is made in the constructor, outside "
              "create(), so it's refused and receives nothing. Make it in "
              "create() and keep it as a member.");
    bool local = false;
    bool observed = false;
    bool update = false;

    for (const auto& d : doc->diagnostics)
    {
      local = local ||
              (d.range.startRow == 16u &&
               d.message == "This consumer<Moved>() isn't kept as a member, "
                            "so it's dropped when create() returns and "
                            "receives nothing. Assign it to a data member of "
                            "the system.");
      observed = observed ||
                 d.message.starts_with("This consumer<Moved>() is made in an "
                                       "observe() callback, outside create()");
      update = update || (d.range.startRow == 23u &&
                          d.message.starts_with("This consumer<Moved>() is "
                                                "made in update()"));
    }

    CHECK(local);
    CHECK(observed);
    CHECK(update);
    // A local of the same name hides the member; out of line, the class's
    // members are found in the file, or taken as members when it isn't.
    const auto lines = lspTest::analysed(
        "class Mover : public sfs::System { sfs::EventConsumer<Moved> kept; "
        "void create() override; void lateUpdate() override; };\n"
        "void Mover::create()\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  m_moved = consumer<Moved>();\n"
        "  kept = consumer<Moved>();\n"
        "  other = consumer<Moved>();\n}\n"
        "void Mover::lateUpdate() { kept = consumer<Moved>(); }\n");
    CHECK(lspTest::count(*lines, RuleId::EventHandleOutsideCreate) == 3u);
    Project project;
    const auto split = lspTest::analysed(
        "void HealthSystem::create() { handle = consumer<Moved>(); }\n"
        "void HealthSystem::update(double) { handle = consumer<Moved>(); }\n",
        project.root / "scripts/systems/HealthSystem.cpp",
        &project.index);
    CHECK(lspTest::count(*split, RuleId::EventHandleOutsideCreate) == 1u);
  }

  TEST("event-handle-outside-create should flag an object's consumer made "
       "outside onCreate or not kept, and leave other code alone")
  {
    const auto doc = lspTest::analysed(
        "class Spinner : public sfs::GameObject\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  sfs::EventRequester<PathRequest> m_paths;\n"
        "  void onCreate(sfs::Scene& scene) override\n  {\n"
        "    m_moved = scene.events().consumer<Moved>();\n"
        "    m_paths = scene.events().requester<PathRequest>().onResponse(f);\n"
        "    auto once = scene.events().consumer<Moved>();\n  }\n"
        "  void onUpdate(double) override\n  {\n"
        "    m_moved = scene().events().consumer<Moved>();\n"
        "    // sfs-ignore-next-line(event-handle-outside-create)\n"
        "    m_moved = scene().events().consumer<Moved>();\n"
        "    m_moved = consumer<Moved>();\n  }\n};\n"
        "class Panel { void update() { auto r = "
        "scene().events().consumer<Moved>(); } };\n"
        "void helper(sfs::Events& events) { auto c = "
        "events.consumer<Moved>(); }\n");
    CHECK(lspTest::count(*doc, RuleId::EventHandleOutsideCreate) == 2u);
    const auto* first = lspTest::first(*doc, RuleId::EventHandleOutsideCreate);
    CHECK(first && first->range.startRow == 8u &&
          first->message ==
              "This consumer<Moved>() isn't kept as a member, so it's dropped "
              "when onCreate() returns and receives nothing. Assign it to a "
              "data member of the object.");
    bool update = false;

    for (const auto& d : doc->diagnostics)
      update = update ||
               (d.range.startRow == 12u &&
                d.message == "This consumer<Moved>() is made in onUpdate(), "
                             "outside onCreate(), so it has no owner. Make it "
                             "in onCreate() and keep it as a member.");

    CHECK(update);
  }

  TEST("the event rules should take calls still being typed")
  {
    // An editor pairs the parentheses before the type is written.
    Project project;
    const auto doc =
        lspTest::analysed("class Mover : public sfs::System\n{\n"
                          "  void update(double) override\n  {\n"
                          "    auto a = consumer();\n"
                          "    auto b = requester<>();\n"
                          "    auto c = scene().events().consumer<A, B>();\n"
                          "    responder.respond();\n"
                          "    responder.respond(PathFoundResponse);\n"
                          "    responder.progress(, x);\n  }\n};\n",
                          project.root / "scripts/t/typing.cpp",
                          &project.index);
    CHECK(lspTest::count(*doc, RuleId::EventHandleOutsideCreate) == 0u);
    CHECK(lspTest::count(*doc, RuleId::ResponseSentTwice) == 0u);
  }

  TEST("response-sent-twice should flag a response type a second system "
       "sends")
  {
    Project project;
    CHECK(project.index.responseKind("PathFoundResponse") ==
          ResponseKind::Declared);
    CHECK(project.index.responseKind("PathFailedResponse") ==
          ResponseKind::Listed);
    CHECK(project.index.responseKind("PathRequest") == ResponseKind::None);
    const auto doc = lspTest::analysed(
        "class Pathfinder : public sfs::System\n{\n"
        "  void update(double) override\n  {\n"
        "    for (auto [e, request, responder] : m_paths.read())\n    {\n"
        "      responder.respond(PathFoundResponse{1});\n"
        "      responder.progress(PathFoundResponse{});\n"
        "      responder.respond(PathFailedResponse{});\n"
        "      send(DamageTakenEvent{});\n"
        "      responder.respond(OwnResponse{});\n"
        "      PathFoundResponse done{};\n"
        "      responder.respond(done);\n"
        "      responder.progress(std::move(done));\n"
        "      auto unknown = make();\n"
        "      responder.respond(unknown);\n"
        "      // sfs-ignore-next-line(response-sent-twice): moving\n"
        "      responder.respond(PathFoundResponse{2});\n    }\n  }\n};\n"
        "struct [[sfs::event_response]] OwnResponse {};\n"
        "void helper(sfs::Responder<PathRequest> responder) { "
        "responder.respond(PathFoundResponse{}); }\n"
        "struct PlanJob { void run() { "
        "responder.respond(PathFoundResponse{}); } };\n",
        project.root / "scripts/systems/Pathfinder.cpp",
        &project.index);
    // The free helper and the job send for Pathfinder, the file's one system.
    CHECK(lspTest::count(*doc, RuleId::ResponseSentTwice) == 6u);
    const auto* first = lspTest::first(*doc, RuleId::ResponseSentTwice);
    CHECK(first && first->range.startRow == 6u &&
          first->message ==
              "The response type PathFoundResponse is sent by one system or "
              "service, the one that consumes its request, and CombatSystem "
              "already sends it. Give this one's responses a type of their "
              "own.");
    // The sender itself isn't its own second sender.
    const auto own =
        lspTest::analysed("void CombatSystem::update(double) { "
                          "responder.respond(PathFoundResponse{}); }\n",
                          project.root / "scripts/systems/CombatSystem.cpp",
                          &project.index);
    CHECK(lspTest::count(*own, RuleId::ResponseSentTwice) == 0u);
    // Two systems of one file, with the file's own response type, and a
    // type not marked as one.
    const std::string both =
        "struct [[sfs::event_response]] Done {};\n"
        "struct Plain {};\n"
        "class A : public sfs::System { void update(double) override { "
        "r.respond(Done{}); r.respond(Plain{}); } };\n"
        "class B : public sfs::System { void update(double) override { "
        "r.respond(Done{}); r.respond(Plain{}); } };\n";
    CHECK(lspTest::count(
              *lspTest::analysed(both,
                                 project.root / "scripts/systems/Both.cpp",
                                 &project.index),
              RuleId::ResponseSentTwice) == 2u);
    // A responder's fail() and a request consumer's sends by entity count
    // too.
    CHECK(
        lspTest::count(*lspTest::analysed(
                           "struct [[sfs::event_response]] Lost {};\n"
                           "class A : public sfs::System { void update(double) "
                           "override { r.fail(Lost{}); } };\n"
                           "class B : public sfs::System { void update(double) "
                           "override { m_asks.fail(entity, Lost{}); "
                           "m_asks.respond(entity, Lost{}); } };\n",
                           project.root / "scripts/systems/Roles.cpp",
                           &project.index),
                       RuleId::ResponseSentTwice) == 3u);
    // A send naming its type, by entity or through a responder.
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "struct [[sfs::event_response]] Lone {};\n"
                  "class A : public sfs::System { void update(double) "
                  "override { r.respond<Lone>({}); } };\n"
                  "class B : public sfs::System { void update(double) "
                  "override { m_asks.respond<Lone>(entity, {}); } };\n",
                  project.root / "scripts/systems/Named.cpp",
                  &project.index),
              RuleId::ResponseSentTwice) == 2u);
    // Two types of one name in different namespaces aren't one.
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "class A : public sfs::System { void update(double) "
                  "override { r.respond(a::Done{}); } };\n"
                  "class B : public sfs::System { void update(double) "
                  "override { r.respond(b::Done{}); } };\n"
                  "namespace a { struct [[sfs::event_response]] Done {}; }\n"
                  "namespace b { struct [[sfs::event_response]] Done {}; }\n",
                  project.root / "scripts/systems/Apart.cpp",
                  &project.index),
              RuleId::ResponseSentTwice) == 0u);
    // Without an index only the file's own systems are compared.
    CHECK(lspTest::count(*lspTest::analysed(both), RuleId::ResponseSentTwice) ==
          2u);
    CHECK(lspTest::count(
              *lspTest::analysed(doc->text), RuleId::ResponseSentTwice) == 0u);
  }

  TEST("event-handle-outside-create should take set-up helpers, and flag "
       "events() in a system and handles made in handlers")
  {
    // A helper create() or onCreate() calls runs during set-up.
    const auto helpers = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  void create() override { setUp(); }\n"
        "  void setUp() { m_moved = consumer<Moved>(); }\n};\n"
        "class Spinner : public sfs::GameObject\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  void onCreate(sfs::Scene& scene) override { subscribe(scene); }\n"
        "  void subscribe(sfs::Scene& scene) { m_moved = "
        "scene.events().consumer<Moved>(); }\n};\n");
    CHECK(lspTest::count(*helpers, RuleId::EventHandleOutsideCreate) == 0u);
    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  sfs::EventRequester<PathRequest> m_paths;\n"
        "  void create() override\n  {\n"
        "    m_moved = registry->events().consumer<Moved>();\n"
        "    events().on<Moved>(this,\n"
        "        [this](const Moved& m)\n"
        "        { m_paths = requester<PathRequest>().onResponse(f); });\n"
        "    m_paths = requester<PathRequest>().onResponse(\n"
        "        [this](const sfs::Entity& e, const Found& f)\n"
        "        { auto more = consumer<Hit>(); });\n"
        "    auto later = [this] { m_moved = consumer<Moved>(); };\n"
        "  }\n"
        "  ~Mover() { m_moved = consumer<Moved>(); }\n};\n"
        "class Spinner : public sfs::GameObject\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  void onDestroy() override { m_moved = "
        "scene().events().consumer<Moved>(); }\n"
        "  void onTriggerEnter(const sfs::Collision3D& c) override { m_moved "
        "= scene().events().consumer<Moved>(); }\n};\n");
    CHECK(lspTest::count(*doc, RuleId::EventHandleOutsideCreate) == 6u);
    const auto* first = lspTest::first(*doc, RuleId::EventHandleOutsideCreate);
    CHECK(first && first->range.startRow == 6u &&
          first->message ==
              "This consumer<Moved>() is made through events(), which gives a "
              "system's handle no owner. A system makes its handles with its "
              "own consumer<Moved>() in create().");
    std::size_t handlers = 0;
    bool destructor = false;
    bool trigger = false;

    for (const auto& d : doc->diagnostics)
    {
      handlers +=
          d.message.find("is made in an event handler, outside "
                         "create(), so it's refused") != std::string::npos;
      destructor = destructor || d.message.find("made in the destructor") !=
                                     std::string::npos;
      trigger = trigger || d.message.find("made in onTriggerEnter(), outside "
                                          "onCreate(), so it has no owner") !=
                               std::string::npos;
    }

    CHECK(handlers == 2u);
    CHECK(destructor);
    CHECK(trigger);
  }

  TEST("event-handle-outside-create should flag a handler registered outside "
       "create() or onCreate, and nothing for keeping one")
  {
    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  void create() override\n  {\n"
        "    events().on<Moved>(this, &Mover::onMoved);\n"
        "    registry->events().onRange<Moved>(this, &Mover::onAll);\n"
        "    events().onLatest<Hit>(this, [this](const sfs::Entity& e, "
        "const Hit& h)\n"
        "        { events().onLatestRange<Hit>(this, &Mover::onHits); });\n"
        "  }\n"
        "  void update(double) override { events().on<Moved>(this, f); }\n"
        "  void onMoved(const Moved& m);\n"
        "};\n"
        "class Spinner : public sfs::GameObject\n{\n"
        "  void onCreate(sfs::Scene& scene) override\n  {\n"
        "    scene.events().on<Moved>(this, &Spinner::onMoved);\n  }\n"
        "  void onUpdate(double) override\n  {\n"
        "    sfs::Events& queue = scene().events();\n"
        "    queue.onRange<Moved>(this, &Spinner::onAll);\n"
        "    signals.on<Moved>(f);\n  }\n};\n"
        "class Panel { void update() { scene().events().on<Moved>(this, f); "
        "} };\n");
    CHECK(lspTest::count(*doc, RuleId::EventHandleOutsideCreate) == 3u);
    bool handler = false;
    bool update = false;
    bool object = false;

    for (const auto& d : doc->diagnostics)
    {
      handler =
          handler || (d.range.startRow == 7u &&
                      d.message == "This onLatestRange<Hit>() handler is "
                                   "registered in an event handler, outside "
                                   "create(), so it's refused and never runs. "
                                   "Register it in create().");
      update = update || (d.range.startRow == 9u &&
                          d.message.starts_with("This on<Moved>() handler is "
                                                "registered in update()"));
      object =
          object || (d.range.startRow == 21u &&
                     d.message.starts_with("This onRange<Moved>() handler is "
                                           "registered in onUpdate(), outside "
                                           "onCreate()"));
    }

    CHECK(handler);
    CHECK(update);
    CHECK(object);
  }

  TEST("event-handle-outside-create should see a handle made in any role's "
       "handler")
  {
    const auto doc = lspTest::analysed(
        "class Seeker : public sfs::System\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  sfs::EventRequester<PathRequest> m_paths;\n"
        "  void create() override\n  {\n"
        "    m_paths = requester<PathRequest>()\n"
        "        .onResponse(found)\n"
        "        .onProgress([this](const sfs::Entity& e, const Leg& l)\n"
        "                    { m_moved = consumer<Moved>(); })\n"
        "        .onFailure([this](const sfs::Entity& e, const Lost& l)\n"
        "                   { m_moved = consumer<Moved>(); });\n"
        "    m_paths = requester<PathRequest>()\n"
        "        .onResponses(found)\n"
        "        .onProgresses([this](auto legs)\n"
        "                      { m_moved = consumer<Moved>(); })\n"
        "        .onFailures([this](auto lost)\n"
        "                    { m_moved = consumer<Moved>(); });\n"
        "  }\n};\n");
    std::size_t handlers = 0;

    for (const auto& d : doc->diagnostics)
      handlers +=
          d.rule == RuleId::EventHandleOutsideCreate &&
          d.message.find("is made in an event handler, outside "
                         "create(), so it's refused") != std::string::npos;

    CHECK(handlers == 4u);
  }

  TEST("event-handle-outside-create should take each way of keeping a handle, "
       "and see each way of making one")
  {
    const auto kept = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  sfs::EventConsumer<Moved> m_other;\n"
        "  std::map<int, sfs::EventConsumer<Moved>> m_byId;\n"
        "  std::optional<sfs::EventConsumer<Moved>> m_maybe;\n"
        "  void create() override\n  {\n"
        "    m_moved = flag ? consumer<Moved>() : consumer<Moved>();\n"
        "    m_moved = sfs::EventConsumer<Moved>(consumer<Moved>());\n"
        "    m_moved = {consumer<Moved>()};\n"
        "    m_byId.insert({1, consumer<Moved>()});\n"
        "    m_byId.try_emplace(2, consumer<Moved>());\n"
        "    m_byId[3] = consumer<Moved>();\n"
        "    m_maybe.emplace(consumer<Moved>());\n"
        "    sfs::EventConsumer<Moved>& slot = m_other;\n"
        "    slot = consumer<Moved>();\n"
        "    auto local = consumer<Moved>();\n"
        "    m_moved = std::move(local);\n"
        "    events().on<Hit>(this, [this](const Hit& m_other) "
        "{});\n"
        "    m_other = consumer<Moved>();\n"
        "    m_moved = sfs::EventVerbs::consumer<Moved>();\n"
        "    m_moved = this->template consumer<Moved>();\n"
        "    keep(consumer<Moved>());\n  }\n"
        "  sfs::EventConsumer<Moved> make() { return consumer<Moved>(); }\n"
        "};\n");
    CHECK(lspTest::count(*kept, RuleId::EventHandleOutsideCreate) == 0u);
    const auto missed = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  void update(double) override\n  {\n"
        "    m_moved = sfs::EventVerbs::consumer<Moved>();\n"
        "    m_moved = this->template consumer<Moved>();\n  }\n"
        "  void create() override\n  {\n"
        "    sfs::EventConsumer<Moved>& slot = local;\n"
        "    slot = consumer<Moved>();\n"
        "    if (auto m_moved = consumer<Moved>()) {}\n  }\n};\n"
        "class Faster : public Mover\n{\n"
        "  void update(double) override { m_moved = consumer<Moved>(); }\n"
        "};\n"
        "class Spinner : public sfs::GameObject\n{\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  void onUpdate(double) override\n  {\n"
        "    sfs::Events& queue = scene().events();\n"
        "    m_moved = queue.consumer<Moved>();\n  }\n};\n"
        "class Twirler : public Spinner\n{\n"
        "  void onUpdate(double) override { m_moved = "
        "scene().events().consumer<Moved>(); }\n};\n");
    CHECK(lspTest::count(*missed, RuleId::EventHandleOutsideCreate) == 7u);
    // A class deriving from a system or object the project index knows.
    Project project;
    const auto derived = lspTest::analysed(
        "class Hurt : public HealthSystem { void update(double) override { "
        "m_x = consumer<Moved>(); } };\n",
        project.root / "scripts/systems/Hurt.cpp",
        &project.index);
    CHECK(lspTest::count(*derived, RuleId::EventHandleOutsideCreate) == 1u);
  }

  TEST("response-sent-twice should match types by qualified name, and count a "
       "job's or helper's responses for the system of its file")
  {
    Project project;
    // Found in nav and Found in ai are two types; a spelling is looked up
    // from the namespaces it's written in.
    const std::string events =
        "namespace nav { struct [[sfs::event_response]] Found {}; }\n"
        "namespace ai { struct [[sfs::event_response]] Found {}; }\n";
    CHECK(lspTest::count(
              *lspTest::analysed(
                  events +
                      "namespace nav { class NavSystem : public sfs::System { "
                      "void update(double) override { r.respond(Found{}); } "
                      "}; }\n"
                      "namespace ai { class AiSystem : public sfs::System { "
                      "void update(double) override { r.respond(Found{}); } "
                      "}; }\n",
                  project.root / "scripts/systems/Apart.cpp",
                  &project.index),
              RuleId::ResponseSentTwice) == 0u);
    CHECK(lspTest::count(
              *lspTest::analysed(
                  events +
                      "namespace nav { class NavSystem : public sfs::System { "
                      "void update(double) override { r.respond(Found{}); } "
                      "}; }\n"
                      "class Planner : public sfs::System { void "
                      "update(double) override { r.respond(nav::Found{}); } "
                      "};\n",
                  project.root / "scripts/systems/Same.cpp",
                  &project.index),
              RuleId::ResponseSentTwice) == 2u);
    // A job, a free helper and a data member, in a file of one system.
    const std::string jobs =
        "struct [[sfs::event_response]] Done {};\n"
        "struct PlanJob { sfs::Responder<Ask> r; void run() { "
        "r.respond(Done{}); } };\n"
        "void finish(sfs::Responder<Ask>& r) { r.respond(Done{}); }\n"
        "class Worker : public sfs::System\n{\n"
        "  Done m_done;\n"
        "  void update(double) override { m_held.respond(m_done); }\n};\n";
    const auto one = lspTest::analysed(
        jobs + "class Other : public sfs::Thing { void run() { "
               "r.respond(Done{}); } };\n",
        project.root / "scripts/systems/Worker.cpp",
        &project.index);
    CHECK(lspTest::count(*one, RuleId::ResponseSentTwice) == 0u);
    const auto two = lspTest::analysed(
        jobs + "class Helper : public sfs::System { void update(double) "
               "override { r.respond(Done{}); } };\n",
        project.root / "scripts/systems/Workers.cpp",
        &project.index);
    // With two systems in the file, the job's and helper's responses are
    // nobody's: Worker's member and Helper's own are reported.
    CHECK(lspTest::count(*two, RuleId::ResponseSentTwice) == 2u);
  }

  TEST("a cycle of base classes should neither crash nor hang the lints")
  {
    // Code being typed may have one: Ping and Pong derive from each other.
    const auto cycle = lspTest::analysed(
        "class Ping : public Pong { void onUpdate(double) override; };\n"
        "class Pong : public Ping {};\n"
        "void Ping::onUpdate(double) { m_x = "
        "scene().events().consumer<Moved>(); }\n");
    CHECK(lspTest::count(*cycle, RuleId::EventHandleOutsideCreate) == 0u);
    Project project;
    lspTest::writeFile(project.root / "scripts/systems/Ping.h",
                       "#pragma once\nclass Ping : public Pong {};\n");
    lspTest::writeFile(project.root / "scripts/systems/Pong.h",
                       "#pragma once\nclass Pong : public Ping {};\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    CHECK(!project.index.isSystem("Ping"));
    CHECK(!project.index.isGameObject("Pong"));
    // Branching cycles: four classes each deriving from the other three,
    // and a base written three times.
    std::string dense;

    for (int i = 0; i < 4; ++i)
    {
      dense += "class D" + std::to_string(i) + " :";

      for (int j = 0, n = 0; j < 4; ++j)
        if (j != i)
          dense +=
              std::string(n++ ? "," : "") + " public D" + std::to_string(j);

      dense += " { void onUpdate(double) override; };\n";
    }

    dense += "void D0::onUpdate(double) { m_x = "
             "scene().events().consumer<Moved>(); }\n";
    CHECK(lspTest::count(*lspTest::analysed(dense),
                         RuleId::EventHandleOutsideCreate) == 0u);
    CHECK(lspTest::count(*lspTest::analysed(
                             "class P : public Q, public Q, public Q { void "
                             "onUpdate(double) override; };\n"
                             "class Q : public P, public P, public P {};\n"
                             "void P::onUpdate(double) { m_x = "
                             "scene().events().consumer<Moved>(); }\n"),
                         RuleId::EventHandleOutsideCreate) == 0u);
  }

  TEST("response-sent-twice should resolve out-of-line qualifiers, using "
       "names and aliases, declared types first")
  {
    Project project;
    lspTest::writeFile(
        project.root / "scripts/events/Found.h",
        "#pragma once\n"
        "struct [[sfs::event_response]] Found {};\n"
        "namespace nav { struct [[sfs::event_response]] Found {}; }\n"
        "namespace ai { struct [[sfs::event_response]] Found {}; }\n"
        "namespace game { struct [[sfs::event_request(Found)]] Ask {}; }\n"
        "struct [[sfs::event_request(sfs::EngineResponse)]] Use {};\n");
    lspTest::writeFile(project.root / "scripts/systems/NavSystem.h",
                       "#pragma once\nnamespace nav { class NavSystem : "
                       "public sfs::System { void update(double) override; "
                       "}; }\n");
    lspTest::writeFile(project.root / "scripts/systems/NavSystem.cpp",
                       "void nav::NavSystem::update(double) { "
                       "r.respond(Found{}); }\n");
    lspTest::writeFile(project.root / "scripts/systems/TopSystem.h",
                       "#pragma once\nclass TopSystem : public sfs::System { "
                       "void update(double) override { r.respond(Found{}); } "
                       "};\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    // ai::AiSystem's Found is ai::Found, not NavSystem's nav::Found.
    CHECK(lspTest::count(
              *lspTest::analysed("void ai::AiSystem::update(double) { "
                                 "r.respond(Found{}); }\n"
                                 "namespace ai { class AiSystem : public "
                                 "sfs::System {}; }\n",
                                 project.root / "scripts/systems/AiSystem.cpp",
                                 &project.index),
              RuleId::ResponseSentTwice) == 0u);
    // A using-declaration and an alias name nav::Found; a using-directive
    // adds its namespace to the lookup.
    const auto named = [&](std::string_view head)
    {
      const auto doc = lspTest::analysed(
          std::string(head) +
              "class Sender : public sfs::System { void update(double) "
              "override { r.respond(Name{}); } };\n",
          project.root / "scripts/systems/Sender.cpp",
          &project.index);
      const auto* found = lspTest::first(*doc, RuleId::ResponseSentTwice);
      return found ? found->message : std::string();
    };
    CHECK(named("using nav::Found;\nusing Name = Found;\n")
              .starts_with("The response type nav::Found is sent by one "
                           "system or service, the one that consumes its "
                           "request, and NavSystem already sends it."));
    CHECK(named("using Name = nav::Found;\n").find("NavSystem") !=
          std::string::npos);
    CHECK(named("using Name = ::Found;\n").find("TopSystem") !=
          std::string::npos);
    CHECK(named("namespace nav { using Name = Found; }\n").empty());
    CHECK(named("using namespace nav;\nusing Name = ai::Found;\n").empty());
    // A name a request lists but nothing declares (game::Found) loses to
    // a declared one (::Found): game's Found is TopSystem's.
    CHECK(lspTest::count(
              *lspTest::analysed("namespace game { class Lister : public "
                                 "sfs::System { void update(double) override { "
                                 "r.respond(Found{}); } }; }\n",
                                 project.root / "scripts/systems/Lister.cpp",
                                 &project.index),
              RuleId::ResponseSentTwice) == 1u);
    // A listed type nothing declares (an engine type) is still one.
    CHECK(lspTest::count(
              *lspTest::analysed("class One : public sfs::System { void "
                                 "update(double) override { "
                                 "r.respond(sfs::EngineResponse{}); } };\n"
                                 "class Two : public sfs::System { void "
                                 "update(double) override { "
                                 "r.respond(sfs::EngineResponse{}); } };\n",
                                 project.root / "scripts/systems/Engine.cpp",
                                 &project.index),
              RuleId::ResponseSentTwice) == 2u);
  }

  TEST("response-sent-twice should read nested namespaces, namespace "
       "aliases, and using-declarations only in their own block")
  {
    Project project;
    lspTest::writeFile(
        project.root / "scripts/events/Nested.h",
        "#pragma once\n"
        "struct [[sfs::event_response]] Found {};\n"
        "namespace a { struct [[sfs::event_response]] Found {}; }\n"
        "namespace a::b { struct [[sfs::event_response]] OnlyB {}; }\n"
        "namespace game { struct [[sfs::event_response]] Upper {}; }\n");
    lspTest::writeFile(project.root / "scripts/systems/UpperSystem.h",
                       "#pragma once\nclass UpperSystem : public sfs::System "
                       "{ void update(double) override { "
                       "r.respond(game::Upper{}); } };\n");
    lspTest::writeFile(project.root / "scripts/systems/OnlySystem.h",
                       "#pragma once\nclass OnlySystem : public sfs::System "
                       "{ void update(double) override { "
                       "r.respond(a::b::OnlyB{}); } };\n");
    lspTest::writeFile(project.root / "scripts/systems/TopSystem.h",
                       "#pragma once\nclass TopSystem : public sfs::System "
                       "{ void update(double) override { "
                       "r.respond(Found{}); } };\n");
    lspTest::writeFile(project.root / "scripts/systems/ASystem.h",
                       "#pragma once\nclass ASystem : public sfs::System "
                       "{ void update(double) override { "
                       "r.respond(a::Found{}); } };\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    const auto other = [&](std::string text)
    {
      const auto doc =
          lspTest::analysed(std::move(text),
                            project.root / "scripts/systems/Sender.cpp",
                            &project.index);
      const auto* found = lspTest::first(*doc, RuleId::ResponseSentTwice);

      if (!found)
        return std::string();

      const std::size_t by = found->message.find(", and ");
      const std::size_t end = found->message.find(" already");
      return found->message.substr(by + 6, end - by - 6);
    };
    // Inside `namespace game::nav`, Upper is game::Upper.
    CHECK(other("namespace game::nav { class S : public sfs::System { void "
                "update(double) override { r.respond(Upper{}); } }; }\n") ==
          "UpperSystem");
    // `namespace ab = a::b;` names a::b.
    CHECK(other("namespace ab = a::b;\nclass S : public sfs::System { void "
                "update(double) override { r.respond(ab::OnlyB{}); } };\n") ==
          "OnlySystem");
    // A using-declaration in one function isn't seen in another: Found
    // there is ::Found, TopSystem's, not a::Found.
    CHECK(other("class S : public sfs::System\n{\n"
                "  void helper() { using a::Found; }\n"
                "  void update(double) override { r.respond(Found{}); }\n"
                "};\n") == "TopSystem");
    CHECK(other("class S : public sfs::System\n{\n"
                "  void update(double) override { using a::Found; "
                "r.respond(Found{}); }\n};\n") == "ASystem");
    // A using-declaration in another namespace, reached through it.
    CHECK(other("namespace z { using a::Found; }\n"
                "class S : public sfs::System { void update(double) "
                "override { r.respond(z::Found{}); } };\n") == "ASystem");
  }

  TEST("response-sent-twice should report every repeat across a large "
       "project")
  {
    // 400 systems of 1,600 sends.
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "sfsLspManySenders";
    std::filesystem::remove_all(root);
    lspTest::writeFile(root / "project.sfsproj", "{}");
    std::string events = "#pragma once\n";

    for (int i = 0; i <= 400; ++i)
      events += "struct [[sfs::event_response]] R" + std::to_string(i) +
                "Response {};\n";

    lspTest::writeFile(root / "scripts/events/Responses.h", events);

    for (int i = 0; i < 400; ++i)
    {
      const std::string n = std::to_string(i);
      const std::string next = std::to_string(i + 1);
      lspTest::writeFile(root / ("scripts/systems/S" + n + "System.h"),
                         "#pragma once\nclass S" + n +
                             "System : public sfs::System { void "
                             "update(double) override; };\n");
      lspTest::writeFile(root / ("scripts/systems/S" + n + "System.cpp"),
                         "struct Job" + n + " { void run() { r.respond(R" + n +
                             "Response{}); } };\nvoid S" + n +
                             "System::update(double) { r.respond(R" + n +
                             "Response{}); r.progress(R" + n +
                             "Response{}); r.respond(R" + next +
                             "Response{}); }\n");
    }

    const std::filesystem::path output = root / "out.txt";
    // Warnings only: it exits with 0.
    CHECK(testing::runCommand(("\"" SFS_LSP_PATH "\" --check --root \"" +
                               root.string() + "\" \"" +
                               (root / "scripts").string() + "\" > \"" +
                               output.string() + "\"")) == 0);
    std::stringstream printed;

    // Closed before the folder is removed: Windows can't delete an open file.
    {
      std::ifstream in(output);
      printed << in.rdbuf();
    }

    std::size_t reported = 0;

    for (std::size_t at = printed.str().find("[response-sent-twice]");
         at != std::string::npos;
         at = printed.str().find("[response-sent-twice]", at + 1))
      ++reported;

    // Each S<n> sends R<n+1>, which S<n+1> sends too (S0's R0 and the last
    // R400 have one sender each).
    CHECK(reported == 1596u);
    std::filesystem::remove_all(root);
  }

  TEST("the project index should follow script sources")
  {
    Project project;
    lspTest::writeFile(project.root / "scripts/systems/RouteSystem.h",
                       "#pragma once\nclass RouteSystem : public sfs::System "
                       "{ void update(double) override; };\n");
    lspTest::writeFile(project.root / "scripts/systems/RouteSystem.cpp",
                       "void RouteSystem::update(double) { "
                       "r.respond(PathFoundResponse{}); }\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    const auto sendsFrom = [&](std::string_view system)
    {
      std::size_t n = 0;

      for (const auto& send : project.index.sendersOf("PathFoundResponse"))
        n += send.system == system;

      return n;
    };
    CHECK(sendsFrom("RouteSystem") == 1u);
    CHECK(project.index.isSystem("RouteSystem"));
    const auto edited =
        lspTest::document("void RouteSystem::update(double) {}\n",
                          project.root / "scripts/systems/RouteSystem.cpp");
    project.index.updateSource(edited->path, edited->tree.get(), edited->text);
    CHECK(sendsFrom("RouteSystem") == 0u);
    std::filesystem::remove(project.root / "scripts/systems/RouteSystem.cpp");
    project.index.rescan();
    CHECK(sendsFrom("RouteSystem") == 0u);
  }

  TEST("event-declaration errors should show in a header as it's typed")
  {
    const auto twice = lspTest::analysed(
        "struct [[sfs::event_news, sfs::event_response]] Twice {};\n",
        "/t/Twice.h");
    CHECK(lspTest::count(*twice, RuleId::EventDeclaration) == 1u);
    // The header's own types are resolved: a request listing a plain struct.
    const auto plain = lspTest::analysed(
        "struct Plain {};\n"
        "// sfs-ignore-next-line(event-declaration)\n"
        "struct [[sfs::event_request(Plain, failure = Elsewhere)]] "
        "AskRequest {};\n",
        "/t/AskRequest.h");
    CHECK(lspTest::count(*plain, RuleId::EventDeclaration) == 1u);
  }

  TEST("reader-on-component should flag event consumers, requesters, "
       "broadcasts and responders held by components")
  {
    const auto doc = lspTest::analysed(
        "using sfs::EventRequester;\n"
        "struct [[sfs::component]] Holder\n{\n"
        "  sfs::EventConsumer<Moved> moved;\n"
        "  std::vector<EventRequester<PathRequest>> asks;\n"
        "  static sfs::EventConsumer<Moved> shared;\n"
        "  int count;\n"
        "  sfs::EventConsumer<Moved> consumer() const;\n"
        "  // sfs-ignore-next-line(reader-on-component)\n"
        "  sfs::EventConsumer<Moved> ignored;\n};\n"
        "struct [[sfs::component]] Own { EventConsumer<Moved> mine; };\n"
        "struct [[sfs::component]] Sent { sfs::EventBroadcast<Moved> out; };\n"
        "struct [[sfs::component]] Asked { sfs::Responder<PathRequest> r; };\n"
        "class Mover : public sfs::System { sfs::EventConsumer<Moved> "
        "m_moved; };\n"
        "struct Plain { sfs::EventConsumer<Moved> moved; };\n"
        "struct [[sfs::component, sfs::event_news]] Both { "
        "sfs::EventConsumer<Moved> moved; };\n");
    CHECK(lspTest::count(*doc, RuleId::ReaderOnComponent) == 4u);
    const auto* first = lspTest::first(*doc, RuleId::ReaderOnComponent);
    CHECK(first && first->range.startRow == 3u &&
          first->message ==
              "The component Holder holds an event consumer, which belongs to "
              "the system or object that reads, not a component. Keep it as a "
              "member of that system or object.");
    bool requester = false;
    bool broadcast = false;
    bool responder = false;

    for (const auto& d : doc->diagnostics)
    {
      requester = requester ||
                  d.message.starts_with("The component Holder holds an event "
                                        "requester");
      broadcast = broadcast ||
                  d.message.starts_with("The component Sent holds an event "
                                        "broadcast");
      responder = responder || d.message.starts_with(
                                   "The component Asked holds a responder");
    }

    CHECK(requester);
    CHECK(broadcast);
    CHECK(responder);
    // Other wrappers and the file's aliases hold one too; a function type's
    // parameter doesn't.
    const auto wrapped = lspTest::analysed(
        "using MovedConsumer = sfs::EventConsumer<Moved>;\n"
        "typedef sfs::EventRequester<PathRequest> Asks;\n"
        "struct [[sfs::component]] Store\n{\n"
        "  std::optional<sfs::Responder<PathRequest>> a;\n"
        "  std::unique_ptr<sfs::EventRequester<PathRequest>> b;\n"
        "  std::array<sfs::EventBroadcast<Moved>, 2> c;\n"
        "  MovedConsumer d;\n"
        "  std::function<void(sfs::Responder<PathRequest>)> e;\n"
        "  std::function<void(MovedConsumer&)> f;\n  Asks g;\n};\n");
    CHECK(lspTest::count(*wrapped, RuleId::ReaderOnComponent) == 5u);
    // A component is one by its marker, in a project or not; an unmarked
    // struct is plain data.
    Project project;
    const auto header = lspTest::analysed(
        "#pragma once\nstruct [[sfs::component]] Health { float points = 0; "
        "sfs::EventBroadcast<Grown> grown; };\n",
        project.root / "scripts/components/Health.h",
        &project.index);
    CHECK(lspTest::count(*header, RuleId::ReaderOnComponent) == 1u);
    CHECK(lspTest::count(
              *lspTest::analysed("#pragma once\nstruct Health { float points "
                                 "= 0; sfs::EventBroadcast<Grown> grown; };\n",
                                 "/t/Health.h"),
              RuleId::ReaderOnComponent) == 0u);
  }

  TEST("own-entity should flag a component given its own entity")
  {
    const auto doc = lspTest::analysed(
        "void f(sfs::Entity entity)\n{\n  Vehicle& vehicle = "
        "entity.getComponent<Vehicle>();\n"
        "  State& state = vehicle;\n  state.entity = entity;\n"
        "  auto* p = &registry->getComponent<Part>(entity);\n  p->owner = "
        "entity;\n"
        "  entity.getComponent<Tag>().self = entity;\n  state.other = "
        "target;\n}\n");
    CHECK(lspTest::count(*doc, RuleId::OwnEntity) == 3u);
    const auto* first = lspTest::first(*doc, RuleId::OwnEntity);
    CHECK(first &&
          first->message.starts_with(
              "A component should not store the entity it's on, and Vehicle "
              "is given it here (state.entity = entity)."));
    // Reassigned in the body: it may be another entity by then.
    CHECK(lspTest::count(
              *lspTest::analysed("void f(sfs::Entity e) { auto& c = "
                                 "e.getComponent<C>(); e = other(); c.link = "
                                 "e; }"),
              RuleId::OwnEntity) == 0u);
    // Declared again by a loop, a lambda or a local: another entity there.
    const auto shadowed = lspTest::analysed(
        "void f(sfs::Entity entity)\n{\n"
        "  auto& cache = entity.getComponent<Holder>();\n"
        "  for (sfs::Entity entity : registry->query<Target>()) cache.target = "
        "entity;\n"
        "  auto set = [&](sfs::Entity entity) { cache.target = entity; };\n}\n"
        "void g(sfs::Entity entity)\n{\n"
        "  auto& cache = entity.getComponent<Holder>();\n"
        "  { sfs::Entity entity; cache.target = entity; }\n}\n");
    CHECK(lspTest::count(*shadowed, RuleId::OwnEntity) == 0u);
    // Declared before the binding (the parameter itself): still counted.
    CHECK(
        lspTest::count(*lspTest::analysed("void f(sfs::Entity e) { auto& c = "
                                          "e.getComponent<C>(); c.self = e; }"),
                       RuleId::OwnEntity) == 1u);
  }

  TEST("query term lists of other libraries should be left alone")
  {
    CHECK(lspTest::analysed("void f() { db.query<int, int>(\"SELECT a, b\"); }")
              ->diagnostics.empty());
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "void f() { registry->query<A, A>(); "
                  "scene().query<B, B>(); m_registry.query<C, C>(); }"),
              RuleId::DuplicateTerm) == 3u);
    // An SFS wrapper makes any receiver's list SFS's.
    CHECK(lspTest::count(*lspTest::analysed("void f() { reg.query<A, "
                                            "sfs::Excluding<A>>(); }"),
                         RuleId::MatchesNothing) == 1u);
  }

  TEST("unknown-attribute should flag non-standard and misspelt attributes")
  {
    const auto doc = lspTest::analysed(
        "[[nodiscrad]] int f();\n[[nodiscard, maybe_unused]] int g();\n"
        "struct S { [[hide]] int a; [[sf::hide]] int b; [[gnu::hott]] int c; "
        "[[weird]] int d; };\n",
        "/t/notCodegen.cpp");
    CHECK(lspTest::count(*doc, RuleId::UnknownAttribute) == 4u);
    // The reserved spellings GCC and Clang accept are standard too.
    CHECK(lspTest::analysed("[[__nodiscard__, __maybe_unused__]] int h();\n",
                            "/t/notCodegen.cpp")
              ->diagnostics.empty());
    const auto* first = lspTest::first(*doc, RuleId::UnknownAttribute);
    CHECK(first &&
          first->message ==
              "There is no attribute nodiscrad. Use nodiscard if that's what "
              "you meant.");
    const auto after = fixed(*doc, RuleId::UnknownAttribute);
    CHECK(after->text.starts_with("[[nodiscard]] int f();"));
    std::vector<sfs::codegen::TextEdit> all;

    for (const auto& d : doc->diagnostics)
      all.insert(all.end(), d.fix.begin(), d.fix.end());

    const std::string text = lspTest::applyEdits(doc->text, all);
    CHECK(text.find("[[sfs::hide]] int a; [[sfs::hide]] int b;") !=
          std::string::npos);
  }

  TEST(
      "each lint should be hidden by each sfs-ignore form and by disabledRules")
  {
    const std::string line =
        "  query<A, sfs::Any<B>>(); // sfs-ignore(single-any)\n";
    const std::string next = "  // sfs-ignore-next-line(single-any): a "
                             "reason\n  query<A, sfs::Any<B>>();\n";
    const std::string file = "// sfs-ignore-file(single-any)\n";
    const std::string bare = "  query<A, sfs::Any<B>>();\n";
    CHECK(
        lspTest::analysed("void f()\n{\n" + line + "}\n")->diagnostics.empty());
    CHECK(
        lspTest::analysed("void f()\n{\n" + next + "}\n")->diagnostics.empty());
    CHECK(lspTest::analysed(file + "void f()\n{\n" + bare + "}\n")
              ->diagnostics.empty());
    sfs::codegen::RuleSet disabled;
    CHECK(disableRule("single-any", disabled).empty());
    CHECK(!disableRule("duplicate-type", disabled).empty());
    CHECK(!disableRule("bad-ignore", disabled).empty());
    CHECK(lspTest::analysed(
              "void f()\n{\n" + bare + "}\n", "/t/file.cpp", nullptr, disabled)
              ->diagnostics.empty());
    // A comment hides only the rules it names, on its own line.
    const auto other = lspTest::analysed(
        "void f()\n{\n  query<A, sfs::Any<B>>(); // sfs-ignore(own-entity)\n" +
        bare + "}\n");
    CHECK(lspTest::count(*other, RuleId::SingleAny) == 2u);
    const auto typo =
        lspTest::analysed("void f()\n{\n  query<A, sfs::Any<B>>(); // "
                          "sfs-ignore(single-anyy)\n}\n");
    CHECK(lspTest::count(*typo, RuleId::BadIgnore) == 1u);
  }

  TEST("the ignore actions should insert or extend comments, and leave the "
       "warning gone")
  {
    const ClientSettings settings;
    const auto doc = lspTest::analysed(
        "#pragma once\nvoid f()\n{\n    query<A, sfs::Any<B>>();\n}\n",
        "/t/f.h");
    const auto* diagnostic = lspTest::first(*doc, RuleId::SingleAny);
    CHECK(diagnostic != nullptr);

    if (!diagnostic)
      continue;

    const std::string onLine = lspTest::applyEdits(
        doc->text, ignoreEdits(*doc, RuleId::SingleAny, 3, false));
    CHECK(
        onLine.find("{\n    // sfs-ignore-next-line(single-any)\n    query") !=
        std::string::npos);
    CHECK(lspTest::analysed(onLine, "/t/f.h")->diagnostics.empty());
    const std::string inFile = lspTest::applyEdits(
        doc->text, ignoreEdits(*doc, RuleId::SingleAny, 0, true));
    CHECK(inFile.starts_with(
        "#pragma once\n// sfs-ignore-file(single-any)\nvoid f()"));
    CHECK(lspTest::analysed(inFile, "/t/f.h")->diagnostics.empty());

    // Appended to a comment above or on the line, or to the file's comment.
    const auto above = lspTest::analysed(
        "void f()\n{\n  // sfs-ignore-next-line(own-entity)\n  query<A, "
        "sfs::Any<B>>();\n}\n");
    const std::string extended = lspTest::applyEdits(
        above->text, ignoreEdits(*above, RuleId::SingleAny, 3, false));
    CHECK(extended.find("// sfs-ignore-next-line(own-entity, single-any)\n") !=
          std::string::npos);
    const auto trailing =
        lspTest::analysed("void f()\n{\n  query<A, sfs::Any<B>>(); // "
                          "sfs-ignore(own-entity)\n}\n");
    CHECK(
        lspTest::applyEdits(
            trailing->text, ignoreEdits(*trailing, RuleId::SingleAny, 2, false))
            .find("// sfs-ignore(own-entity, single-any)") !=
        std::string::npos);
    const auto top = lspTest::analysed("// sfs-ignore-file(own-entity)\nvoid "
                                       "f() { query<A, sfs::Any<B>>(); }\n");
    const std::string topExtended = lspTest::applyEdits(
        top->text, ignoreEdits(*top, RuleId::SingleAny, 0, true));
    CHECK(topExtended.starts_with(
        "// sfs-ignore-file(own-entity, single-any)\n"));
    CHECK(lspTest::analysed(topExtended)->diagnostics.empty());
    const auto noPragma =
        lspTest::analysed("void f() { query<A, sfs::Any<B>>(); }\n");
    CHECK(
        lspTest::applyEdits(
            noPragma->text, ignoreEdits(*noPragma, RuleId::SingleAny, 0, true))
            .starts_with("// sfs-ignore-file(single-any)\nvoid f()"));

    // The code actions: the fix first, then the two ignores; none for errors.
    const json actions = codeActions(*doc, {3, 0}, {3, 0}, settings);
    CHECK(actions.size() == 3u);
    CHECK(actions.size() == 3u && actions[0]["isPreferred"] == true);
    CHECK(actions.size() == 3u &&
          actions[1]["title"] == "Ignore single-any on this line");
    const auto error = lspTest::analysed(
        "struct [[sfs::component]] S { [[sfs::hide]] int a; };\n"
        "namespace b { struct [[sfs::tag]] S {}; }\n",
        "/t/S.h");
    CHECK(error->diagnostics.size() == 1u &&
          lspTest::count(*error, RuleId::DuplicateType) == 1u);
    CHECK(codeActions(*error, {1, 0}, {1, 0}, settings).empty());
  }

  TEST("the project index should know systems in and out of class and follow "
       "saves")
  {
    Project project;
    CHECK(project.index.isScriptHeader(project.root /
                                       "scripts/systems/SpawnSystem.h"));
    CHECK(!project.index.isScriptHeader(project.root / "other/X.h"));
    lspTest::writeFile(project.root / "scripts/systems/NewSystem.h",
                       "#pragma once\nstruct NewSystem : sfs::System {};\n");
    project.index.rescan();
    CHECK(project.index.pending());
    project.index.indexAll(lspTest::parser());
    CHECK(project.index.isSystem("NewSystem"));
    std::filesystem::remove(project.root / "scripts/systems/NewSystem.h");
    project.index.rescan();
    CHECK(!project.index.isSystem("NewSystem"));
    const auto edited =
        lspTest::document("#pragma once\nstruct SpawnSystem {};\n",
                          project.root / "scripts/systems/SpawnSystem.h");
    project.index.update(edited->path,
                         sfs::codegen::parseHeader(
                             edited->text, edited->path, edited->tree.get()),
                         edited->tree.get(),
                         edited->text);
    CHECK(!project.index.isSystem("SpawnSystem"));
  }

  TEST("the project index should know services")
  {
    Project project;
    lspTest::writeFile(project.root / "scripts/services/SquadService.h",
                       "#pragma once\nclass SquadService : public "
                       "sfs::Service { void create() override; };\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    CHECK(project.index.isService("SquadService"));
    CHECK(!project.index.isSystem("SquadService"));
    CHECK(!project.index.isService("SpawnSystem"));
  }

  TEST("service-reaches-registry should flag a service's registry or scene, "
       "and nothing in a system")
  {
    const auto doc = lspTest::analysed(
        "class Squad : public sfs::Service\n{\n"
        "public:\n"
        "  explicit Squad(sfs::Registry& registry);\n"
        "  Squad(int count, sfs::Scene* scene) {}\n"
        "protected:\n"
        "  void create() override\n  {\n"
        "    sfs::Scene* local = nullptr;\n"
        "    events().on<HitEvent>(this,\n"
        "        [](const sfs::Entity& e, const HitEvent&) {});\n"
        "    auto later = [](sfs::Registry& r) {};\n  }\n"
        "  void help(const sfs::Entity& target, int count);\n"
        "private:\n"
        "  sfs::Registry* m_registry = nullptr;\n"
        "  sfs::Scene m_scene;\n"
        "  std::unique_ptr<sfs::Scene> m_owned;\n"
        "  sfs::QueryView<Guard> m_guards;\n"
        "  sfs::EventConsumer<HitEvent> m_hits;\n"
        "  std::vector<sfs::Entity> m_seen;\n"
        "};\n"
        "class Patrol : public sfs::System\n{\n"
        "  sfs::Registry* m_other = nullptr;\n"
        "  void update(double) override { sfs::Scene* s = nullptr; }\n"
        "};\n");
    CHECK(lspTest::count(*doc, RuleId::ServiceReachesRegistry) == 8u);
    const auto* first = lspTest::first(*doc, RuleId::ServiceReachesRegistry);
    CHECK(first && first->range.startRow == 3u &&
          first->message ==
              "A Service works on the entities its events hand it and never "
              "reaches the registry. Do work over lists of entities in a "
              "System.");
    std::size_t lists = 0;

    for (const auto& diagnostic : doc->diagnostics)
      if (diagnostic.message.find("never reaches a list of entities") !=
          std::string::npos)
        ++lists;

    CHECK(lists == 1u);
  }

  TEST("service-update-method should flag a service's update or hooks, and "
       "not a system's")
  {
    const auto doc =
        lspTest::analysed("class Squad : public sfs::Service\n{\n"
                          "protected:\n"
                          "  void create() override {}\n"
                          "  void update(double deltaTime);\n"
                          "  void lateUpdate(double) {}\n"
                          "  void render();\n"
                          "  void onEntityAdded(const sfs::Entity& e) {}\n"
                          "  void onEntityRemoved(const sfs::Entity& e);\n"
                          "  void updateRoutes();\n"
                          "};\n"
                          "class Patrol : public sfs::System\n{\n"
                          "  void update(double) override {}\n"
                          "};\n");
    CHECK(lspTest::count(*doc, RuleId::ServiceUpdateMethod) == 5u);
    const auto* first = lspTest::first(*doc, RuleId::ServiceUpdateMethod);
    CHECK(first && first->range.startRow == 4u &&
          first->message ==
              "A Service has no update or hooks, so update() is never "
              "called. Do the work in an event handler, or make it a "
              "System.");
  }

  TEST("engine-internal should flag sfs::detail in a project, and nothing "
       "outside one")
  {
    Project project;
    const std::string source =
        "#include <sfs/sfs.h>\n"
        "sfs::Registry* reach(const sfs::Entity& e)\n"
        "{ return sfs::detail::EntityAccess::registry(e); }\n"
        "namespace mine { using namespace sfs; bool b = detail::EventHost::on; "
        "}\n"
        "using namespace sfs::detail;\n"
        "auto* host = ::sfs::detail::EventHost::owner;\n"
        "namespace d = sfs::detail;\n"
        "namespace e = ::sfs::detail;\n";
    const auto inProject = lspTest::analysed(
        source, project.root / "scripts/utils/Reach.h", &project.index);
    CHECK(lspTest::count(*inProject, RuleId::EngineInternal) == 6u);
    const auto* first = lspTest::first(*inProject, RuleId::EngineInternal);
    CHECK(first && first->range.startRow == 2u);
    // A project's own detail, where SFS's names aren't visible.
    const auto own = lspTest::analysed(
        "namespace other { namespace detail { int x; } int y = detail::x; }\n",
        project.root / "scripts/utils/Other.h",
        &project.index);
    CHECK(lspTest::count(*own, RuleId::EngineInternal) == 0u);
    // The SFS tree isn't a project: no index.
    const auto engine = lspTest::analysed(source, "engine/src/reach.cpp");
    CHECK(lspTest::count(*engine, RuleId::EngineInternal) == 0u);
  }

  TEST("per-entity-map and event-handle-outside-create should cover services")
  {
    const auto doc = lspTest::analysed(
        "class Squad : public sfs::Service\n{\n"
        "  std::unordered_map<sfs::Entity, int> m_orders;\n"
        "  sfs::EventConsumer<HitEvent> m_hits;\n"
        "  sfs::EventConsumer<Moved> m_moved;\n"
        "  void create() override\n  {\n"
        "    events().on<HitEvent>(this,\n"
        "        [this](const HitEvent&) { m_moved = consumer<Moved>(); });\n"
        "  }\n"
        "  void later() { m_moved = consumer<Moved>(); }\n"
        "};\n");
    CHECK(lspTest::count(*doc, RuleId::PerEntityMap) == 1u);
    const auto* map = lspTest::first(*doc, RuleId::PerEntityMap);
    CHECK(map && map->message.starts_with("A service should not keep"));
    CHECK(lspTest::count(*doc, RuleId::EventHandleOutsideCreate) == 1u);
    const auto* handle = lspTest::first(*doc, RuleId::EventHandleOutsideCreate);
    CHECK(handle && handle->range.startRow == 8u);
  }

  TEST("response-sent-twice should count a service's sends as its own")
  {
    Project project;
    const auto doc = lspTest::analysed(
        "class Planner : public sfs::Service\n{\n"
        "  void create() override\n  {\n"
        "    events().on<PathRequest>(this,\n"
        "        [](const sfs::Entity&, const PathRequest&,\n"
        "           const sfs::Responder<PathRequest>& responder)\n"
        "        { responder.respond(PathFoundResponse{1}); });\n"
        "  }\n};\n",
        project.root / "scripts/services/Planner.cpp",
        &project.index);
    CHECK(lspTest::count(*doc, RuleId::ResponseSentTwice) == 1u);
  }

  TEST("--check over a fixture tree should print the golden listing")
  {
    Project project;
    lspTest::writeFile(project.root / "scripts/systems/HealthSystem.cpp",
                       "void HealthSystem::update(double)\n{\n  "
                       "registry->getSystem<SpawnSystem>();\n}\n");
    lspTest::writeFile(project.root / "scripts/utils/Helpers.h",
                       "#pragma once\nint helper();\n");
    const std::filesystem::path output = project.root / "out.txt";
    const std::string command = "\"" SFS_LSP_PATH "\" --check \"" +
                                (project.root / "scripts").string() +
                                "\" > \"" + output.string() + "\"";
    CHECK(testing::runCommand(command) == 0);
    std::ifstream in(output);
    std::stringstream printed;
    printed << in.rdbuf();
    // sfs-lsp prints each file's normal path, in the platform's separators.
    const auto printedPath = [&](const char* file)
    { return (project.root / file).lexically_normal().string(); };
    const std::string golden =
        printedPath("scripts/systems/HealthSystem.cpp") +
        ":3:3: warning: Game code should not look systems up, as this "
        "getSystem() does. Use the engine's facilities (physics(), "
        "navigation(), graphics(), ...) for engine features; read game state "
        "from components and scene data, and send what one part tells "
        "another as an event. [system-lookup]\n" +
        printedPath("scripts/utils/Helpers.h") +
        ":1:1: warning: Nothing in this header is registered: no system, "
        "service, game object, mesh source or scriptable object named after "
        "the file (Helpers), and nothing marked [[sfs::component]], "
        "[[sfs::tag]], [[sfs::scene_data]], [[sfs::reflect]] or as an event. "
        "Mark what codegen should read, or mark a helper header with "
        "sfs-ignore-file(no-script-type). [no-script-type]\n";
    CHECK(printed.str() == golden);
  }

  TEST("has-then-get should flag a has-test guarding a lookup, and fix each "
       "shape")
  {
    // (b) if (E.has<T>()) S
    const auto plain = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n  if (e.hasComponent<Door>())\n"
        "    e.getComponent<Door>().x = 1;\n}\n");
    CHECK(lspTest::count(*plain, RuleId::HasThenGet) == 1u);
    const auto* found = lspTest::first(*plain, RuleId::HasThenGet);
    CHECK(found && found->range.startRow == 2u &&
          found->message ==
              "This looks Door up twice, with hasComponent<Door>() and then "
              "getComponent<Door>(). Use getComponent<Door>() alone, which "
              "gives null when Door is missing.");
    const auto plainFixed = fixed(*plain, RuleId::HasThenGet);
    CHECK(plainFixed->text == "void f(sfs::Entity e)\n{\n  if (Door* door = "
                              "e.getComponent<Door>())\n    door->x = 1;\n}\n");
    CHECK(plainFixed->diagnostics.empty());

    // (c) the test first, or after E.isValid(); a bound reference lends its
    // name.
    const auto chained = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n"
        "  if (e.isValid() && e.hasComponent<Door>() && ready)\n  {\n"
        "    const Door& h = e.getComponent<Door>();\n    use(h.y, &h);\n"
        "  }\n}\n");
    const auto chainedFixed = fixed(*chained, RuleId::HasThenGet);
    CHECK(chainedFixed->text ==
          "void f(sfs::Entity e)\n{\n"
          "  if (const Door* h = e.getComponent<Door>(); h && ready)\n  {\n"
          "    use(h->y, h);\n  }\n}\n");
    CHECK(onlyFollowUps(*chainedFixed));

    // (d) the negated early-out, with the handle's validity test dropped.
    const auto early = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n"
        "  if (!e.isValid() || !e.hasComponent<sfs::TransformComponent>())\n"
        "    return;\n  e.getComponent<sfs::TransformComponent>().position = "
        "{};\n  move(e.getComponent<sfs::TransformComponent>());\n}\n");
    const auto earlyFixed = fixed(*early, RuleId::HasThenGet);
    CHECK(earlyFixed->text ==
          "void f(sfs::Entity e)\n{\n"
          "  sfs::TransformComponent* transform = "
          "e.getComponent<sfs::TransformComponent>();\n  if (!transform)\n"
          "    return;\n  transform->position = {};\n  move(*transform);\n}\n");
    CHECK(earlyFixed->diagnostics.empty());

    // (a) the pointer ternary, the old form and the new.
    const auto ternary = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n  Motion* m = e.hasComponent<Motion>() ? "
        "&e.getComponent<Motion>() : nullptr;\n  Motion* n = "
        "registry->hasComponent<Motion>(e) ? "
        "registry->getComponent<Motion>(e) : nullptr;\n}\n");
    CHECK(lspTest::count(*ternary, RuleId::HasThenGet) == 2u);
    std::vector<sfs::codegen::TextEdit> both;

    for (const auto& d : ternary->diagnostics)
      if (d.rule == RuleId::HasThenGet)
        both.insert(both.end(), d.fix.begin(), d.fix.end());

    CHECK(lspTest::applyEdits(ternary->text, both) ==
          "void f(sfs::Entity e)\n{\n  Motion* m = e.getComponent<Motion>();\n"
          "  Motion* n = registry->getComponent<Motion>(e);\n}\n");

    // After the handle's validity test, and inside parentheses.
    const auto valid = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n  Motion* m = e.isValid() && "
        "e.hasComponent<Motion>() ? &e.getComponent<Motion>() : nullptr;\n"
        "  if ((e.isValid() && e.hasComponent<Fault>()))\n"
        "    e.getComponent<Fault>().on = true;\n}\n");
    std::vector<sfs::codegen::TextEdit> each;

    for (const auto& d : valid->diagnostics)
      if (d.rule == RuleId::HasThenGet)
        each.insert(each.end(), d.fix.begin(), d.fix.end());

    CHECK(lspTest::applyEdits(valid->text, each) ==
          "void f(sfs::Entity e)\n{\n  Motion* m = e.getComponent<Motion>();\n"
          "  if (Fault* fault = e.getComponent<Fault>())\n"
          "    fault->on = true;\n}\n");

    // A value ternary is reported without a fix; asking alone isn't flagged.
    const auto value = lspTest::analysed(
        "float f(sfs::Entity e)\n{\n  bool has = e.hasComponent<A>();\n"
        "  return e.hasComponent<A>() ? e.getComponent<A>().v : 0.0f;\n}\n");
    CHECK(lspTest::count(*value, RuleId::HasThenGet) == 1u);
    CHECK(lspTest::first(*value, RuleId::HasThenGet) &&
          lspTest::first(*value, RuleId::HasThenGet)->fix.empty());
  }

  TEST("has-then-get should skip other handles, changed handles and removal "
       "hooks, and refuse clashing names")
  {
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "void f(sfs::Entity a, sfs::Entity b)\n{\n  if "
                  "(a.hasComponent<T>())\n    b.getComponent<T>().x = 1;\n"
                  "  if (a.hasComponent<T>())\n  {\n    a = other();\n"
                  "    a.getComponent<T>().x = 1;\n  }\n}\n"),
              RuleId::HasThenGet) == 0u);
    // A component being removed is still there to look up, but has says no.
    const std::string hooks =
        "class S : public sfs::System\n{\n"
        "  void onEntityRemoved(const sfs::Entity& e) override\n  {\n"
        "    if (e.hasComponent<T>())\n      e.getComponent<T>().x = 1;\n  }\n"
        "  void create() override\n  {\n    observe<T>(nullptr, [](const "
        "sfs::Entity& e) { if (e.hasComponent<T>()) "
        "e.getComponent<T>().x = 1; });\n  }\n};\n";
    CHECK(lspTest::count(*lspTest::analysed(hooks), RuleId::HasThenGet) == 0u);
    // The name T gives is the handle's own: reported, not fixed.
    const auto clash = lspTest::analysed(
        "void f(sfs::Entity vehicle)\n{\n  if "
        "(vehicle.hasComponent<sfs::VehicleComponent>())\n"
        "    vehicle.getComponent<sfs::VehicleComponent>().on = true;\n}\n");
    CHECK(lspTest::count(*clash, RuleId::HasThenGet) == 1u);
    CHECK(lspTest::first(*clash, RuleId::HasThenGet) &&
          lspTest::first(*clash, RuleId::HasThenGet)->fix.empty());
    // Hidden like any lint.
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "void f(sfs::Entity e)\n{\n  // "
                  "sfs-ignore-next-line(has-then-get)\n  if "
                  "(e.hasComponent<A>())\n    e.getComponent<A>().x = 1;\n}\n"),
              RuleId::HasThenGet) == 0u);
  }

  TEST("is-alive should flag handles it can type, and fold pairs")
  {
    const auto doc = lspTest::analysed(
        "struct Holder { sfs::Entity target; };\n"
        "void f(const sfs::Entity& e, Creature c, Holder& h)\n{\n"
        "  if (e.isValid() && e.isAlive()) {}\n"
        "  if (!h.target.isValid() || !h.target.isAlive()) {}\n"
        "  if (h.target.isAlive()) {}\n  if (c.isAlive()) {}\n"
        "  registry->isAlive(e);\n  for (const sfs::Entity& x : list) if "
        "(!x.isAlive()) {}\n}\n");
    CHECK(lspTest::count(*doc, RuleId::IsAlive) == 5u);
    std::vector<sfs::codegen::TextEdit> all;

    for (const auto& d : doc->diagnostics)
      all.insert(all.end(), d.fix.begin(), d.fix.end());

    const std::string text = lspTest::applyEdits(doc->text, all);
    CHECK(text.find("if (e.isValid()) {}") != std::string::npos);
    CHECK(text.find("if (!h.target.isValid()) {}") != std::string::npos);
    CHECK(text.find("if (h.target.isValid()) {}") != std::string::npos);
    CHECK(text.find("if (c.isAlive()) {}") != std::string::npos);
    CHECK(text.find("registry->isValid(e);") != std::string::npos);
    CHECK(text.find("if (!x.isValid()) {}") != std::string::npos);
    CHECK(lspTest::count(*lspTest::analysed(text), RuleId::IsAlive) == 0u);
  }

  TEST("is-alive should keep 'was an entity, now dead' meaning what it says")
  {
    // In one chain: the validity test becomes a comparison with an empty
    // handle; the renamed test alone would never hold.
    const auto chain = lspTest::analysed(
        "void f(sfs::Entity x, sfs::Entity y)\n{\n"
        "  if (x.isValid() && ready && !x.isAlive()) gone(x);\n"
        "  bool fine = !y.isValid() || y.isAlive();\n}\n");
    CHECK(lspTest::count(*chain, RuleId::IsAlive) == 2u);
    std::vector<sfs::codegen::TextEdit> all;

    for (const auto& d : chain->diagnostics)
      if (d.rule == RuleId::IsAlive)
        all.insert(all.end(), d.fix.begin(), d.fix.end());

    CHECK(lspTest::applyEdits(chain->text, all) ==
          "void f(sfs::Entity x, sfs::Entity y)\n{\n"
          "  if (x != sfs::Entity{} && ready && !x.isValid()) gone(x);\n"
          "  bool fine = y == sfs::Entity{} || y.isValid();\n}\n");
    // Under an earlier validity test (an if, or an early-out): reported for a
    // hand fix.
    const auto guarded = lspTest::analysed(
        "void f(sfs::Entity x, sfs::Entity y)\n{\n"
        "  if (x.isValid())\n    if (!x.isAlive()) gone(x);\n"
        "  if (!y.isValid())\n    return;\n  if (!y.isAlive()) gone(y);\n}\n");
    CHECK(lspTest::count(*guarded, RuleId::IsAlive) == 2u);

    for (const auto& d : guarded->diagnostics)
      if (d.rule == RuleId::IsAlive)
        CHECK(d.fix.empty() &&
              d.message.find("!= sfs::Entity{}") != std::string::npos);
  }

  TEST("row-lookup should flag lookups of a loop's own row and unpack it")
  {
    const auto query = lspTest::analysed(
        "void f()\n{\n"
        "  for (const sfs::Entity& v : registry->query<A, sfs::Any<B, C>>())\n"
        "  {\n    A& a = v.getComponent<A>();\n"
        "    a.n += v.getComponent<B>().k;\n  }\n}\n");
    CHECK(lspTest::count(*query, RuleId::RowLookup) == 2u);
    const auto* found = lspTest::first(*query, RuleId::RowLookup);
    CHECK(found && found->message ==
                       "This looks A up on the loop's own entity, whose row "
                       "already has it. Unpack the row instead, as in for "
                       "(auto [v, ...] : ...).");
    const auto queryFixed = fixed(*query, RuleId::RowLookup);
    CHECK(queryFixed->text ==
          "void f()\n{\n"
          "  for (auto [a, b, c] : "
          "registry->query<A, sfs::Any<B, C>>().components())\n"
          "  {\n    a.n += b->k;\n  }\n}\n");
    CHECK(onlyFollowUps(*queryFixed));

    // The system's own list: only what's used, in registration order.
    const auto system = lspTest::analysed(
        "class S : public sfs::System\n{\n"
        "  void create() override\n  {\n    registerComponent<Leaf>();\n"
        "    registerComponent<sfs::TransformComponent>();\n  }\n"
        "  void update(double) override\n  {\n"
        "    for (const sfs::Entity& e : getEntities())\n"
        "      e.getComponent<sfs::TransformComponent>().x = 1;\n  }\n};\n");
    const auto systemFixed = fixed(*system, RuleId::RowLookup);
    CHECK(systemFixed->text.find(
              "    for (sfs::TransformComponent& transform : "
              "getEntities<sfs::TransformComponent>())\n      transform.x = "
              "1;\n") != std::string::npos);
    CHECK(lspTest::count(*systemFixed, RuleId::RowLookup) == 0u);

    // A query alias of the file, as written; an entity the body still reads
    // stays.
    const auto alias = lspTest::analysed(
        "using Parts = sfs::Query<Wheel, sfs::TransformComponent>;\n"
        "void f()\n{\n  for (sfs::Entity p : registry->query<Parts>())\n"
        "    p.getComponent<Wheel>().spin = p.getId();\n}\n");
    const auto aliasFixed = fixed(*alias, RuleId::RowLookup);
    CHECK(aliasFixed->text.find("for (auto [p, wheel, transform] : "
                                "registry->query<Parts>())\n    wheel.spin = "
                                "p.getId();") != std::string::npos);
    CHECK(aliasFixed->diagnostics.empty());
  }

  TEST("row-lookup should read an engine system's registration from its "
       "header and .cpp")
  {
    // The SFS tree has no project index: the class is found through the
    // .cpp's #include, under an include folder above it.
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "sfsLspEngineTree";
    std::filesystem::remove_all(root);
    lspTest::writeFile(root / ".sfs-engine", "# SFS\n");
    lspTest::writeFile(
        root / "engine/include/engine/runtime/systems/animationSystem.h",
        "#pragma once\nnamespace sfs\n{\nclass AnimationSystem : public "
        "System\n"
        "{\nprotected:\n  void create() override { "
        "registerComponent<AnimatorComponent>(); }\n"
        "  void update(double) override;\n};\n"
        "class PhysicsSystem2D : public System\n{\nprotected:\n"
        "  void create() override;\n  void update(double) override;\n};\n}\n");
    const auto animation = lspTest::analysed(
        "#include \"engine/runtime/systems/animationSystem.h\"\nnamespace "
        "sfs\n{\nvoid AnimationSystem::update(double)\n{\n"
        "  for (const Entity& e : getEntities())\n"
        "    e.getComponent<AnimatorComponent>().time += 1;\n}\n}\n",
        root / "engine/src/runtime/animation/animationSystem.cpp");
    CHECK(lspTest::count(*animation, RuleId::RowLookup) == 1u);
    CHECK(fixed(*animation, RuleId::RowLookup)
              ->text.find("for (AnimatorComponent& animator : "
                          "getEntities<AnimatorComponent>())\n    "
                          "animator.time += 1;") != std::string::npos);
    // Registered in the .cpp's own out-of-line create().
    const auto physics = lspTest::analysed(
        "#include \"engine/runtime/systems/animationSystem.h\"\nnamespace "
        "sfs\n{\nvoid PhysicsSystem2D::create()\n{\n"
        "  registerComponent<Body2D>();\n  "
        "registerComponent<TransformComponent>();\n}\n"
        "void PhysicsSystem2D::update(double)\n{\n"
        "  for (const Entity& e : getEntities())\n"
        "    e.getComponent<Body2D>().v = 0;\n}\n}\n",
        root / "engine/src/runtime/systems/physicsSystem2D.cpp");
    CHECK(lspTest::count(*physics, RuleId::RowLookup) == 1u);
    CHECK(fixed(*physics, RuleId::RowLookup)
              ->text.find("for (Body2D& body2D : getEntities<Body2D>())") !=
          std::string::npos);
    std::filesystem::remove_all(root);
  }

  TEST("row-lookup should report loops it can't unpack without a fix")
  {
    // Over a bound list; the entity reassigned; a lookup in a lambda; a name
    // the loop already uses.
    const auto doc = lspTest::analysed(
        "void f()\n{\n"
        "  const std::vector<sfs::Entity>& list = registry->query<A>();\n"
        "  for (const sfs::Entity& v : list)\n    v.getComponent<A>().x = 1;\n"
        "  for (sfs::Entity v : registry->query<A>())\n  {\n"
        "    v.getComponent<A>().x = 1;\n    v = other();\n  }\n"
        "  for (const sfs::Entity& v : registry->query<A>())\n"
        "    later([&] { v.getComponent<A>().x = 1; });\n"
        "  for (const sfs::Entity& v : registry->query<A>())\n"
        "    v.getComponent<A>().x = a;\n}\n");
    CHECK(lspTest::count(*doc, RuleId::RowLookup) == 4u);

    for (const auto& d : doc->diagnostics)
      if (d.rule == RuleId::RowLookup)
        CHECK(d.fix.empty());

    // A copy of a list isn't its rows.
    CHECK(lspTest::count(*lspTest::analysed(
                             "void f()\n{\n  for (sfs::Entity v : "
                             "std::vector<sfs::Entity>(registry->query<A>()))\n"
                             "    v.getComponent<A>().x = 1;\n}\n"),
                         RuleId::RowLookup) == 0u);
  }

  TEST("filter-in-loop should flag a query loop that skips entities without "
       "a component, and add it to the query")
  {
    // A pointer declared in the condition becomes the row's binding.
    const auto declared = lspTest::analysed(
        "void f()\n{\n"
        "  for (const sfs::Entity& e : registry->query<A, B>())\n"
        "    if (Ticket* ticket = e.getComponent<Ticket>())\n"
        "    {\n      ticket->x = 1;\n      use(ticket);\n"
        "      (*ticket).y = 2;\n    }\n}\n");
    CHECK(lspTest::count(*declared, RuleId::FilterInLoop) == 1u);
    const auto* found = lspTest::first(*declared, RuleId::FilterInLoop);
    CHECK(found && found->message ==
                       "This loop goes through every entity in the query and "
                       "skips those without a Ticket. Add Ticket to the "
                       "query so it only visits the entities that have one.");
    const auto declaredFixed = fixed(*declared, RuleId::FilterInLoop);
    CHECK(declaredFixed->text ==
          "void f()\n{\n"
          "  for (auto [a, b, ticket] : "
          "registry->query<A, B, Ticket>().components())\n"
          "  {\n    ticket.x = 1;\n    use(&ticket);\n"
          "    (ticket).y = 2;\n  }\n}\n");
    CHECK(onlyFollowUps(*declaredFixed));

    // A loop that unpacks its row already gains a binding.
    const auto unpacked = lspTest::analysed(
        "void f()\n{\n  for (auto [e, a] : registry->query<A>())\n"
        "    if (Door* door = e.getComponent<Door>())\n"
        "      door->n += a.n;\n}\n");
    CHECK(lspTest::count(*unpacked, RuleId::FilterInLoop) == 1u);
    const auto unpackedFixed = fixed(*unpacked, RuleId::FilterInLoop);
    CHECK(unpackedFixed->text ==
          "void f()\n{\n  for (auto [a, door] : registry->query<A, "
          "Door>().components())\n    door.n += a.n;\n}\n");
    CHECK(onlyFollowUps(*unpackedFixed));
    // The entity stays when what's left of the body reads it.
    const auto kept = fixed(
        *lspTest::analysed("void f()\n{\n  for (auto [e, a] : "
                           "registry->query<A>())\n"
                           "    if (Door* door = e.getComponent<Door>())\n"
                           "      door->n += a.n + e.getId();\n}\n"),
        RuleId::FilterInLoop);
    CHECK(kept->text == "void f()\n{\n  for (auto [e, a, door] : "
                        "registry->query<A, Door>())\n    door.n += a.n + "
                        "e.getId();\n}\n");
    CHECK(onlyFollowUps(*kept));

    // A plain test in a block, as hasComponent: the list alone changes.
    const auto tested = lspTest::analysed(
        "void f()\n{\n  for (const sfs::Entity& e : registry->query<A>())\n"
        "  {\n    // Only the tagged ones.\n    if (e.hasComponent<Tag>())\n"
        "      count(e);\n  }\n}\n");
    CHECK(lspTest::count(*tested, RuleId::FilterInLoop) == 1u);
    // The comment would go: no fix.
    CHECK(lspTest::first(*tested, RuleId::FilterInLoop)->fix.empty());
    const auto plain = lspTest::analysed(
        "void f()\n{\n  for (const sfs::Entity& e : registry->query<A>())\n"
        "  {\n    if (e.getComponent<Tag>() != nullptr)\n"
        "      count(e);\n  }\n}\n");
    CHECK(fixed(*plain, RuleId::FilterInLoop)->text ==
          "void f()\n{\n  for (const sfs::Entity& e : registry->query<A, "
          "Tag>())\n  {\n    count(e);\n  }\n}\n");

    // Reported without a fix: over a bound list, the system's own list, a
    // condition with more to it, an entity by value used where a row's const
    // entity can't be, a pointer that's reassigned or passed on as const.
    const auto reported = lspTest::analysed(
        "class S : public sfs::System\n{\n"
        "  void create() override { registerComponent<Leaf>(); }\n"
        "  void update(double) override\n  {\n"
        "    const std::vector<sfs::Entity>& list = registry->query<A>();\n"
        "    for (const sfs::Entity& e : list)\n"
        "      if (const Ticket* ticket = e.getComponent<Ticket>(); ticket "
        "&& ticket->x == y)\n        hit();\n"
        "    for (const sfs::Entity& e : getEntities())\n"
        "      if (Ticket* ticket = e.getComponent<Ticket>())\n"
        "        ticket->x = 1;\n"
        "    for (const sfs::Entity& e : registry->query<A>())\n"
        "      if (e.getComponent<Ticket>() && ready)\n        go(e);\n"
        "    for (sfs::Entity e : registry->query<A>())\n"
        "      if (Ticket* ticket = e.getComponent<Ticket>())\n"
        "        take(e);\n"
        "    for (const sfs::Entity& e : registry->query<A>())\n"
        "      if (Ticket* ticket = e.getComponent<Ticket>())\n"
        "        ticket = next(ticket);\n"
        "    for (const sfs::Entity& e : registry->query<A>())\n"
        "      if (const Ticket* ticket = e.getComponent<Ticket>())\n"
        "        show(ticket);\n  }\n};\n");
    CHECK(lspTest::count(*reported, RuleId::FilterInLoop) == 6u);

    for (const auto& d : reported->diagnostics)
      if (d.rule == RuleId::FilterInLoop)
        CHECK(d.fix.empty());

    bool systemMessage = false;

    for (const auto& d : reported->diagnostics)
      systemMessage =
          systemMessage ||
          d.message == "This loop goes through every entity of the system and "
                       "skips those without a Ticket. Go through a query "
                       "that also lists Ticket so it only visits the "
                       "entities that have one.";

    CHECK(systemMessage);

    // Reported on the loop's `for`, so a comment beside or above the loop
    // hides it, with or without a reason.
    const std::string loop = "  for (auto [e, a] : registry->query<A>())";
    const std::string body = "    if (Door* door = e.getComponent<Door>())\n"
                             "      door->n = 1;\n}\n";
    CHECK(
        lspTest::first(*lspTest::analysed("void f()\n{\n" + loop + "\n" + body),
                       RuleId::FilterInLoop)
            ->range.startRow == 2u);

    for (const std::string& hidden :
         {"void f()\n{\n" + loop + " // sfs-ignore(filter-in-loop)\n" + body,
          "void f()\n{\n  // sfs-ignore-next-line(filter-in-loop)\n" + loop +
              "\n" + body,
          "void f()\n{\n  // sfs-ignore-next-line(filter-in-loop): the "
          "queries are gone by now, so, as it must, it walks them all.\n" +
              loop + "\n" + body})
      CHECK(lspTest::count(*lspTest::analysed(hidden), RuleId::FilterInLoop) ==
            0u);
  }

  TEST("filter-in-loop should leave loops that aren't a query's filter")
  {
    const auto doc = lspTest::analysed(
        "void f(const std::vector<sfs::Entity>& list, sfs::Entity other)\n{\n"
        // Not a query: a parameter, a braced list, another type's entities(),
        // a query view's own list.
        "  for (const sfs::Entity& e : list)\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        "  for (const sfs::Entity& m : {a, b})\n"
        "    if (Door* door = m.getComponent<Door>())\n      door->n = 1;\n"
        "  for (const sfs::Entity& e : history->entities())\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        "  for (const sfs::Entity& e : registry->query<A>().entities())\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        // More than the if, or an else.
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        "    e.getComponent<A>()->x = 2;\n  }\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        "    else\n      lost(e);\n"
        // A guaranteed component, not a filter.
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (Door* door = e.getComponent<Door>(); sfs::expect(door, "
        "e))\n      door->n = 1;\n"
        // Another entity's component.
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (Door* door = other.getComponent<Door>())\n"
        "      door->n = 1;\n"
        "  for (auto [e, a] : registry->query<A>())\n"
        "    if (Door* door = a.target.getComponent<Door>())\n"
        "      door->n = 1;\n"
        // Runs when it's missing.
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (!e.hasComponent<Door>())\n      add(e);\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (const Door* door = e.getComponent<Door>(); !door || "
        "door->n)\n      add(e);\n"
        // Named by the query: required, excluded.
        "  for (const sfs::Entity& e : registry->query<A, sfs::Door>())\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        "  for (const sfs::Entity& e : registry->query<A, "
        "sfs::Excluding<Door>>())\n"
        "    if (Door* door = e.getComponent<Door>())\n      door->n = 1;\n"
        // A list naming it couldn't be gone through as the body removes it.
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (Door* door = e.getComponent<Door>())\n"
        "      e.removeComponent<Door>();\n}\n");
    CHECK(lspTest::count(*doc, RuleId::FilterInLoop) == 0u);
  }

  TEST("unused-row-entity should flag a row's unread entity and loop over the "
       "components alone")
  {
    // One required component: the row converts to it, const as the term is.
    const auto one = lspTest::analysed(
        "void f()\n{\n"
        "  for (auto [e, ticket] : registry->query<Ticket>())\n"
        "    ticket.wait += 1;\n}\n");
    CHECK(lspTest::count(*one, RuleId::UnusedRowEntity) == 1u);
    const auto* found = lspTest::first(*one, RuleId::UnusedRowEntity);
    CHECK(found &&
          found->message ==
              "This loop unpacks each row's entity but never uses it. Loop "
              "over the Ticket alone: `Ticket& ticket`.");
    CHECK(found && found->range.startRow == 2u &&
          found->range.startColumn == 13u);
    const auto oneFixed = fixed(*one, RuleId::UnusedRowEntity);
    CHECK(oneFixed->text ==
          "void f()\n{\n"
          "  for (Ticket& ticket : registry->query<Ticket>())\n"
          "    ticket.wait += 1;\n}\n");
    CHECK(oneFixed->diagnostics.empty());
    CHECK(fixed(*lspTest::analysed(
                    "void f()\n{\n  for (const auto& [e, door] : "
                    "registry->query<const sfs::Door, "
                    "sfs::Excluding<Done>>())\n    use(door);\n}\n"),
                RuleId::UnusedRowEntity)
              ->text == "void f()\n{\n  for (const sfs::Door& door : "
                        "registry->query<const sfs::Door, "
                        "sfs::Excluding<Done>>())\n    use(door);\n}\n");
    // A typed hierarchy walk, and `_`, a name like any other.
    CHECK(fixed(*lspTest::analysed(
                    "void f(sfs::Entity root)\n{\n  for (auto&& [_, leaf] : "
                    "sfs::hierarchy::childrenOf<Leaf>(root))\n    "
                    "leaf.open = true;\n}\n"),
                RuleId::UnusedRowEntity)
              ->text == "void f(sfs::Entity root)\n{\n  for (Leaf& leaf : "
                        "sfs::hierarchy::childrenOf<Leaf>(root))\n    "
                        "leaf.open = true;\n}\n");

    // Several, or an Any member: the header drops the entity and the range
    // gains components().
    const auto several = lspTest::analysed(
        "void f()\n{\n"
        "  for (const auto& [e, motion, command] :\n"
        "       registry->query<Motion, DriveCommand>())\n"
        "    motion.speed = command.speed;\n"
        "  for (auto [e, a, b, c] : registry->query<A, sfs::Any<B, C>>())\n"
        "    a.n += b ? b->k : c->k;\n"
        "  for (auto [e, leaf, stem] : "
        "sfs::hierarchy::descendants<sfs::Any<Leaf, Stem>>(root))\n"
        "    leaf->open = !stem;\n}\n");
    CHECK(lspTest::count(*several, RuleId::UnusedRowEntity) == 3u);
    CHECK(lspTest::first(*several, RuleId::UnusedRowEntity)->message ==
          "This loop unpacks each row's entity but never uses it. Loop over "
          "the components alone, with `.components()`.");
    std::string text = several->text;

    for (int i = 0; i < 3; ++i)
    {
      const auto now = lspTest::analysed(text);
      const auto* next = lspTest::first(*now, RuleId::UnusedRowEntity);
      CHECK(next && !next->fix.empty());

      if (next)
        text = lspTest::applyEdits(text, next->fix);
    }

    CHECK(text ==
          "void f()\n{\n"
          "  for (const auto& [motion, command] :\n"
          "       registry->query<Motion, DriveCommand>().components())\n"
          "    motion.speed = command.speed;\n"
          "  for (auto [a, b, c] : registry->query<A, sfs::Any<B, "
          "C>>().components())\n"
          "    a.n += b ? b->k : c->k;\n"
          "  for (auto [leaf, stem] : "
          "sfs::hierarchy::descendants<sfs::Any<Leaf, Stem>>(root)"
          ".components())\n"
          "    leaf->open = !stem;\n}\n");
    CHECK(onlyFollowUps(*lspTest::analysed(text)));

    // A variable holding the view takes components(); a bound list, a
    // helper's view or the system's own list doesn't, so no fix.
    CHECK(
        fixed(*lspTest::analysed(
                  "void f()\n{\n  const auto list = registry->query<A, "
                  "B>();\n  for (auto [e, a, b] : list)\n    a.n = b.n;\n}\n"),
              RuleId::UnusedRowEntity)
            ->text == "void f()\n{\n  const auto list = registry->query<A, "
                      "B>();\n  for (auto [a, b] : list.components())\n    "
                      "a.n = b.n;\n}\n");
    const auto bound = lspTest::analysed(
        "void f()\n{\n"
        "  const std::vector<sfs::Entity>& list = registry->query<A, B>();\n"
        "  for (auto [e, a, b] : list)\n    a.n = b.n;\n}\n");
    CHECK(lspTest::count(*bound, RuleId::UnusedRowEntity) == 1u);
    CHECK(lspTest::first(*bound, RuleId::UnusedRowEntity)->fix.empty());
  }

  TEST("unused-row-entity should leave loops that read the entity or don't "
       "unpack a row")
  {
    for (const std::string body :
         {"    e.getComponent<B>();\n",
          "    later([&] { take(e); });\n",
          "    LOG_INFO(\"at \" + std::to_string(e.getId()));\n",
          "    n += sizeof(e);\n",
          "    decltype(e) other = e;\n",
          "    if (a.owner == e)\n      a.n = 1;\n"})
      CHECK(
          lspTest::count(*lspTest::analysed("void f()\n{\n  for (auto [e, a] : "
                                            "registry->query<A>())\n" +
                                            body + "}\n"),
                         RuleId::UnusedRowEntity) == 0u);

    // A member named like the entity isn't it.
    CHECK(lspTest::count(
              *lspTest::analysed("void f()\n{\n  for (auto [e, a] : "
                                 "registry->query<A>())\n    a.e = 1;\n}\n"),
              RuleId::UnusedRowEntity) == 1u);

    // Not unpacked, not a row, or not the row's shape.
    for (const std::string loop :
         {"  for (const sfs::Entity& e : registry->query<A>())\n",
          "  for (auto [e, a] : pairs)\n",
          "  for (auto [e, a, b] : registry->query<A>())\n",
          "  for (auto [e] : registry->query<sfs::Excluding<A>>())\n"})
      CHECK(lspTest::count(
                *lspTest::analysed("void f()\n{\n" + loop + "    go();\n}\n"),
                RuleId::UnusedRowEntity) == 0u);

    // Reported on the entity's name, so a comment beside or above hides it.
    const std::string loop = "  for (auto [e, a] : registry->query<A>())";
    const std::string body = "    a.n = 1;\n}\n";

    for (const std::string& hidden :
         {"void f()\n{\n" + loop + " // sfs-ignore(unused-row-entity)\n" + body,
          "void f()\n{\n  // sfs-ignore-next-line(unused-row-entity): the "
          "entity goes in a later change.\n" +
              loop + "\n" + body})
      CHECK(lspTest::count(
                *lspTest::analysed(hidden), RuleId::UnusedRowEntity) == 0u);
  }

  TEST("row-component-copy should read a copied component in place, and "
       "leave a written copy to the author")
  {
    // Only read: the fix reads it by const reference.
    const auto read =
        lspTest::analysed("void f()\n{\n"
                          "  for (Pos pos : registry->query<Pos>())\n"
                          "    total += pos.x * 2 + (pos.ready ? 1 : 0);\n}\n");
    const auto* found = lspTest::first(*read, RuleId::RowComponentCopy);
    CHECK(found && found->message ==
                       "This loop copies each Pos but only reads it. Read it "
                       "in place with const Pos&.");
    const auto readFixed = fixed(*read, RuleId::RowComponentCopy);
    CHECK(readFixed->text ==
          "void f()\n{\n"
          "  for (const Pos& pos : registry->query<Pos>())\n"
          "    total += pos.x * 2 + (pos.ready ? 1 : 0);\n}\n");
    // Then mutable-read makes the term const.
    CHECK(lspTest::count(*readFixed, RuleId::MutableRead) == 1u);
    CHECK(onlyFollowUps(*readFixed));
    // A const copy reads whatever it's passed to; a walk's rows convert too,
    // and a const term reads.
    const auto constant = lspTest::analysed(
        "void f(sfs::Entity root)\n{\n"
        "  for (const Leaf leaf : sfs::hierarchy::childrenOf<Leaf>(root))\n"
        "    show(leaf);\n"
        "  for (Leaf leaf : registry->query<const Leaf>())\n"
        "    total += leaf.size;\n}\n");
    CHECK(lspTest::count(*constant, RuleId::RowComponentCopy) == 2u);
    std::string text = constant->text;

    for (int i = 0; i < 2; ++i)
    {
      const auto now = lspTest::analysed(text);

      if (const auto* next = lspTest::first(*now, RuleId::RowComponentCopy))
        text = lspTest::applyEdits(text, next->fix);
    }

    CHECK(text ==
          "void f(sfs::Entity root)\n{\n"
          "  for (const Leaf& leaf : sfs::hierarchy::childrenOf<Leaf>(root))\n"
          "    show(leaf);\n"
          "  for (const Leaf& leaf : registry->query<const Leaf>())\n"
          "    total += leaf.size;\n}\n");

    // Written, maybe as scratch: reported without a fix; a const term's
    // written copy isn't reported, as its rows can't be written.
    for (const std::string body : {"    pos.x += 10;\n",
                                   "    ++pos.x;\n",
                                   "    pos.items.push_back(1);\n",
                                   "    take(std::move(pos));\n",
                                   "    bump(pos);\n",
                                   "    stream >> pos.x;\n",
                                   "    (ready ? pos : other).x = 1;\n"})
    {
      const auto written = lspTest::analysed(
          "void f()\n{\n  for (Pos pos : registry->query<Pos>())\n" + body +
          "}\n");
      const auto* copy = lspTest::first(*written, RuleId::RowComponentCopy);
      CHECK(copy && copy->fix.empty() &&
            copy->message ==
                "This loop copies each Pos, so changes to the copy don't "
                "reach the component. If the copy is scratch, keep it; "
                "otherwise use Pos&.");
      CHECK(
          lspTest::count(*lspTest::analysed("void f()\n{\n  for (Pos pos : "
                                            "registry->query<const Pos>())\n" +
                                            body + "}\n"),
                         RuleId::RowComponentCopy) == 0u);
    }

    // Not a copy of the row's component: a reference, the row itself (auto),
    // the entity, another type, a row of several components, or a vector of
    // the list's entities.
    for (const std::string loop :
         {"  for (Pos& pos : registry->query<Pos>())\n",
          "  for (auto pos : registry->query<Pos>())\n",
          "  for (sfs::Entity pos : registry->query<Pos>())\n",
          "  for (Other pos : registry->query<Pos>())\n",
          "  for (Pos pos : registry->query<Pos, Door>())\n",
          "  for (Pos pos : registry->query<sfs::Any<Pos, Door>>())\n",
          "  const std::vector<sfs::Entity>& list = registry->query<Pos>();\n"
          "  for (Pos pos : list)\n"})
      CHECK(lspTest::count(*lspTest::analysed("void f()\n{\n" + loop +
                                              "    total += pos.x;\n}\n"),
                           RuleId::RowComponentCopy) == 0u);
  }

  TEST("mutable-read should take a component or scene data that's only "
       "read as const")
  {
    const auto takes = [](const std::string& body)
    {
      return lspTest::analysed(
          "void f(sfs::Entity e, sfs::Registry* registry)\n{\n" + body + "}\n");
    };
    const auto fixedAll = [](std::string text)
    {
      for (int i = 0; i < 20; ++i)
      {
        const auto now = lspTest::analysed(text);
        const auto* next = lspTest::first(*now, RuleId::MutableRead);

        if (!next)
          break;

        text = lspTest::applyEdits(text, next->fix);
      }

      return text;
    };

    // A pointer variable only read: the lookup and its type become const.
    const auto held = takes("  Health* health = e.getComponent<Health>();\n"
                            "  if (!health || health->points <= 0.0f)\n"
                            "    return;\n"
                            "  total += health->points * 2;\n");
    const auto* found = lspTest::first(*held, RuleId::MutableRead);
    CHECK(found && found->message ==
                       "This only reads Health. Take it as const, "
                       "getComponent<const Health>(), so it's clear the code "
                       "doesn't change it.");
    CHECK(found && found->fixTitle == "Take Health as const");
    CHECK(
        fixed(*held, RuleId::MutableRead)
            ->text.find(
                "  const Health* health = e.getComponent<const Health>();\n") !=
        std::string::npos);

    // Each form, before and after.
    const std::pair<std::string, std::string> forms[] = {
        {"  auto* motion = e.getComponent<Motion>();\n"
         "  if (motion)\n    speed = motion->speed;\n",
         "  const auto* motion = e.getComponent<const Motion>();\n"
         "  if (motion)\n    speed = motion->speed;\n"},
        {"  auto score = registry->getComponent<Score>(e);\n"
         "  total = score ? score->value : 0;\n",
         "  auto score = registry->getComponent<const Score>(e);\n"
         "  total = score ? score->value : 0;\n"},
        {"  if (Health* health = e.getComponent<Health>())\n"
         "    total += health->points;\n",
         "  if (const Health* health = e.getComponent<const Health>())\n"
         "    total += health->points;\n"},
        {"  if (auto* health = e.getComponent<Health>(); health && "
         "health->points > 0)\n    ++alive;\n",
         "  if (const auto* health = e.getComponent<const Health>(); health && "
         "health->points > 0)\n    ++alive;\n"},
        {"  total += e.getComponent<Health>()->points;\n",
         "  total += e.getComponent<const Health>()->points;\n"},
        {"  const Health* health = e.getComponent<Health>();\n  "
         "show(health);\n",
         "  const Health* health = e.getComponent<const Health>();\n"
         "  show(health);\n"},
        {"  if (!sfs::expect(e.getComponent<Health>(), e))\n    return;\n",
         "  if (!sfs::expect(e.getComponent<const Health>(), e))\n    "
         "return;\n"},
        {"  const Health& health = *e.getComponent<Health>();\n  "
         "show(health);\n",
         "  const Health& health = *e.getComponent<const Health>();\n"
         "  show(health);\n"},
        {"  auto& health = *e.getComponent<Health>();\n"
         "  total += health.points;\n",
         "  auto& health = *e.getComponent<const Health>();\n"
         "  total += health.points;\n"},
        {"  for (const Item& item : e.getComponent<Bag>()->items)\n"
         "    show(item);\n"
         "  count = e.getComponent<Bag>()->items.size();\n",
         "  for (const Item& item : e.getComponent<const Bag>()->items)\n"
         "    show(item);\n"
         "  count = e.getComponent<const Bag>()->items.size();\n"},
        {"  total = std::max(e.getComponent<Health>()->points, 1.0f) + "
         "static_cast<int>(e.getComponent<Score>()->value);\n",
         "  total = std::max(e.getComponent<const Health>()->points, 1.0f) + "
         "static_cast<int>(e.getComponent<const Score>()->value);\n"},
        {"  const Clock& clock = scene().requireSceneData<Clock>();\n"
         "  Clock& now = registry->requireSceneData<Clock>();\n"
         "  auto& then = scene().requireSceneData<Clock>();\n"
         "  total = now.time + clock.time + then.time;\n",
         "  const Clock& clock = scene().requireSceneData<const Clock>();\n"
         "  const Clock& now = registry->requireSceneData<const Clock>();\n"
         "  const auto& then = scene().requireSceneData<const Clock>();\n"
         "  total = now.time + clock.time + then.time;\n"}};

    for (const auto& [before, after] : forms)
    {
      const std::string head = "void f(sfs::Entity e, sfs::Registry* "
                               "registry)\n{\n";
      CHECK(lspTest::count(*takes(before), RuleId::MutableRead) > 0u);
      const std::string result = fixedAll(head + before + "}\n");
      CHECK(result == head + after + "}\n");

      if (result != head + after + "}\n")
        std::printf("      got:\n%s\n", result.c_str());
    }

    const auto sceneData =
        takes("  total = scene().requireSceneData<Clock>().time;\n");
    const auto* clock = lspTest::first(*sceneData, RuleId::MutableRead);
    CHECK(clock && clock->message ==
                       "This only reads Clock. Take it as const, "
                       "requireSceneData<const Clock>(), so it's clear the "
                       "code doesn't change it.");

    // A value returned by copy or const reference reads it; by reference,
    // not.
    CHECK(lspTest::count(*lspTest::analysed(
                             "float pointsOf(sfs::Entity e)\n{\n"
                             "  return e.getComponent<Health>()->points;\n}\n"
                             "const Bag& bagOf(sfs::Entity e)\n{\n"
                             "  return *e.getComponent<Bag>();\n}\n"
                             "auto speedOf = [](sfs::Entity e)\n"
                             "{ return e.getComponent<Motion>()->speed; };\n"),
                         RuleId::MutableRead) == 3u);
    CHECK(lspTest::count(*lspTest::analysed(
                             "float& pointsOf(sfs::Entity e)\n{\n"
                             "  return e.getComponent<Health>()->points;\n}\n"
                             "Health* healthOf(sfs::Entity e)\n{\n"
                             "  Health* health = e.getComponent<Health>();\n"
                             "  return health;\n}\n"
                             "auto speedOf = [](sfs::Entity e) -> float&\n"
                             "{ return e.getComponent<Motion>()->speed; };\n"
                             "decltype(auto) bagOf(sfs::Entity e)\n{\n"
                             "  return (e.getComponent<Bag>()->items);\n}\n"),
                         RuleId::MutableRead) == 0u);

    // Anything that may write it, or that it can't see through, isn't
    // reported.
    for (const std::string body :
         {"  health->points = 1;\n",
          "  ++health->points;\n",
          "  health->points--;\n",
          "  health->points += 2;\n",
          "  heal(health);\n",
          "  heal(health->points);\n",
          "  heal(*health);\n",
          "  health->items.push_back(1);\n",
          "  health->items.clear();\n",
          "  float* at = &health->points;\n",
          "  auto& points = health->points;\n  points = 0;\n",
          "  float& points = health->points;\n  show(points);\n",
          "  auto hurt = [&] { health->points -= 1; };\n  hurt();\n",
          "  auto read = [health] { return health->points; };\n",
          "  if (hit)\n    health->points = 0;\n  else\n"
          "    total += health->points;\n",
          "  total += health->points;\n  health->points = 0;\n",
          "  Health* other = health;\n  other->points = 0;\n",
          "  auto other = health;\n  show(other);\n",
          "  health = registry->getComponent<Health>(e);\n",
          "  stream >> health->points;\n",
          "  health->stream << 1;\n",
          "  total += health->bonus[key];\n",
          "  LOG(health->points);\n",
          "  std::swap(health->points, spare);\n",
          "  (hit ? health->points : spare) = 1;\n",
          "  health->owner->points = 1;\n",
          "  Health copy = *health;\n  *health = copy;\n",
          "  total += health->total();\n",
          "  for (auto& item : health->items)\n    item = 0;\n",
          "  auto [a, b] = *health;\n  auto& [c, d] = *health;\n  c = 1;\n",
          "  if (auto points = health->points; points > 0)\n"
          "    health->points = 0;\n",
          "  std::span<float> all = health->values;\n",
          "  int Health::*member = &Health::points;\n"
          "  health->*member = 1;\n"})
    {
      const auto written =
          takes("  Health* health = e.getComponent<Health>();\n" + body);

      if (lspTest::count(*written, RuleId::MutableRead) != 0u)
        std::printf("      reported:\n%s\n", body.c_str());

      CHECK(lspTest::count(*written, RuleId::MutableRead) == 0u);
    }

    for (const std::string body :
         {"  e.getComponent<Health>()->points = 1;\n",
          "  e.getComponent<Health>()->items.push_back(1);\n",
          "  heal(e.getComponent<Health>());\n",
          "  Health& health = *e.getComponent<Health>();\n  show(health);\n",
          "  auto* a = e.getComponent<Health>(), *b = "
          "e.getComponent<Health>();\n",
          "  e.getComponent<const Health>()->points;\n",
          "  const Health* health = e.getComponent<Health>();\n"
          "  const_cast<Health*>(health)->points = 1;\n",
          "  Clock& clock = registry->requireSceneData<Clock>();\n"
          "  clock.time += 1;\n",
          "  scene().requireSceneData<Clock>().time = 0;\n",
          "  Clock copy = registry->requireSceneData<Clock>();\n"
          "  show(copy.time);\n",
          "  switch (mode)\n  {\n  case 0:\n"
          "    Health* health = e.getComponent<Health>();\n"
          "    show(health->points);\n  case 1:\n"
          "    health->points = 0;\n  }\n",
          "  void* raw = e.getComponent<Health>();\n"})
    {
      const auto written = takes(body);

      if (lspTest::count(*written, RuleId::MutableRead) != 0u)
        std::printf("      reported:\n%s\n", body.c_str());

      CHECK(lspTest::count(*written, RuleId::MutableRead) == 0u);
    }
  }

  TEST("mutable-read should take a query term the loop only reads as const")
  {
    const auto loop = [](const std::string& code)
    { return lspTest::analysed("void f()\n{\n" + code + "}\n"); };

    // Each term on its own: only the one the loop reads.
    const auto rows =
        loop("  for (auto [e, health, motion] : registry->query<Health, "
             "Motion>())\n    motion.speed += health.points;\n");
    CHECK(lspTest::count(*rows, RuleId::MutableRead) == 1u);
    const auto* found = lspTest::first(*rows, RuleId::MutableRead);
    CHECK(found && found->message ==
                       "This loop only reads Health. Take it as const Health "
                       "in the query, so it's clear the loop doesn't change "
                       "it.");
    CHECK(fixed(*rows, RuleId::MutableRead)->text ==
          "void f()\n{\n  for (auto [e, health, motion] : "
          "registry->query<const Health, Motion>())\n"
          "    motion.speed += health.points;\n}\n");

    // A relationship's term binds nothing, in an Any group too, so the
    // names after it are still the components'.
    const Project relationProject;
    const auto related = lspTest::analysed(
        "void f()\n{\n"
        "  for (auto [e, health] : registry->query<Mount, Health>())\n"
        "    total += health.points;\n"
        "  for (auto [e, health] : registry->query<sfs::Any<Mount, "
        "Health>>())\n    if (health)\n      health->points = 0;\n}\n",
        relationProject.root / "scripts/systems/StableSystem.cpp",
        &relationProject.index);
    CHECK(lspTest::count(*related, RuleId::MutableRead) == 1u);
    const auto* relatedFound = lspTest::first(*related, RuleId::MutableRead);
    CHECK(relatedFound &&
          relatedFound->message.starts_with("This loop only reads Health."));
    CHECK(lspTest::count(*related, RuleId::UnusedRowComponent) == 0u);

    const std::pair<std::string, std::string> forms[] = {
        {"  for (auto [health, motion] : registry->query<Health, "
         "Motion>().components())\n    motion.speed += health.points;\n",
         "  for (auto [health, motion] : registry->query<const Health, "
         "Motion>().components())\n    motion.speed += health.points;\n"},
        {"  for (Health& health : registry->query<Health>())\n"
         "    total += health.points;\n",
         "  for (const Health& health : registry->query<const Health>())\n"
         "    total += health.points;\n"},
        {"  for (const Health& health : scene().query<Health, "
         "sfs::Excluding<Dead>>())\n    show(health);\n",
         "  for (const Health& health : scene().query<const Health, "
         "sfs::Excluding<Dead>>())\n    show(health);\n"},
        {"  for (const auto& [e, health, shield, armour] : "
         "registry->query<Health, sfs::Any<Shield, Armour>>())\n  {\n"
         "    total += health.points + (shield ? shield->strength : 0);\n"
         "    if (armour)\n      armour->dents += 1;\n  }\n",
         "  for (const auto& [e, health, shield, armour] : "
         "registry->query<const Health, sfs::Any<const Shield, Armour>>())\n"
         "  {\n"
         "    total += health.points + (shield ? shield->strength : 0);\n"
         "    if (armour)\n      armour->dents += 1;\n  }\n"}};

    for (const auto& [before, after] : forms)
    {
      std::string text = "void f()\n{\n" + before + "}\n";

      for (int i = 0; i < 5; ++i)
      {
        const auto now = lspTest::analysed(text);

        if (const auto* next = lspTest::first(*now, RuleId::MutableRead))
          text = lspTest::applyEdits(text, next->fix);
      }

      CHECK(text == "void f()\n{\n" + after + "}\n");

      if (text != "void f()\n{\n" + after + "}\n")
        std::printf("      got:\n%s\n", text.c_str());
    }

    // A system's own typed list: its term becomes const, which matches what
    // it registered just the same.
    const auto system =
        lspTest::analysed("class Mover : public sfs::System\n{\n"
                          "  void create() override { "
                          "registerComponent<Health>(); }\n"
                          "  void update(double) override\n  {\n"
                          "    for (auto [e, health] : getEntities<Health>())\n"
                          "      total += health.points;\n  }\n};\n");
    CHECK(fixed(*system, RuleId::MutableRead)
              ->text.find("getEntities<const Health>()") != std::string::npos);

    // Written, passed on, or out of sight: not reported.
    for (const std::string code :
         {"  for (auto [e, health] : registry->query<Health>())\n"
          "    health.points = 0;\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "    ++health.points;\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "    heal(health);\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "    health = Health{};\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "    health.items.push_back(1);\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "  {\n    auto& points = health.points;\n    points = 1;\n  }\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "    later.push_back([&] { health.points = 0; });\n",
          "  for (auto [e, health] : registry->query<Health>())\n"
          "    if (hit)\n      health.points = 0;\n",
          "  for (auto [e, shield] : registry->query<sfs::Any<Shield>>())\n"
          "    if (shield)\n      shield->strength = 0;\n",
          "  for (auto [e, shield] : registry->query<sfs::Any<Shield>>())\n"
          "    show(shield);\n",
          "  for (Health health : registry->query<Health>())\n"
          "    total += health.points;\n",
          "  for (auto [e, health] : registry->query<const Health>())\n"
          "    total += health.points;\n",
          "  auto list = registry->query<Health>();\n"
          "  for (auto [e, health] : list)\n    total += health.points;\n",

          "  for (const sfs::Entity& e : registry->query<Health>())\n"
          "    show(e);\n"})
    {
      const auto written = loop(code);

      if (lspTest::count(*written, RuleId::MutableRead) != 0u)
        std::printf("      reported:\n%s\n", code.c_str());

      CHECK(lspTest::count(*written, RuleId::MutableRead) == 0u);
    }

    // Terms named through an alias aren't seen; in a project, a term it
    // doesn't know as a component may be an alias it can't see.
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "using Served = sfs::Query<Health>;\n"
                  "void f()\n{\n"
                  "  for (auto [e, health] : registry->query<Served>())\n"
                  "    total += health.points;\n}\n"),
              RuleId::MutableRead) == 0u);
    Project project;
    const std::string inProject =
        "void f()\n{\n"
        "  for (auto [e, health, unknown] : registry->query<Health, "
        "Unknown>())\n"
        "    total += health.points + unknown.points;\n}\n";
    const auto known = lspTest::analysed(
        inProject, project.root / "scripts/systems/F.cpp", &project.index);
    CHECK(lspTest::count(*known, RuleId::MutableRead) == 1u);
    const auto* health = lspTest::first(*known, RuleId::MutableRead);
    CHECK(health && health->message.find(" Health.") != std::string::npos);
  }

  TEST("mutable-read's fixes should compile against the engine's headers")
  {
    const std::string source =
        "#include \"engine/core/ecs/expect.h\"\n"
        "#include \"engine/core/ecs/queryView.h\"\n"
        "#include \"engine/core/ecs/registry.h\"\n"
        "#include <algorithm>\n"
        "struct Health { float points = 0; };\n"
        "struct Motion { float speed = 0; };\n"
        "struct Shield { float strength = 0; };\n"
        "struct Armour { int dents = 0; };\n"
        "struct [[sfs::scene_data]] Clock { double time = 0; };\n"
        "class Mover : public sfs::System\n{\n"
        "  using Entities = sfs::Query<Health, Motion>;\n"
        "  void create() override { registerComponent<Entities>(); }\n"
        "  void update(double) override\n  {\n"
        "    for (auto [e, health, motion] : getEntities<Health, Motion>())\n"
        "      motion.speed = health.points;\n"
        "    for (auto [health, shield, armour] : registry->query<Health, "
        "sfs::Any<Shield, Armour>>().components())\n    {\n"
        "      total += health.points + (shield ? shield->strength : 0.0f);\n"
        "      if (armour)\n        armour->dents += 1;\n    }\n"
        "    for (Health& health : registry->query<Health>())\n"
        "      total += std::max(health.points, 0.0f);\n  }\n"
        "  float total = 0;\n};\n"
        "float readAll(sfs::Entity e, sfs::Registry* registry)\n{\n"
        "  Health* health = e.getComponent<Health>();\n"
        "  if (!sfs::expect(health, e))\n    return 0;\n"
        "  auto* motion = registry->getComponent<Motion>(e);\n"
        "  auto shield = e.getComponent<Shield>();\n"
        "  float total = health->points + (motion ? motion->speed : 0.0f);\n"
        "  if (shield)\n    total += shield->strength;\n"
        "  Clock& clock = registry->requireSceneData<Clock>();\n"
        "  total += static_cast<float>(clock.time);\n"
        "  auto& armour = *e.getComponent<Armour>();\n"
        "  return total + static_cast<float>(armour.dents) + "
        "e.getComponent<Health>()->points;\n}\n";
    std::string text = source;
    int applied = 0;

    for (; applied < 30; ++applied)
    {
      const auto now = lspTest::analysed(text);
      const auto* next = lspTest::first(*now, RuleId::MutableRead);

      if (!next)
        break;

      text = lspTest::applyEdits(text, next->fix);
    }

    // Every lookup (six) and every term only read (four).
    CHECK(applied == 10);
    CHECK(text.find("getComponent<Health>") == std::string::npos);
    CHECK(text.find("query<const Health, sfs::Any<const Shield, Armour>>") !=
          std::string::npos);
    CHECK(text.find("getEntities<const Health, Motion>") != std::string::npos);
    CHECK(text.find("for (const Health& health : registry->query<const "
                    "Health>())") != std::string::npos);

    // The code compiles before and after, with the build's own compiler.
    CHECK(compilesWithEngine("mutableReadBefore.cpp", source));
    CHECK(compilesWithEngine("mutableReadAfter.cpp", text));
  }

  TEST("the term lints should read a With group's members as required "
       "components")
  {
    // A With member repeating a plain term goes, whichever comes first, so
    // the rows keep their bindings.
    for (const std::string& list :
         {std::string("A, sfs::With<A>"), std::string("sfs::With<A>, A")})
    {
      const auto twice =
          lspTest::analysed("void f()\n{\n  query<" + list + ">();\n}\n");
      CHECK(lspTest::count(*twice, RuleId::DuplicateTerm) == 1u);
      CHECK(fixed(*twice, RuleId::DuplicateTerm)->text ==
            "void f()\n{\n  query<A>();\n}\n");
    }

    const auto withs = lspTest::analysed(
        kQueryHead + "  query<B, With<A>, With<A, C>>();\n}\n");
    CHECK(lspTest::count(*withs, RuleId::DuplicateTerm) == 1u);
    CHECK(fixed(*withs, RuleId::DuplicateTerm)->text ==
          kQueryHead + "  query<B, With<A>, With<C>>();\n}\n");

    const auto nothing = lspTest::analysed(
        kQueryHead + "  query<With<A>, Excluding<A>>();\n}\n");
    CHECK(lspTest::count(*nothing, RuleId::MatchesNothing) == 1u);

    const auto always =
        lspTest::analysed(kQueryHead + "  query<Any<A, B>, With<A>>();\n}\n");
    CHECK(lspTest::count(*always, RuleId::AnyAlwaysMet) == 1u);
    CHECK(fixed(*always, RuleId::AnyAlwaysMet)->text ==
          kQueryHead + "  query<With<A>>();\n}\n");

    // Through an alias: reported where it's named, without a fix.
    const auto aliased =
        lspTest::analysed("using Served = sfs::Query<A, sfs::With<A>>;\n"
                          "void f() { registry->query<Served>(); }\n");
    CHECK(lspTest::count(*aliased, RuleId::DuplicateTerm) == 1u);
    CHECK(lspTest::first(*aliased, RuleId::DuplicateTerm)->fix.empty());

    // A game's own With isn't SFS's, and a With group alone is a filter, so
    // another library's query<...>() with one is read.
    CHECK(lspTest::analysed("void f() { query<A, With<A>>(); }")
              ->diagnostics.empty());
    CHECK(lspTest::count(
              *lspTest::analysed("void f() { lib.query<A, sfs::With<A>>(); }"),
              RuleId::DuplicateTerm) == 1u);
    CHECK(lspTest::analysed(kQueryHead +
                            "  query<A, With<B>, Any<C, D>, Excluding<E>>();\n"
                            "}\n")
              ->diagnostics.empty());
  }

  TEST("with-in-register should unwrap a With group written where nothing "
       "binds a row")
  {
    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  void create() override\n  {\n"
        "    registerComponent<sfs::With<Health>>();\n"
        "    registerComponent<sfs::With<Motion, const Shield>>();\n"
        "    registerComponent<sfs::Query<Armour, sfs::With<Hit>>>();\n"
        "    observe<Health, sfs::With<Motion, Shield>>([](const "
        "sfs::Entity&) {});\n  }\n};\n");
    CHECK(lspTest::count(*doc, RuleId::WithInRegister) == 4u);
    const auto* found = lspTest::first(*doc, RuleId::WithInRegister);
    CHECK(found && found->message ==
                       "Registering binds no row, so sfs::With<Health> here "
                       "is just Health. Write the component without the "
                       "group.");
    CHECK(found && found->fixTitle == "Write Health without the group");
    CHECK(fixedAll(doc->text, RuleId::WithInRegister) ==
          "class Mover : public sfs::System\n{\n"
          "  void create() override\n  {\n"
          "    registerComponent<Health>();\n"
          "    registerComponent<Motion>();\n"
          "    registerComponent<const Shield>();\n"
          "    registerComponent<sfs::Query<Armour, Hit>>();\n"
          "    observe<Health, Motion, Shield>([](const sfs::Entity&) {});\n"
          "  }\n};\n");

    // Observing says so; spelled as the file spells it.
    const auto observed = lspTest::analysed(
        kQueryHead +
        "  registry->observe<With<A>>([](const Entity&) {});\n}\n");
    CHECK(lspTest::count(*observed, RuleId::WithInRegister) == 1u);
    CHECK(lspTest::first(*observed, RuleId::WithInRegister)
              ->message.starts_with("Observing binds no row, so With<A> "));

    // A With in a named list the system registers and goes through is what
    // it's for; a query binds rows.
    for (const std::string code :
         {"class Mover : public sfs::System\n{\n"
          "  using Entities = sfs::Query<Health, sfs::With<Motion>>;\n"
          "  void create() override { registerComponent<Entities>(); "
          "observe<Entities>([](const sfs::Entity&) {}); }\n"
          "  void update(double) override\n  {\n"
          "    for (auto [e, health] : getEntities<Entities>())\n"
          "      take(e, health);\n  }\n};\n",
          "void f() { take(registry->query<Health, sfs::With<Motion>>()); }\n",
          "void f() { registerComponent<With<A>>(); }\n",
          "template <typename... Ts>\nvoid f() { "
          "registerComponent<sfs::With<Ts...>>(); }\n"})
      CHECK(lspTest::count(*lspTest::analysed(code), RuleId::WithInRegister) ==
            0u);

    // A call that isn't its own statement keeps a group of several.
    const auto inline_ = lspTest::analysed(
        "void f() { if (ok) registerComponent<sfs::With<A, B>>(), go(); }\n");
    CHECK(lspTest::count(*inline_, RuleId::WithInRegister) == 1u);
    CHECK(lspTest::first(*inline_, RuleId::WithInRegister)->fix.empty());
  }

  TEST("unused-row-component should require a component the loop never uses "
       "with With, and drop its binding")
  {
    const auto loop = [](const std::string& code)
    { return lspTest::analysed("void f()\n{\n" + code + "}\n"); };
    const auto fixedLoop = [&](const std::string& code)
    {
      return fixedAll(
          "void f()\n{\n" + code + "}\n", RuleId::UnusedRowComponent);
    };

    const auto rows = loop("  for (auto [e, health, transform] : "
                           "registry->query<Health, Transform>())\n"
                           "    hurt(e, health);\n");
    CHECK(lspTest::count(*rows, RuleId::UnusedRowComponent) == 1u);
    const auto* found = lspTest::first(*rows, RuleId::UnusedRowComponent);
    CHECK(found && found->message ==
                       "This loop never uses Transform; it only needs "
                       "entities to have it. Require it with "
                       "sfs::With<Transform> and drop the binding.");
    CHECK(found && found->fixTitle == "Require Transform with sfs::With");
    // On the name, which fades.
    CHECK(found && found->range.startRow == 2u &&
          found->range.startColumn == 24u);
    CHECK(lspTest::count(*rows, RuleId::MutableRead) == 0u);

    const std::pair<std::string, std::string> forms[] = {
        // The entity form keeps the rest.
        {"  for (auto [e, health, transform] : registry->query<Health, "
         "Transform>())\n    hurt(e, health);\n",
         "  for (auto [e, health] : registry->query<Health, "
         "sfs::With<Transform>>())\n    hurt(e, health);\n"},
        // Into the list's With group; const goes.
        {"  for (const auto& [e, health, transform] : registry->query<Health, "
         "sfs::With<Alive>, const Transform>())\n    hurt(e, health);\n",
         "  for (const auto& [e, health] : registry->query<Health, "
         "sfs::With<Alive, Transform>>())\n    hurt(e, health);\n"},
        {"  for (auto [e, transform, health] : registry->query<const "
         "Transform, sfs::With<Alive >, Health>())\n    hurt(e, health);\n",
         "  for (auto [e, health] : registry->query<sfs::With<Alive, "
         "Transform >, Health>())\n    hurt(e, health);\n"},
        // components(): one required component left binds alone.
        {"  for (auto [health, transform] : registry->query<Health, "
         "Transform>().components())\n    heal(health);\n",
         "  for (Health& health : registry->query<Health, "
         "sfs::With<Transform>>())\n    heal(health);\n"},
        {"  for (auto [health, transform] : registry->query<const Health, "
         "Transform>().components())\n    heal(health);\n",
         "  for (const Health& health : registry->query<const Health, "
         "sfs::With<Transform>>())\n    heal(health);\n"},
        // An Any member left keeps components().
        {"  for (auto [transform, shield, armour] : registry->query<Transform, "
         "sfs::Any<Shield, Armour>>().components())\n    guard(shield, "
         "armour);\n",
         "  for (auto [shield, armour] : registry->query<sfs::With<Transform>, "
         "sfs::Any<Shield, Armour>>().components())\n    guard(shield, "
         "armour);\n"},
        // Left with the entity: the loop goes through entities.
        {"  for (auto [e, transform] : registry->query<Transform, "
         "sfs::Excluding<Dead>>())\n    kill(e);\n",
         "  for (const sfs::Entity& e : registry->query<sfs::With<Transform>, "
         "sfs::Excluding<Dead>>())\n    kill(e);\n"},
        // Several, a pass each, into one group.
        {"  for (auto [e, a, b, c] : registry->query<A, B, C>())\n"
         "    use(e, b);\n",
         "  for (auto [e, b] : registry->query<sfs::With<A, C>, B>())\n"
         "    use(e, b);\n"},
        {"  for (auto [a, b, c] : registry->query<A, B, C>().components())\n"
         "    use(b);\n",
         "  for (B& b : registry->query<sfs::With<A, C>, B>())\n"
         "    use(b);\n"}};

    for (const auto& [before, after] : forms)
    {
      const std::string text = fixedLoop(before);
      CHECK(text == "void f()\n{\n" + after + "}\n");

      if (text != "void f()\n{\n" + after + "}\n")
        std::printf("      got:\n%s\n", text.c_str());
    }

    // Spelled as the file spells SFS's groups.
    CHECK(fixedAll(kQueryHead + "  for (auto [e, a, b] : registry->query<A, "
                                "B>())\n    use(e, a);\n}\n",
                   RuleId::UnusedRowComponent) ==
          kQueryHead + "  for (auto [e, a] : registry->query<A, With<B>>())\n"
                       "    use(e, a);\n}\n");
    CHECK(fixedAll(kQueryHead + "  for (auto [e, b] : registry->query<B>())\n"
                                "    use(e);\n}\n",
                   RuleId::UnusedRowComponent) ==
          kQueryHead + "  for (const Entity& e : registry->query<With<B>>())\n"
                       "    use(e);\n}\n");
    CHECK(fixedAll(kQueryHead +
                       "  for (auto [e, b] : registry->query<B>())\n"
                       "    use(e);\n  query<sfs::Excluding<C>>();\n}\n",
                   RuleId::UnusedRowComponent)
              .find("for (const sfs::Entity& e : "
                    "registry->query<sfs::With<B>>())") != std::string::npos);
    CHECK(fixedAll("namespace sfs\n{\nvoid f()\n{\n  for (auto [e, a, b] : "
                   "registry->query<A, B>())\n    use(e, a);\n}\n}\n",
                   RuleId::UnusedRowComponent)
              .find("[e, a] : registry->query<A, With<B>>()") !=
          std::string::npos);

    // A system's typed list.
    CHECK(fixedAll("class Mover : public sfs::System\n{\n"
                   "  void create() override { registerComponent<Health>(); "
                   "registerComponent<Motion>(); }\n"
                   "  void update(double) override\n  {\n"
                   "    for (auto [e, health, motion] : getEntities<Health, "
                   "Motion>())\n      hurt(e, health);\n  }\n};\n",
                   RuleId::UnusedRowComponent)
              .find("for (auto [e, health] : getEntities<Health, "
                    "sfs::With<Motion>>())") != std::string::npos);

    // In a Query list written in the loop: reported without a fix.
    const auto nested = loop("  for (auto [e, a, b] : registry->query<A, "
                             "sfs::Query<B, sfs::Excluding<C>>>())\n"
                             "    use(e, a);\n");
    CHECK(lspTest::count(*nested, RuleId::UnusedRowComponent) == 1u);
    CHECK(lspTest::first(*nested, RuleId::UnusedRowComponent)->fix.empty());

    // Used in any way, out of sight, or not this rule's: not reported.
    for (const std::string code :
         {"  for (auto [e, a, b] : registry->query<A, B>())\n"
          "    use(e, a, b);\n",
          "  for (auto [e, a, b] : registry->query<A, B>())\n"
          "    later([&] { use(e, a.n, b.n); });\n",
          "  for (auto [e, a, b] : registry->query<A, B>())\n"
          "    LOG_INFO(e, a, sizeof(b));\n",
          "  for (auto [e, a, b] : registry->query<A, B>())\n"
          "  {\n#define READ_B b.n\n    use(e, a, READ_B);\n  }\n",
          "  for (auto [e, a, b] : registry->query<A, B>())\n"
          "    use(e, a, e.getComponent<B>());\n",
          // Any members are pointers, and a different filter.
          "  for (auto [e, a, b, c] : registry->query<A, sfs::Any<B, C>>())\n"
          "    use(e, a);\n",
          // Nothing used at all: unused-row-entity's, or a loop that doesn't
          // need the row.
          "  for (auto [e, a] : registry->query<A>())\n    ++count;\n",
          "  for (auto [a, b] : registry->query<A, B>().components())\n"
          "    ++count;\n",
          "  for (A& a : registry->query<A>())\n    ++count;\n",
          // Through an alias, a list in a variable, a walk.
          "  for (auto [e, a, b] : registry->query<Served>())\n"
          "    use(e, a);\n",
          "  const auto list = registry->query<A, B>();\n"
          "  for (auto [e, a, b] : list)\n    use(e, a);\n",
          "  for (auto [e, a, b] : sfs::hierarchy::childrenOf<A, B>(root))\n"
          "    use(e, a);\n"})
    {
      const auto shown = loop("  using Served = sfs::Query<A, B>;\n" + code);

      if (lspTest::count(*shown, RuleId::UnusedRowComponent) != 0u)
        std::printf("      reported:\n%s\n", code.c_str());

      CHECK(lspTest::count(*shown, RuleId::UnusedRowComponent) == 0u);
    }

    // In a project, a term it doesn't know as a component may be an alias.
    Project project;
    const auto unknown = lspTest::analysed(
        "void f()\n{\n  for (auto [e, health, unknown] : "
        "registry->query<Health, Unknown>())\n    use(e);\n}\n",
        project.root / "scripts/systems/F.cpp",
        &project.index);
    CHECK(lspTest::count(*unknown, RuleId::UnusedRowComponent) == 1u);
  }

  TEST("unused-row-component, unused-row-entity, mutable-read and row-lookup "
       "should agree on a row, fixed in any order")
  {
    const std::string loop = "void f()\n{\n"
                             "  for (auto [e, health, motion, shield] : "
                             "registry->query<Health, Motion, Shield>())\n"
                             "    total += health.points + shield.strength;\n"
                             "}\n";
    const std::string done = "void f()\n{\n"
                             "  for (auto [health, shield] : "
                             "registry->query<const Health, "
                             "sfs::With<Motion>, const "
                             "Shield>().components())\n"
                             "    total += health.points + shield.strength;\n"
                             "}\n";
    const RuleId rules[] = {RuleId::UnusedRowComponent,
                            RuleId::UnusedRowEntity,
                            RuleId::MutableRead};
    int orders = 0;

    for (const RuleId first : rules)
      for (const RuleId second : rules)
        for (const RuleId third : rules)
        {
          if (first == second || second == third || first == third)
            continue;

          const std::string text =
              fixedAll(fixedAll(fixedAll(loop, first), second), third);
          ++orders;
          CHECK(text == done);

          if (text != done)
            std::printf("      got:\n%s\n", text.c_str());
        }

    CHECK(orders == 6);

    // A With member the loop looks up leaves its group to be bound.
    CHECK(fixed(*lspTest::analysed("void f()\n{\n  for (const sfs::Entity& e : "
                                   "registry->query<A, sfs::With<B, C>>())\n"
                                   "    e.getComponent<B>()->n = 1;\n}\n"),
                RuleId::RowLookup)
              ->text == "void f()\n{\n  for (auto [a, b] : registry->query<A, "
                        "sfs::With<C>, B>().components())\n"
                        "    b.n = 1;\n}\n");
  }

  TEST("unused-row-component's and with-in-register's fixes should compile "
       "against the engine's headers")
  {
    const std::string source =
        "#include \"engine/core/ecs/queryView.h\"\n"
        "#include \"engine/core/ecs/registry.h\"\n"
        "struct Health { float points = 0; };\n"
        "struct Motion { float speed = 0; };\n"
        "struct Shield { float strength = 0; };\n"
        "struct Armour { int dents = 0; };\n"
        "struct Enemy {};\n"
        "struct Dead {};\n"
        "class Mover : public sfs::System\n{\n"
        "  using Entities = sfs::Query<Health, sfs::With<Enemy>>;\n"
        "  void create() override\n  {\n"
        "    registerComponent<sfs::With<Health>>();\n"
        "    registerComponent<sfs::With<Motion, Enemy>>();\n"
        "    registerComponent<sfs::Query<Shield, sfs::With<Armour>>>();\n"
        "    observe<Health, sfs::With<Motion>>([](const sfs::Entity&) {});\n"
        "  }\n"
        "  void update(double) override\n  {\n"
        "    for (auto [e, health, motion] : getEntities<Health, Motion>())\n"
        "      total += health.points + static_cast<float>(e.getId());\n"
        "    for (auto [health, motion, shield, armour] : "
        "registry->query<Health, Motion, sfs::Any<Shield, Armour>>()"
        ".components())\n"
        "      total += health.points + (shield ? shield->strength : 0.0f) + "
        "(armour ? 1.0f : 0.0f);\n"
        "    for (auto [health, enemy] : registry->query<Health, "
        "Enemy>().components())\n"
        "      total += health.points;\n"
        "    for (auto [e, motion] : registry->query<Motion, "
        "sfs::Excluding<Dead>>())\n"
        "      total += static_cast<float>(e.getId());\n"
        "    for (auto [e, health, motion, shield] : registry->query<Health, "
        "Motion, sfs::With<Enemy>, Shield>())\n"
        "      total += static_cast<float>(e.getId()) + motion.speed;\n"
        "  }\n"
        "  float total = 0;\n};\n";
    std::string text = source;

    for (const RuleId rule : {RuleId::UnusedRowComponent,
                              RuleId::WithInRegister,
                              RuleId::MutableRead})
      text = fixedAll(text, rule, 30);

    const auto after = lspTest::analysed(text);
    CHECK(lspTest::count(*after, RuleId::UnusedRowComponent) == 0u);
    CHECK(lspTest::count(*after, RuleId::WithInRegister) == 0u);
    CHECK(text.find("registerComponent<Motion>();\n"
                    "    registerComponent<Enemy>();") != std::string::npos);
    CHECK(text.find("getEntities<const Health, sfs::With<Motion>>()") !=
          std::string::npos);
    CHECK(text.find("for (const Health& health : registry->query<const "
                    "Health, sfs::With<Enemy>>())") != std::string::npos);
    CHECK(text.find("for (const sfs::Entity& e : registry->query<"
                    "sfs::With<Motion>, sfs::Excluding<Dead>>())") !=
          std::string::npos);
    CHECK(text.find("registry->query<const Motion, sfs::With<Enemy, Health, "
                    "Shield>>()") != std::string::npos);
    CHECK(compilesWithEngine("withBefore.cpp", source));
    CHECK(compilesWithEngine("withAfter.cpp", text));

    if (text == source)
      std::printf("      nothing fixed\n");
  }

  TEST("filter-in-loop and row-lookup should follow helpers that return a "
       "query")
  {
    const auto doc =
        lspTest::analysed("class S : public sfs::System\n{\n"
                          "  const std::vector<sfs::Entity>& vehicles();\n"
                          "  const std::vector<sfs::Entity>& tools() { return "
                          "registry->query<Tool>(); }\n"
                          "  void update(double) override;\n};\n"
                          "const std::vector<sfs::Entity>& S::vehicles()\n{\n"
                          "  return registry->query<A, B>();\n}\n"
                          "void S::update(double)\n{\n"
                          "  for (const sfs::Entity& v : vehicles())\n"
                          "    if (Ticket* ticket = v.getComponent<Ticket>())\n"
                          "      ticket->x = 1;\n"
                          "  for (const sfs::Entity& v : this->tools())\n"
                          "    v.getComponent<Tool>()->x = 1;\n}\n");
    CHECK(lspTest::count(*doc, RuleId::FilterInLoop) == 1u);
    CHECK(lspTest::count(*doc, RuleId::RowLookup) == 1u);

    for (const auto& d : doc->diagnostics)
      CHECK(d.fix.empty());

    // A free helper, outside any class.
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "const std::vector<sfs::Entity>& parts()\n{\n"
                  "  return registry->query<Part>();\n}\nvoid f()\n{\n"
                  "  for (const sfs::Entity& p : parts())\n"
                  "    if (p.hasComponent<Tag>())\n      count(p);\n}\n"),
              RuleId::FilterInLoop) == 1u);
    // Not a helper's query: a filtered or copied list, more than a return,
    // parameters, a free function the class may hide with its own.
    const auto others = lspTest::analysed(
        "const std::vector<sfs::Entity>& near() { return "
        "registry->query<A>(); }\n"
        "class S : public sfs::System\n{\n"
        "  std::vector<sfs::Entity> runs() { return "
        "listed(registry->query<A>()); }\n"
        "  std::vector<sfs::Entity> copy() { return registry->query<A>(); }\n"
        "  const std::vector<sfs::Entity>& logged()\n  {\n"
        "    log();\n    return registry->query<A>();\n  }\n"
        "  const std::vector<sfs::Entity>& some(int) { return "
        "registry->query<A>(); }\n"
        "  void update(double) override\n  {\n"
        "    for (const sfs::Entity& e : runs())\n"
        "      if (e.hasComponent<Tag>())\n        count(e);\n"
        "    for (const sfs::Entity& e : copy())\n"
        "      if (e.hasComponent<Tag>())\n        count(e);\n"
        "    for (const sfs::Entity& e : logged())\n"
        "      if (e.hasComponent<Tag>())\n        count(e);\n"
        "    for (const sfs::Entity& e : some())\n"
        "      if (e.hasComponent<Tag>())\n        count(e);\n"
        "    for (const sfs::Entity& e : near())\n"
        "      if (e.hasComponent<Tag>())\n        count(e);\n  }\n"
        "  const std::vector<sfs::Entity>& near();\n};\n");
    CHECK(lspTest::count(*others, RuleId::FilterInLoop) == 0u);
  }

  TEST("filter-in-loop should flag walks of every entity, and loops that "
       "skip with continue")
  {
    // entities(): the one-if form, components as && operands (negated ones
    // aren't a filter it suggests).
    const auto every = lspTest::analysed(
        "void f(sfs::Entity player)\n{\n"
        "  for (const sfs::Entity& part : registry->entities())\n"
        "    if (part != player && part.hasComponent<sfs::NameComponent>() "
        "&&\n        part.hasComponent<sfs::TransformComponent>() &&\n"
        "        !part.hasComponent<Pickup>())\n"
        "      parts.push_back(part);\n"
        "  for (const sfs::Entity& mesh : scene().entities())\n"
        "    if (mesh.hasComponent<sfs::MeshRendererComponent>() && mesh == "
        "player)\n      glass.push_back(mesh);\n}\n");
    CHECK(lspTest::count(*every, RuleId::FilterInLoop) == 2u);
    const auto* found = lspTest::first(*every, RuleId::FilterInLoop);
    CHECK(found && found->fix.empty() &&
          found->message ==
              "This loop goes through every entity and skips those without a "
              "sfs::NameComponent or a sfs::TransformComponent. Go through a "
              "query that lists sfs::NameComponent and sfs::TransformComponent "
              "instead; a query leaves out entities created this frame and "
              "not yet added, so check the loop doesn't need those.");

    // Lookups, then `if (...) continue;`: over every entity and over a query.
    const auto skipping = lspTest::analysed(
        "void f(sfs::Entity machine)\n{\n"
        "  for (const sfs::Entity& part : registry->entities())\n  {\n"
        "    if (!part.hasComponent<Name>() || "
        "!part.hasComponent<Transform>())\n      continue;\n"
        "    use(part);\n  }\n"
        "  for (const sfs::Entity& part : registry->query<A>())\n  {\n"
        "    const Name* named = part.getComponent<Name>();\n"
        "    if (!named || part.getComponent<Transform>() == nullptr ||\n"
        "        !owns(machine, part))\n    {\n      continue;\n    }\n"
        "    use(named->name);\n  }\n}\n");
    CHECK(lspTest::count(*skipping, RuleId::FilterInLoop) == 2u);
    bool queryMessage = false;

    for (const auto& d : skipping->diagnostics)
      queryMessage =
          queryMessage ||
          (d.fix.empty() &&
           d.message == "This loop goes through every entity in the query and "
                        "skips those without a Name or a Transform. Add Name "
                        "and Transform to the query so it only visits the "
                        "entities that have them.");

    CHECK(queryMessage);

    // Not a filter: something before the test, a return or break instead of
    // continue, skipping those that have it, a component the query names, or
    // the test with an else.
    const auto others = lspTest::analysed(
        "void f()\n{\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    ++seen;\n    if (!e.hasComponent<Name>())\n      continue;\n"
        "    use(e);\n  }\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    if (!e.hasComponent<Name>())\n      return;\n    use(e);\n  }\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    if (!e.hasComponent<Name>())\n      break;\n    use(e);\n  }\n"
        "  for (const sfs::Entity& e : registry->entities())\n  {\n"
        "    if (e.hasComponent<Hidden>())\n      continue;\n    use(e);\n  }\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    const A* a = e.getComponent<A>();\n    if (!a)\n      continue;\n"
        "    use(a);\n  }\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    if (!e.hasComponent<Name>())\n      continue;\n"
        "    else\n      use(e);\n  }\n}\n");
    CHECK(lspTest::count(*others, RuleId::FilterInLoop) == 0u);
  }

  TEST("row-lookup and filter-in-loop should read typed hierarchy walks as "
       "a query's rows")
  {
    const auto lookup = lspTest::analysed(
        "void f(sfs::Entity root)\n{\n"
        "  for (const sfs::Entity& c : sfs::hierarchy::childrenOf<A>(root))\n"
        "    c.getComponent<A>()->x = 1;\n}\n");
    CHECK(fixed(*lookup, RuleId::RowLookup)->text ==
          "void f(sfs::Entity root)\n{\n"
          "  for (A& a : sfs::hierarchy::childrenOf<A>(root))\n"
          "    a.x = 1;\n}\n");
    const auto filter = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n"
        "  for (auto [part, named] : sfs::hierarchy::descendants<Name>(e))\n"
        "    if (Tag* tag = part.getComponent<Tag>())\n      tag->n = 1;\n}\n");
    const auto* found = lspTest::first(*filter, RuleId::FilterInLoop);
    CHECK(found && found->message ==
                       "This loop goes through every entity in the walk and "
                       "skips those without a Tag. Add Tag to the walk's terms "
                       "so it only visits the entities that have one.");
    CHECK(fixed(*filter, RuleId::FilterInLoop)->text ==
          "void f(sfs::Entity e)\n{\n"
          "  for (auto [named, tag] : sfs::hierarchy::descendants<Name, "
          "Tag>(e).components())\n    tag.n = 1;\n}\n");
    // A negated test isn't a filter it suggests; an untyped walk isn't rows.
    CHECK(
        lspTest::count(*lspTest::analysed(
                           "void f(sfs::Entity e)\n{\n"
                           "  for (auto [part, named, transform] : "
                           "sfs::hierarchy::descendants<sfs::NameComponent, "
                           "sfs::TransformComponent>(e))\n"
                           "    if (!part.hasComponent<X>() && named.ok)\n"
                           "      use(part);\n"
                           "  for (const sfs::Entity& c : "
                           "sfs::hierarchy::childrenOf(e))\n"
                           "    if (c.hasComponent<X>())\n      use(c);\n}\n"),
                       RuleId::FilterInLoop) == 0u);
  }

  TEST("filter-in-loop should read a typed system list as its registration")
  {
    // Every entity of the system has B: no filter, but B is in the row.
    const auto doc = lspTest::analysed(
        "class S : public sfs::System\n{\n"
        "  void create() override\n  {\n    registerComponent<A>();\n"
        "    registerComponent<B>();\n  }\n"
        "  void update(double) override\n  {\n"
        "    for (auto [e, a] : getEntities<A>())\n"
        "      if (B* b = e.getComponent<B>())\n        b->x = a.x;\n"
        "    for (const sfs::Entity& e : getEntities<A>())\n"
        "      e.getComponent<B>()->x = 1;\n  }\n};\n");
    CHECK(lspTest::count(*doc, RuleId::FilterInLoop) == 0u);
    CHECK(lspTest::count(*doc, RuleId::RowLookup) == 1u);
    CHECK(fixed(*doc, RuleId::RowLookup)
              ->text.find("    for (auto [a, b] : getEntities<A, "
                          "B>().components())\n      b.x = 1;\n") !=
          std::string::npos);
    // A typed list whose system can't be read may have more: not reported.
    CHECK(lspTest::count(
              *lspTest::analysed(
                  "void Elsewhere::update(double)\n{\n"
                  "  for (const sfs::Entity& e : getEntities<A>())\n"
                  "    if (e.hasComponent<B>())\n      count(e);\n}\n"),
              RuleId::FilterInLoop) == 0u);
  }

  TEST("filter-in-loop should leave lookups where a component being removed "
       "is still found")
  {
    const auto doc = lspTest::analysed(
        "class S : public sfs::System\n{\n"
        "  void create() override\n  {\n    registerComponent<A>();\n"
        "    observe<Leaf, sfs::Excluding<Hidden>>(\n"
        "        [this](const sfs::Entity&)\n        {\n"
        "          for (const sfs::Entity& e : registry->query<A>())\n"
        "            if (Hidden* hidden = e.getComponent<Hidden>())\n"
        "              hidden->n = 1;\n        },\n"
        "        [](const sfs::Entity&) {});\n  }\n"
        "  void onEntityRemoved(sfs::Entity) override\n  {\n"
        "    for (const sfs::Entity& e : registry->query<A>())\n"
        "      if (Door* door = e.getComponent<Door>())\n"
        "        door->n = 1;\n"
        "    for (const sfs::Entity& e : registry->query<A>())\n"
        "      if (e.hasComponent<Tag>())\n        count(e);\n  }\n};\n");
    // Only the hasComponent test, which reads the component's bit.
    CHECK(lspTest::count(*doc, RuleId::FilterInLoop) == 1u);
    const auto* found = lspTest::first(*doc, RuleId::FilterInLoop);
    CHECK(found && found->message.find("without a Tag") != std::string::npos &&
          !found->fix.empty());
  }

  TEST("filter-in-loop and row-lookup should read only lists that are a "
       "query's rows")
  {
    // A copy, a view assigned again, two declarators, a view passed on:
    // not the query's rows.
    const auto copies = lspTest::analysed(
        "void f(sfs::Entity x)\n{\n"
        "  std::vector<sfs::Entity> list = registry->query<A>();\n"
        "  list.push_back(x);\n"
        "  for (const sfs::Entity& e : list)\n"
        "    if (e.hasComponent<Tag>())\n      count(e);\n"
        "  auto view = registry->query<A>();\n"
        "  view = registry->query<B>();\n"
        "  for (const sfs::Entity& e : view)\n"
        "    e.getComponent<A>()->x = 1;\n"
        "  auto one = registry->query<A>(), two = registry->query<B>();\n"
        "  for (const sfs::Entity& e : two)\n"
        "    e.getComponent<A>()->x = 1;\n"
        "  auto passed = registry->query<A>();\n  reset(passed);\n"
        "  for (const sfs::Entity& e : passed)\n"
        "    e.getComponent<A>()->x = 1;\n}\n");
    CHECK(lspTest::count(*copies, RuleId::FilterInLoop) == 0u);
    CHECK(lspTest::count(*copies, RuleId::RowLookup) == 0u);
    // A const view and a view never changed are, and the list being shared
    // is advised against changing.
    const auto views =
        lspTest::analysed("void f()\n{\n"
                          "  const auto& list = registry->query<A>();\n"
                          "  for (const sfs::Entity& e : list)\n"
                          "    if (e.hasComponent<Tag>())\n      count(e);\n"
                          "  auto view = registry->query<A>();\n"
                          "  for (const sfs::Entity& e : view)\n"
                          "    e.getComponent<A>()->x = 1;\n}\n");
    const auto* shared = lspTest::first(*views, RuleId::FilterInLoop);
    CHECK(shared && shared->fix.empty() &&
          shared->message ==
              "This loop goes through every entity in the query and skips "
              "those without a Tag. Go through a query that also lists Tag so "
              "it only visits the entities that have one.");
    CHECK(lspTest::count(*views, RuleId::RowLookup) == 1u);
    // entities() of a name ending in registry or scene, not merely holding it.
    const auto receivers = lspTest::analysed(
        "void f()\n{\n"
        "  for (const sfs::Entity& e : sceneQuery.entities())\n"
        "    if (e.hasComponent<Tag>())\n      count(e);\n"
        "  for (const sfs::Entity& e : registryView.entities())\n"
        "    if (e.hasComponent<Tag>())\n      count(e);\n"
        "  for (const sfs::Entity& e : m_Registry.entities())\n"
        "    if (e.hasComponent<Tag>())\n      count(e);\n}\n");
    CHECK(lspTest::count(*receivers, RuleId::FilterInLoop) == 1u);
  }

  TEST("filter-in-loop's fix should keep what it can't rewrite exactly, or "
       "give none")
  {
    // An empty term list gains the term alone.
    const auto empty = lspTest::analysed(
        "void f()\n{\n  for (const sfs::Entity& e : registry->query<>())\n"
        "    if (e.hasComponent<Tag>())\n      count(e);\n}\n");
    CHECK(fixed(*empty, RuleId::FilterInLoop)->text ==
          "void f()\n{\n  for (const sfs::Entity& e : registry->query<Tag>())\n"
          "    count(e);\n}\n");
    // A range-for's init-statement stays, here and in row-lookup's fix.
    const auto init = lspTest::analysed(
        "void f()\n{\n"
        "  for (int n = 0; const sfs::Entity& e : registry->query<A>())\n"
        "    if (Tag* tag = e.getComponent<Tag>())\n      tag->n = n;\n"
        "  for (int n = 0; const sfs::Entity& e : registry->query<A>())\n"
        "    e.getComponent<A>()->n = n;\n}\n");
    CHECK(fixed(*init, RuleId::FilterInLoop)
              ->text.find("  for (int n = 0; auto [a, tag] : "
                          "registry->query<A, Tag>().components())\n    "
                          "tag.n = n;\n") != std::string::npos);
    CHECK(fixed(*init, RuleId::RowLookup)
              ->text.find("  for (int n = 0; A& a : "
                          "registry->query<A>())\n    a.n = n;\n") !=
          std::string::npos);
    // Re-indenting would change a raw string or a continued line: no fix.
    const auto verbatim = lspTest::analysed(
        "void f()\n{\n  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (e.hasComponent<Tag>())\n"
        "      show(R\"(line one\n      line two)\");\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (e.hasComponent<Tag>())\n"
        "      show(\"one \\\n      two\");\n}\n");
    CHECK(lspTest::count(*verbatim, RuleId::FilterInLoop) == 2u);

    for (const auto& d : verbatim->diagnostics)
      if (d.rule == RuleId::FilterInLoop)
        CHECK(d.fix.empty());
  }

  TEST("filter-in-loop should leave tests that come after something with an "
       "effect")
  {
    const auto doc = lspTest::analysed(
        "void f()\n{\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (counter++ < 5 && e.hasComponent<Tag>())\n      count(e);\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n  {\n"
        "    if (tick() || !e.hasComponent<Tag>())\n      continue;\n"
        "    count(e);\n  }\n"
        // After the test, an effect runs only where the component is.
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (e.hasComponent<Tag>() && counter++ < 5)\n      count(e);\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (e.isValid() && e.hasComponent<Tag>())\n      count(e);\n}\n");
    CHECK(lspTest::count(*doc, RuleId::FilterInLoop) == 2u);
  }

  TEST("reverse-scan should flag loops that find who points at an entity")
  {
    // Return the row's entity: unpacked, or looked up (a pointer filtered
    // first, a lookup in the test, a helper reading the link).
    const auto returns = lspTest::analysed(
        "sfs::Entity mountOf(const sfs::Entity& rider)\n{\n"
        "  const Ride* ride = rider.getComponent<const Ride>();\n"
        "  return ride ? ride->mount : sfs::Entity{};\n}\n"
        "sfs::Entity a(sfs::QueryView<Riders> riders, const sfs::Entity& "
        "mount)\n{\n"
        "  for (auto [rider, ride] : riders)\n"
        "    if (ride.mount == mount)\n      return rider;\n"
        "  return {};\n}\n"
        "sfs::Entity b(const std::vector<sfs::Entity>& list, sfs::Entity "
        "mount)\n{\n"
        "  for (const sfs::Entity& e : list)\n  {\n"
        "    const Ride* ride = e.getComponent<const Ride>();\n\n"
        "    if (!ride)\n      continue;\n\n"
        "    if (mount == ride->mount)\n      return e;\n  }\n"
        "  for (const sfs::Entity& e : list)\n"
        "    if (e.getComponent<Ride>()->mount == mount)\n      return e;\n"
        "  for (const sfs::Entity& e : list)\n"
        "    if (const Ride* ride = e.getComponent<const Ride>())\n"
        "    {\n      if (ride->mount == mount)\n        return e;\n    }\n"
        "  for (const sfs::Entity& rider : list)\n"
        "    if (mountOf(rider) == mount)\n      return rider;\n"
        "  return {};\n}\n");
    CHECK(lspTest::count(*returns, RuleId::ReverseScan) == 5u);
    const auto* found = lspTest::first(*returns, RuleId::ReverseScan);
    CHECK(found && found->message ==
                       "This loop finds who points at an entity. Make the "
                       "link a relationship ([[sfs::relationship]]) and walk "
                       "target.relations<R>().");
    // Reported on the comparison.
    CHECK(found && found->range.startRow == 8 && found->range.startColumn == 8);

    // Keep it in an outer variable, then break.
    const auto keeps = lspTest::analysed(
        "class Teams : public sfs::System\n{\n"
        "  sfs::Entity m_captain;\n"
        "  void update(double) override\n  {\n"
        "    sfs::Entity found;\n    const sfs::Entity team = pick();\n"
        "    for (auto [player, member] : registry->query<const Member>())\n"
        "      if (member.team == team)\n      {\n"
        "        found = player;\n        break;\n      }\n"
        "    for (const sfs::Entity& e : getEntities())\n"
        "      if (const Member* m = e.getComponent<const Member>(); "
        "m && m->team == team)\n"
        "        m_captain = e;\n  }\n};\n");
    CHECK(lspTest::count(*keeps, RuleId::ReverseScan) == 2u);

    // Collect them into an outer list, or clear the link.
    const auto collects = lspTest::analysed(
        "void f(sfs::Entity team, sfs::Entity player, "
        "std::vector<sfs::Entity>& out)\n{\n"
        "  auto members = registry->query<Member>();\n"
        "  for (auto [p, member] : members)\n"
        "    if (member.team == team)\n      out.push_back(p);\n"
        "  for (const sfs::Entity& e : registry->entities())\n  {\n"
        "    const Member* m = e.getComponent<const Member>();\n\n"
        "    if (!m || m->team != team)\n      continue;\n\n"
        "    out.emplace_back(e);\n  }\n"
        "  for (const sfs::Entity& door : registry->query<Lock>())\n"
        "    if (Lock* lock = door.getComponent<Lock>(); lock && lock->holder "
        "== player)\n"
        "      lock->holder = {};\n}\n");
    CHECK(lspTest::count(*collects, RuleId::ReverseScan) == 3u);
  }

  TEST("reverse-scan should read ids, outside fields, counts, views and "
       "relationships")
  {
    // Ids compared, the outside entity a field (of the class, or of an
    // event declared in the file), a scene's query, `return true;`, a
    // count, filters after the `!=`, and lists and loops of views.
    const auto shapes = lspTest::analysed(
        "struct DismountEvent { sfs::Entity mount; int why = 0; };\n"
        "class Stable : public sfs::System\n{\n"
        "  sfs::Entity m_mount;\n"
        "  bool ridden(const std::vector<sfs::EntityView>& list,\n"
        "              const DismountEvent& event)\n  {\n"
        "    int count = 0;\n"
        "    for (auto [e, ride] : registry->query<const Ride>())\n"
        "      if (ride.mount.getId() == m_mount.getId())\n        return "
        "true;\n"
        "    for (auto [e, ride] : scene().query<const Ride>())\n"
        "      if (ride.mount == this->m_mount)\n        ++count;\n"
        "    for (const sfs::EntityView& e : list)\n    {\n"
        "      const Ride* ride = e.getComponent<const Ride>();\n\n"
        "      if (!ride || ride->mount != event.mount)\n        continue;\n\n"
        "      if (!ride->saddled)\n        continue;\n\n"
        "      count += 1;\n    }\n"
        "    return count > 0;\n  }\n};\n");
    CHECK(lspTest::count(*shapes, RuleId::ReverseScan) == 3u);
    const auto* found = lspTest::first(*shapes, RuleId::ReverseScan);
    CHECK(found && found->message.starts_with("This loop finds who points"));

    // Going through every row of a relationship to find its sources.
    const auto related = lspTest::analysed(
        "sfs::Entity f(sfs::Entity mount)\n{\n"
        "  for (const sfs::Entity& rider : registry->query<Ride>())\n"
        "    if (rider.relation<Ride>() == mount)\n      return rider;\n"
        "  for (const sfs::Entity& rider : registry->entities())\n"
        "    if (rider.target<Ride>() == mount)\n      return rider;\n"
        "  return {};\n}\n");
    CHECK(lspTest::count(*related, RuleId::ReverseScan) == 2u);
    const auto* slow = lspTest::first(*related, RuleId::ReverseScan);
    CHECK(slow && slow->message ==
                      "This loop finds a relationship's sources by going "
                      "through every row. Walk target.relations<R>() instead, "
                      "or read target.relation<R>() for a one_to_one.");

    // A helper that looks a component up but returns something else isn't
    // a link read.
    const auto helper = lspTest::analysed(
        "sfs::Entity rootOf(const sfs::Entity& e)\n{\n"
        "  const auto* t = e.getComponent<const sfs::TransformComponent>();\n"
        "  return t ? sfs::hierarchy::parentOf(e) : sfs::Entity{};\n}\n"
        "sfs::Entity f(const std::vector<sfs::Entity>& list, sfs::Entity "
        "root)\n{\n"
        "  for (const sfs::Entity& e : list)\n"
        "    if (rootOf(e) == root)\n      return e;\n"
        "  return {};\n}\n");
    CHECK(lspTest::count(*helper, RuleId::ReverseScan) == 0u);
  }

  TEST("hook-mutates and filter-in-loop should know a relationship's changes")
  {
    // Relating, unrelating and clearing change other entities' lists, even
    // from the hook's own entity.
    const auto hooks = lspTest::analysed(
        "class Stable : public sfs::System\n{\n"
        "  void create() override\n  {\n"
        "    observe<Ride>([this](sfs::Entity e)\n    {\n"
        "      e.addRelation<Ride>(m_mount);\n"
        "      e.removeRelation<Ride>();\n"
        "      registry->clearRelations<Ride>(e);\n    });\n  }\n"
        "  sfs::Entity m_mount;\n};\n");
    CHECK(lspTest::count(*hooks, RuleId::HookMutates) == 3u);

    // A loop that unrelates R, or clears R's sources, mustn't go through a
    // list of R.
    const auto loops = lspTest::analysed(
        "void f()\n{\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (Ride* ride = e.getComponent<Ride>())\n"
        "    {\n      ride->speed = 0;\n      e.removeRelation<Ride>();\n"
        "    }\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (e.getComponent<Ride>())\n"
        "      registry->clearRelations<Ride>(e);\n"
        "  for (const sfs::Entity& e : registry->query<A>())\n"
        "    if (e.hasComponent<Shield>())\n"
        "      e.getComponent<A>()->n = 1;\n}\n");
    CHECK(lspTest::count(*loops, RuleId::FilterInLoop) == 1u);
  }

  TEST("reverse-scan should leave loops that look alike")
  {
    const auto doc = lspTest::analysed(
        "sfs::Entity f(sfs::QueryView<Riders> riders,\n"
        "              const std::vector<sfs::Entity>& list,\n"
        "              const std::map<sfs::Entity, Ride>& table,\n"
        "              sfs::Entity mount, sfs::Entity other, int id)\n{\n"
        "  std::vector<sfs::Entity> out;\n"
        // The loop's own entity, a non-entity field, two fields of one row.
        "  for (auto [e, ride] : riders)\n"
        "    if (ride.mount == e)\n      return e;\n"
        "  for (auto [e, ride] : riders)\n"
        "    if (ride.id == id)\n      return e;\n"
        "  for (auto [e, ride] : riders)\n"
        "    if (ride.mount == ride.previous)\n      return e;\n"
        // Other work per row, or on the match.
        "  for (auto [e, ride] : riders)\n  {\n"
        "    if (ride.mount == mount)\n      out.push_back(e);\n"
        "    ride.speed = 0;\n  }\n"
        "  for (auto [e, ride] : riders)\n"
        "    if (ride.mount == mount)\n    {\n"
        "      ride.speed = 0;\n      return e;\n    }\n"
        "  for (auto [e, ride] : riders)\n"
        "    if (ride.mount == mount)\n      return e;\n"
        "    else\n      stop(e);\n"
        "  for (const sfs::Entity& e : list)\n  {\n"
        "    if (!tick(e))\n      continue;\n\n"
        "    if (e.getComponent<Ride>()->mount == mount)\n      return e;\n"
        "  }\n"
        // Something else returned, another entity's lookup.
        "  for (auto [e, ride] : riders)\n"
        "    if (ride.mount == mount)\n      return other;\n"
        "  for (const sfs::Entity& e : list)\n"
        "    if (other.getComponent<Ride>()->mount == mount)\n      return e;\n"
        // Not a list of the rows: children, a braced list, a map.
        "  for (const sfs::Entity& part : sfs::hierarchy::childrenOf(mount))\n"
        "    if (part.getComponent<Ride>()->mount == mount)\n      return "
        "part;\n"
        "  for (auto [part, ride] : sfs::hierarchy::childrenOf<Ride>(mount))\n"
        "    if (ride.mount == mount)\n      return part;\n"
        "  for (const sfs::Entity& m : {mount, other})\n"
        "    if (m.getComponent<Ride>()->mount == mount)\n      return m;\n"
        "  for (auto [key, ride] : table)\n"
        "    if (ride.mount == mount)\n      return key;\n"
        "  return {};\n}\n");
    CHECK(lspTest::count(*doc, RuleId::ReverseScan) == 0u);
  }

  TEST("ancestor-search should flag loops that walk up the parents for a "
       "component")
  {
    const auto doc = lspTest::analysed(
        "sfs::Entity a(sfs::Entity e)\n{\n"
        "  for (sfs::Entity at = e; at.isValid(); "
        "at = sfs::hierarchy::parentOf(at))\n"
        "    if (at.hasComponent<Enemy>())\n      return at;\n"
        "  return {};\n}\n"
        "bool b(sfs::Entity e)\n{\n"
        "  sfs::Entity at = e;\n"
        "  while (at.isValid())\n  {\n"
        "    if (at.getComponent<const Health>())\n      return true;\n"
        "    at = sfs::hierarchy::parentOf(at);\n  }\n"
        "  return false;\n}\n"
        "sfs::Entity c(sfs::Entity e)\n{\n"
        "  sfs::Entity at = e;\n"
        "  while (at.isValid() && !at.matches<Enemy>())\n"
        "    at = sfs::hierarchy::parentOf(at);\n"
        "  return at;\n}\n");
    CHECK(lspTest::count(*doc, RuleId::AncestorSearch) == 3u);
    const auto* found = lspTest::first(*doc, RuleId::AncestorSearch);
    CHECK(found && found->message ==
                       "This loop walks up the parents looking for a "
                       "component. Call sfs::hierarchy::findAncestor<T>("
                       "entity) instead: it gives the entity itself or its "
                       "nearest ancestor with T.");
    // Reported on the loop.
    CHECK(found && found->range.startRow == 2 && found->range.startColumn == 2);
  }

  TEST("ancestor-search should leave walks that test nothing or aren't SFS's")
  {
    const auto doc = lspTest::analysed(
        "int depth(sfs::Entity e)\n{\n"
        "  int n = 0;\n"
        "  for (sfs::Entity at = e; at.isValid(); "
        "at = sfs::hierarchy::parentOf(at))\n    ++n;\n"
        "  return n;\n}\n"
        "bool b(sfs::Entity e, sfs::Entity other)\n{\n"
        "  for (sfs::Entity at = e; at.isValid(); "
        "at = sfs::hierarchy::parentOf(at))\n"
        "    if (other.hasComponent<Enemy>())\n      return true;\n"
        "  return false;\n}\n"
        "bool c(Node* n)\n{\n"
        "  for (Node* at = n; at; at = parentOf(at))\n"
        "    if (at.hasComponent<Enemy>())\n      return true;\n"
        "  return false;\n}\n"
        // Every ancestor's name, not the first with one.
        "uint64_t d(sfs::Entity e)\n{\n"
        "  uint64_t hash = 0;\n"
        "  for (sfs::Entity at = e; at.isValid(); "
        "at = sfs::hierarchy::parentOf(at))\n"
        "    if (const auto* name = at.getComponent<const Name>())\n"
        "      hash = mix(hash, name->name);\n"
        "  return hash;\n}\n");
    CHECK(lspTest::count(*doc, RuleId::AncestorSearch) == 0u);
  }

  TEST("descendant-search should flag walks that test each entity for a "
       "component or a name")
  {
    const auto doc = lspTest::analysed(
        "void a(sfs::Entity robot)\n{\n"
        "  for (const sfs::Entity node : sfs::hierarchy::descendants(robot))\n"
        "    if (node.hasComponent<Lamp>())\n      count(node);\n"
        "  for (const sfs::Entity node : sfs::hierarchy::descendants(robot))\n"
        "  {\n"
        "    Rotor* rotor = node.getComponent<Rotor>();\n\n"
        "    if (!rotor)\n      continue;\n\n"
        "    rotor->angle = 0.0f;\n  }\n"
        "  for (const sfs::Entity child : sfs::hierarchy::childrenOf(robot))\n"
        "    if (const auto* name = child.getComponent<const "
        "sfs::NameComponent>();\n"
        "        name && name->name == \"Head\")\n      keep(child);\n"
        "  for (const sfs::Entity node : sfs::hierarchy::descendants(robot))\n"
        "  {\n"
        "    const auto* name = node.getComponent<const "
        "sfs::NameComponent>();\n\n"
        "    if (name && name->name == \"Facing\")\n      return keep(node);\n"
        "  }\n"
        "  for (const sfs::Entity child : sfs::hierarchy::childrenOf(robot))\n"
        "  {\n    if (!child.hasComponent<Lamp>())\n      continue;\n\n"
        "    keep(child);\n  }\n}\n");
    CHECK(lspTest::count(*doc, RuleId::DescendantSearch) == 5u);
    const auto* found = lspTest::first(*doc, RuleId::DescendantSearch);
    CHECK(found && found->message ==
                       "This loop tests everything below an entity for a "
                       "component. Pass it to the walk: "
                       "sfs::hierarchy::descendants<T>(root) for each match, "
                       "findDescendant<T>(root) for the first.");
    // Reported on the test.
    CHECK(found && found->range.startRow == 3 && found->range.startColumn == 8);

    bool named = false;

    for (const auto& d : doc->diagnostics)
      if (d.rule == RuleId::DescendantSearch &&
          d.message.starts_with("This loop finds a part by its name."))
        named = true;

    CHECK(named);
  }

  TEST("descendant-search should leave typed walks and loops that do more")
  {
    const auto doc = lspTest::analysed(
        "void a(sfs::Entity robot, sfs::Entity other)\n{\n"
        "  for (Lamp& lamp : sfs::hierarchy::descendants<Lamp>(robot))\n"
        "    lamp.on = true;\n"
        "  for (const sfs::Entity node : sfs::hierarchy::descendants(robot))\n"
        "    if (node.hasComponent<Debris>())\n      keep(node);\n"
        "    else\n      tint(node);\n"
        "  for (const sfs::Entity child : sfs::hierarchy::childrenOf(robot))\n"
        "    held.push_back(child);\n"
        // Skips a kind of child, then works on the rest.
        "  for (const sfs::Entity child : sfs::hierarchy::childrenOf(robot))\n"
        "  {\n    if (child.hasComponent<Lamp>())\n      continue;\n\n"
        "    keep(child);\n  }\n"
        "  for (const sfs::Entity node : sfs::hierarchy::descendants(robot))\n"
        "    if (other.hasComponent<Lamp>())\n      count(node);\n"
        "  for (const Node* node : descendants(tree))\n"
        "    if (node.hasComponent<Lamp>())\n      count(node);\n}\n");
    CHECK(lspTest::count(*doc, RuleId::DescendantSearch) == 0u);
  }

  TEST("the entity rules should survive bodiless helpers and code being typed")
  {
    // Helpers with no body: deleted, defaulted, mid-typing.
    for (const std::string& helper :
         {std::string("parts() = delete;"),
          std::string("parts() = default;"),
          std::string("parts() const = delete;"),
          std::string("parts() override = default;"),
          std::string("parts() = default")})
      CHECK(lspTest::count(
                *lspTest::analysed(
                    "class S : public sfs::System\n{\n"
                    "  const std::vector<sfs::Entity>& " +
                    helper +
                    "\n  void update(double) override\n  {\n"
                    "    for (const sfs::Entity& e : parts())\n"
                    "      if (e.hasComponent<Tag>())\n        count(e);\n"
                    "  }\n};\n"),
                RuleId::FilterInLoop) == 0u);

    // Every prefix of these, and each with one character gone, as an editor
    // sees them while they're typed.
    const std::vector<std::string> sources = {
        "class S : public sfs::System\n{\n"
        "  const std::vector<sfs::Entity>& parts() { return "
        "registry->query<A>(); }\n"
        "  void create() override { registerComponent<A>(); "
        "observe<B, sfs::Excluding<C>>([](const sfs::Entity&) {}, "
        "[](const sfs::Entity&) {}); }\n"
        "  void update(double) override\n  {\n"
        "    for (int n = 0; auto [e, a] : getEntities<A>())\n"
        "      if (T* t = e.getComponent<T>(); t && t->x)\n"
        "        t->y = a.y;\n"
        "    for (const sfs::Entity& e : parts())\n    {\n"
        "      const Name* named = e.getComponent<Name>();\n"
        "      if (!named || !e.hasComponent<T>())\n        continue;\n"
        "      use(named->name);\n    }\n  }\n};\n",
        "void f(sfs::Entity root)\n{\n"
        "  const auto& list = registry->query<A, sfs::Any<B, C>>();\n"
        "  for (auto [p, n] : sfs::hierarchy::descendants<Name>(root))\n"
        "    if (p.hasComponent<X>() && p.getComponent<Y>() != nullptr)\n"
        "      p.getComponent<Name>()->x = 1;\n"
        "  for (const sfs::Entity& e : registry->entities())\n"
        "    if (Tag* tag = e.getComponent<Tag>())\n    {\n"
        "      tag->n = R\"(raw)\";\n    }\n"
        "  for (const sfs::Entity& e : list)\n"
        "    if (e.hasComponent<T>())\n      e.getComponent<T>()->x = 1;\n"
        "  for (A a : registry->query<A>())\n    n += a.x;\n"
        "  for (auto [a, b, c] : list.components())\n    n += a.x;\n"
        "}\n",
        "struct [[sfs::component]] Holder { sfs::Responder<Ask> r; };\n"
        "struct [[sfs::event_response]] Done {};\n"
        "class S : public sfs::System\n{\n"
        "  void create() override\n  {\n"
        "    m_asks = requester<Ask>().onResponse(f).ignoreFailure();\n"
        "    auto c = (consumer<Moved>());\n  }\n"
        "  void update(double) override\n  {\n"
        "    for (const Moved& m : m_moved.read())\n"
        "      use(m);\n"
        "    auto r = (scene().events().consumer<Holder>());\n"
        "    for (auto [e, ask, responder] : m_asks.read())\n"
        "      responder.respond(std::move(done));\n"
        "    auto a = consumer();\n"
        "    auto b = requester<>();\n  }\n};\n"};
    std::size_t runs = 0;

    for (const std::string& source : sources)
      for (std::size_t cut = 0; cut <= source.size(); ++cut)
      {
        lspTest::analysed(source.substr(0, cut));
        std::string missing = source;

        if (cut < source.size())
          missing.erase(cut, 1);

        lspTest::analysed(missing);
        runs += 2;
      }

    CHECK(runs > 1000u);
  }

  TEST("row-lookup and the term lints should read the project's query aliases")
  {
    Project project;
    lspTest::writeFile(
        project.root / "scripts/components/Wheel.h",
        "#pragma once\nstruct Wheel { float spin; };\nusing WheelParts = "
        "sfs::Query<Wheel, sfs::TransformComponent>;\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    CHECK(project.index.findAlias("", "WheelParts") != nullptr);
    const auto doc = lspTest::analysed(
        "void f()\n{\n  for (const sfs::Entity& p : "
        "registry->query<WheelParts>())\n    p.getComponent<Wheel>().spin = "
        "0;\n  registry->query<WheelParts, Wheel>();\n}\n",
        project.root / "scripts/systems/Spin.cpp",
        &project.index);
    CHECK(lspTest::count(*doc, RuleId::RowLookup) == 1u);
    // Wheel is in the alias already: reported where the list names it, with
    // the repeat removable.
    CHECK(lspTest::count(*doc, RuleId::DuplicateTerm) == 1u);
  }

  TEST("setup-in-constructor should move an in-class constructor's set-up to "
       "create()")
  {
    const auto doc = lspTest::analysed(
        "namespace sfs\n{\nclass CameraSystem : public System\n{\npublic:\n"
        "  // Its components.\n  CameraSystem()\n  {\n"
        "    registerComponent<TransformComponent>();\n"
        "    // The player's view: real time.\n"
        "    setTimeStep(TimeStep::Real);\n  }\n\n"
        "  void update(double) override {}\n};\n}\n",
        "/t/cameraSystem.h");
    CHECK(lspTest::count(*doc, RuleId::SetupInConstructor) == 2u);
    const auto* found = lspTest::first(*doc, RuleId::SetupInConstructor);
    CHECK(found && found->message ==
                       "A system should not set itself up in its "
                       "constructor. Move its registerComponent, observe and "
                       "setTimeStep calls to create(), which runs once when "
                       "the system is added.");
    const auto after = fixed(*doc, RuleId::SetupInConstructor);
    CHECK(after->text ==
          "namespace sfs\n{\nclass CameraSystem : public System\n{\npublic:\n"
          "  void update(double) override {}\n\nprotected:\n"
          "  void create() override\n  {\n"
          "    registerComponent<TransformComponent>();\n"
          "    // The player's view: real time.\n"
          "    setTimeStep(TimeStep::Real);\n  }\n};\n}\n");
    CHECK(after->diagnostics.empty());

    // Into an existing create(), first; a constructor with initialisers stays.
    const auto existing = lspTest::analysed(
        "class S : public sfs::System\n{\n  int m_n;\n\npublic:\n"
        "  S() : m_n(1)\n  {\n    registerComponent<A>();\n  }\n\n"
        "protected:\n  void create() override\n  {\n"
        "    registerComponent<B>();\n  }\n};\n",
        "/t/S.h");
    CHECK(
        fixed(*existing, RuleId::SetupInConstructor)->text ==
        "class S : public sfs::System\n{\n  int m_n;\n\npublic:\n"
        "  S() : m_n(1)\n  {\n  }\n\n"
        "protected:\n  void create() override\n  {\n"
        "    registerComponent<A>();\n    registerComponent<B>();\n  }\n};\n");

    // A nested call, a class template, a parameter used: reported only.
    const auto refused = lspTest::analysed(
        "class N : public sfs::System { N() { if (on) registerComponent<A>(); "
        "} };\n"
        "template <typename T> class Q : public sfs::System { Q() { "
        "registerComponent<T>(); } };\n"
        "class P : public sfs::System { public: P(TimeStep s) { "
        "setTimeStep(s); } };\n"
        "class Plain { Plain() { registerComponent<A>(); } };\n",
        "/t/Refused.h");
    CHECK(lspTest::count(*refused, RuleId::SetupInConstructor) == 3u);

    for (const auto& d : refused->diagnostics)
      if (d.rule == RuleId::SetupInConstructor)
        CHECK(d.fix.empty());
  }

  TEST("setup-in-constructor should fix a header and its .cpp together")
  {
    Project project;
    const std::filesystem::path header =
        project.root / "scripts/systems/GateSystem.h";
    const std::filesystem::path source =
        project.root / "scripts/systems/GateSystem.cpp";
    const std::string headerText =
        "#pragma once\nclass GateSystem : public sfs::System\n{\npublic:\n"
        "  // Sets it up.\n  GateSystem();\n\nprivate:\n"
        "  void update(double deltaTime) override;\n};\n";
    lspTest::writeFile(header, headerText);
    project.index.rescan();
    project.index.indexAll(lspTest::parser());
    const std::string sourceText =
        "#include \"GateSystem.h\"\n\nGateSystem::GateSystem()\n{\n"
        "  registerComponent<GateLeaf>(); // its leaves\n"
        "  setTimeStep(TimeStep::Frame);\n}\n\n"
        "void GateSystem::update(double) {}\n";
    const auto doc = lspTest::analysed(sourceText, source, &project.index);
    CHECK(lspTest::count(*doc, RuleId::SetupInConstructor) == 2u);
    const auto* found = lspTest::first(*doc, RuleId::SetupInConstructor);
    CHECK(found != nullptr);

    if (!found)
      continue;

    std::vector<sfs::codegen::TextEdit> inSource, inHeader;

    for (const sfs::codegen::TextEdit& edit : found->fix)
      (edit.file.empty() ? inSource : inHeader).push_back(edit);

    CHECK(!inHeader.empty() && inHeader.front().file == header);
    CHECK(lspTest::applyEdits(sourceText, inSource) ==
          "#include \"GateSystem.h\"\n\nvoid GateSystem::create()\n{\n"
          "  registerComponent<GateLeaf>(); // its leaves\n"
          "  setTimeStep(TimeStep::Frame);\n}\n\n"
          "void GateSystem::update(double) {}\n");
    CHECK(lspTest::applyEdits(headerText, inHeader) ==
          "#pragma once\nclass GateSystem : public sfs::System\n{\n"
          "protected:\n  void create() override;\n\nprivate:\n"
          "  void update(double deltaTime) override;\n};\n");
  }

  TEST("component-pointer should flag the old reference forms and fix them")
  {
    const auto doc = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n  e.getComponent<A>().x = 1;\n"
        "  use(&registry->getComponent<A>(e));\n"
        "  auto& b = e.getComponent<B>();\n  b.y = 2;\n  take(b);\n"
        "  push(&b);\n  b.list[0] = 1;\n  C c = e.getComponent<C>();\n"
        "  e.getComponent<A>()->x = 1;\n  A* a = e.getComponent<A>();\n"
        "  if (auto* p = e.getComponent<A>()) p->x = 1;\n"
        "  auto q = e.getComponent<A>();\n}\n");
    CHECK(lspTest::count(*doc, RuleId::ComponentPointer) == 4u);
    std::vector<sfs::codegen::TextEdit> all;

    for (const auto& d : doc->diagnostics)
      if (d.rule == RuleId::ComponentPointer)
        all.insert(all.end(), d.fix.begin(), d.fix.end());

    const std::string text = lspTest::applyEdits(doc->text, all);
    CHECK(text ==
          "void f(sfs::Entity e)\n{\n  e.getComponent<A>()->x = 1;\n"
          "  use(registry->getComponent<A>(e));\n"
          "  auto* b = e.getComponent<B>();\n  b->y = 2;\n  take(*b);\n"
          "  push(b);\n  b->list[0] = 1;\n  C c = *e.getComponent<C>();\n"
          "  e.getComponent<A>()->x = 1;\n  A* a = e.getComponent<A>();\n"
          "  if (auto* p = e.getComponent<A>()) p->x = 1;\n"
          "  auto q = e.getComponent<A>();\n}\n");
    // The lookup now passed to use(), which the lint can't see: silent.
    CHECK(lspTest::count(*lspTest::analysed(text), RuleId::ComponentPointer) ==
          0u);
    // A lambda copying the reference would copy the component: no fix.
    const auto copied = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n  const A& a = e.getComponent<A>();\n"
        "  later([a] { use(a); });\n  later([=] { use(a.x); });\n}\n");
    CHECK(lspTest::count(*copied, RuleId::ComponentPointer) == 1u);
    CHECK(lspTest::first(*copied, RuleId::ComponentPointer) &&
          lspTest::first(*copied, RuleId::ComponentPointer)->fix.empty());
  }

  TEST("the entity API fixes should refuse what they can't rewrite exactly")
  {
    // A by-value handle passed on or given a component can't become a row's
    // const entity; one only read can.
    const auto byValue = lspTest::analysed(
        "void f()\n{\n  for (sfs::Entity e : registry->query<A>())\n  {\n"
        "    e.getComponent<A>().x = 1;\n    dress(e);\n  }\n"
        "  for (sfs::Entity e : registry->query<A>())\n  {\n"
        "    e.getComponent<A>().x = 1;\n    e.addTag<Seen>();\n  }\n"
        "  for (sfs::Entity e : registry->query<A>())\n"
        "    e.getComponent<A>().x = e.isValid();\n}\n");
    CHECK(lspTest::count(*byValue, RuleId::RowLookup) == 3u);
    std::size_t withFix = 0;

    for (const auto& d : byValue->diagnostics)
      if (d.rule == RuleId::RowLookup && !d.fix.empty())
        ++withFix;

    CHECK(withFix == 1u);

    // An early-out whose test isn't first (or after the handle's validity)
    // keeps its order: reported, not fixed.
    const auto order = lspTest::analysed(
        "void f(sfs::Entity e, bool known)\n{\n  if (known || "
        "!e.hasComponent<A>())\n    return;\n  e.getComponent<A>().x = "
        "1;\n}\n");
    CHECK(lspTest::count(*order, RuleId::HasThenGet) == 1u);
    CHECK(lspTest::first(*order, RuleId::HasThenGet) &&
          lspTest::first(*order, RuleId::HasThenGet)->fix.empty());

    // A keyword can't be a name made from a type.
    const auto keyword = lspTest::analysed(
        "void f(sfs::Entity e)\n{\n  if (e.hasComponent<Static>())\n"
        "    e.getComponent<Static>().x = 1;\n}\n");
    CHECK(lspTest::first(*keyword, RuleId::HasThenGet) &&
          lspTest::first(*keyword, RuleId::HasThenGet)->fix.empty());

    // A set-up call naming a local of the constructor stays.
    const auto local = lspTest::analysed(
        "class S : public sfs::System\n{\n  S()\n  {\n"
        "    auto added = [this](const sfs::Entity& e) { use(e); };\n"
        "    observe<A>(added);\n  }\n};\n",
        "/t/S.h");
    CHECK(lspTest::count(*local, RuleId::SetupInConstructor) == 1u);
    CHECK(lspTest::first(*local, RuleId::SetupInConstructor) &&
          lspTest::first(*local, RuleId::SetupInConstructor)->fix.empty());
  }

  TEST("component-pointer should report lookups passed on only where the "
       "callee takes T&, and fix whole assignments")
  {
    const auto doc = lspTest::analysed(
        "namespace Rigs\n{\nbool free(const Ticket& ticket);\n"
        "bool free(const sfs::Entity& machine)\n{\n"
        "  return free(e.getComponent<Ticket>());\n}\n}\n"
        "void dress(Tree& tree, int level);\nvoid pick(Tree* tree);\n"
        "void spill(Water& water);\nvoid spill(void* anything);\n"
        "template <typename T> void show(const T& value);\n"
        "void f(sfs::Entity e)\n{\n"
        "  dress(e.getComponent<Tree>(), 1);\n"
        "  pick(e.getComponent<Tree>());\n"
        "  spill(e.getComponent<Water>());\n"
        "  show(e.getComponent<Tree>());\n"
        "  unknown(e.getComponent<Tree>());\n"
        "  e.getComponent<A>() = A{};\n"
        "  if (!sfs::expect(e.getComponent<A>(), e)) return;\n}\n");
    // Warned: Rigs::free (beside free(Entity)), dress (Tree& at that place)
    // and spill (a void* overload beside Water&). Silent: pick takes Tree*,
    // show is generic, unknown() can't be seen, sfs::expect checks it.
    CHECK(lspTest::count(*doc, RuleId::ComponentPointer) == 4u);
    std::vector<std::string> passed;
    std::vector<sfs::codegen::TextEdit> all;

    for (const auto& d : doc->diagnostics)
      if (d.rule == RuleId::ComponentPointer)
      {
        if (d.fix.empty())
          passed.push_back(d.message);

        all.insert(all.end(), d.fix.begin(), d.fix.end());
      }

    CHECK(passed.size() == 3u);
    CHECK(passed.size() == 3u &&
          passed[0] == "This passes getComponent<Ticket>() to free(), which "
                       "takes Ticket& here, but the lookup now gives a "
                       "pointer. Check it for null, then pass what it points "
                       "to.");
    CHECK(passed.size() == 3u &&
          passed[1].find("to dress(), which takes Tree& here") !=
              std::string::npos);
    CHECK(passed.size() == 3u &&
          passed[2].find("beside an overload taking a pointer") !=
              std::string::npos);
    CHECK(lspTest::applyEdits(doc->text, all)
              .find("  *e.getComponent<A>() = A{};\n") != std::string::npos);
  }

  TEST("component-pointer should find a passed-on lookup's callee in an "
       "included header")
  {
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "sfsLspCallee";
    std::filesystem::remove_all(root);
    lspTest::writeFile(
        root / "utils/Trees.h",
        "#pragma once\nnamespace Trees\n{\n"
        "void dress(Tree& tree);\nvoid count(const Tree* tree);\n}\n");
    const std::string source =
        "#include \"../utils/Trees.h\"\nvoid f(sfs::Entity e)\n{\n"
        "  Trees::dress(e.getComponent<Tree>());\n"
        "  Trees::count(e.getComponent<Tree>());\n}\n";
    lspTest::writeFile(root / "systems/TreeSystem.cpp", source);
    const auto doc = lspTest::analysed(source, root / "systems/TreeSystem.cpp");
    CHECK(lspTest::count(*doc, RuleId::ComponentPointer) == 1u);
    CHECK(lspTest::first(*doc, RuleId::ComponentPointer) &&
          lspTest::first(*doc, RuleId::ComponentPointer)->range.startRow == 3u);
    std::filesystem::remove_all(root);
  }

  TEST("own-entity should see a component reached through a pointer")
  {
    CHECK(
        lspTest::count(*lspTest::analysed(
                           "void f(sfs::Entity e)\n{\n  if (auto* p = "
                           "e.getComponent<P>())\n    p->owner = e;\n  P* q = "
                           "e.getComponent<P>();\n  q->self = e;\n"
                           "  e.getComponent<P>()->me = e;\n}\n"),
                       RuleId::OwnEntity) == 3u);
  }

  TEST("--fix should apply the rules in order across a tree, then change "
       "nothing")
  {
    Project project;
    const std::filesystem::path header =
        project.root / "scripts/systems/MoverSystem.h";
    const std::filesystem::path source =
        project.root / "scripts/systems/MoverSystem.cpp";
    lspTest::writeFile(header,
                       "#pragma once\nclass MoverSystem : public sfs::System\n"
                       "{\npublic:\n  MoverSystem();\n\nprotected:\n"
                       "  void update(double deltaTime) override;\n};\n");
    lspTest::writeFile(
        source,
        "#include \"MoverSystem.h\"\n\nMoverSystem::MoverSystem()\n{\n"
        "  registerComponent<Mover>();\n}\n\n"
        "void MoverSystem::update(double)\n{\n"
        "  for (const sfs::Entity& e : getEntities())\n  {\n"
        "    Mover& mover = e.getComponent<Mover>();\n    mover.t += 1;\n"
        "    if (e.hasComponent<Trail>())\n"
        "      e.getComponent<Trail>().n += 1;\n    if (target.isAlive())\n"
        "      mover.target = target;\n  }\n}\n");
    const std::filesystem::path output = project.root / "fix.txt";
    const std::string command =
        "\"" SFS_LSP_PATH
        "\" --fix setup-in-constructor,is-alive,has-then-get,row-lookup,"
        "component-pointer --root \"" +
        project.root.string() + "\" \"" + (project.root / "scripts").string() +
        "\" > \"" + output.string() + "\"";
    CHECK(testing::runCommand(command) == 0);
    const auto read = [](const std::filesystem::path& path)
    {
      std::ifstream in(path);
      std::stringstream text;
      text << in.rdbuf();
      return text.str();
    };
    CHECK(read(header) == "#pragma once\nclass MoverSystem : public "
                          "sfs::System\n{\nprotected:\n"
                          "  void create() override;\n"
                          "  void update(double deltaTime) override;\n};\n");
    CHECK(read(source) ==
          "#include \"MoverSystem.h\"\n\nvoid MoverSystem::create()\n{\n"
          "  registerComponent<Mover>();\n}\n\n"
          "void MoverSystem::update(double)\n{\n"
          "  for (auto [e, mover] : getEntities<Mover>())\n  {\n"
          "    mover.t += 1;\n"
          "    if (Trail* trail = e.getComponent<Trail>())\n"
          "      trail->n += 1;\n    if (target.isAlive())\n"
          "      mover.target = target;\n  }\n}\n");
    // sfs-lsp prints the file's normal path, in the platform's separators.
    const std::string moverSource =
        (project.root / "scripts/systems/MoverSystem.cpp")
            .lexically_normal()
            .string();
    CHECK(read(output) == moverSource +
                              ":5:3: fixed [setup-in-constructor] Move "
                              "the set-up to create()\n" +
                              moverSource +
                              ":14:9: fixed [has-then-get] Look "
                              "Trail up once\n" +
                              moverSource +
                              ":12:20: fixed [row-lookup] Unpack the "
                              "row\n");
    // A second run finds nothing to change.
    const std::string before = read(source);
    CHECK(testing::runCommand(command) == 0);
    CHECK(read(source) == before);
    CHECK(read(output).empty());
  }

  TEST("a codegen header's field types should be looked up among the "
       "project's headers and its own")
  {
    Project project;
    lspTest::writeFile(project.root / "scripts/values/Kinds.h",
                       "#pragma once\n// sfs-ignore-file(no-script-type)\n"
                       "enum class [[sfs::reflect]] Swing { In, Out };\n"
                       "struct Plain { int a; };\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());

    const auto door = lspTest::analysed(
        "#pragma once\nstruct [[sfs::reflect]] Hinge { float angle; };\n"
        "struct [[sfs::component]] Door { Swing swing; Hinge hinge; Plain "
        "plain; Thing thing; };\n",
        project.root / "scripts/Door.h",
        &project.index);
    CHECK(lspTest::count(*door, RuleId::UnmarkedValueType) == 1u);
    CHECK(lspTest::count(*door, RuleId::FieldType) == 1u);
    CHECK(door->diagnostics.size() == 2u);
    const auto* unmarked = lspTest::first(*door, RuleId::UnmarkedValueType);
    CHECK(unmarked && unmarked->fix.size() == 1u &&
          unmarked->fix[0].file.filename() == "Kinds.h");
  }

  TEST("unmarked-component-use should flag a plain struct used as a "
       "component, with a fix marking it in its header")
  {
    Project project;
    lspTest::writeFile(project.root / "scripts/utils/Flags.h",
                       "#pragma once\n// sfs-ignore-file(no-script-type)\n"
                       "struct Lit {};\n");
    project.index.rescan();
    project.index.indexAll(lspTest::parser());

    const auto doc = lspTest::analysed(
        "class Mover : public sfs::System\n{\n"
        "  void create() override { registerComponent<Health, Scratch>(); }\n"
        "  void update(double) override\n  {\n"
        "    for (const sfs::Entity& e : registry->query<const Scratch, "
        "sfs::With<Health>>())\n"
        "      e.addTag<Lit>();\n"
        "    sfs::Entity(e).addComponent<Health>();\n"
        "    if (Scratch* s = e.getComponent<Scratch>()) {}\n  }\n};\n",
        project.root / "scripts/systems/Mover.cpp",
        &project.index);
    // Scratch three times, Lit once; Health is a component.
    CHECK(lspTest::count(*doc, RuleId::UnmarkedComponentUse) == 4u);
    const auto* found = lspTest::first(*doc, RuleId::UnmarkedComponentUse);
    CHECK(found && found->message ==
                       "Scratch is used as a component here, but it's a "
                       "plain struct: it isn't marked [[sfs::component]], so "
                       "it isn't registered. Mark it [[sfs::component]] in "
                       "Scratch.h.");
    CHECK(found && found->fix.size() == 1u &&
          found->fix[0].file.filename() == "Scratch.h" &&
          found->fix[0].text == "[[sfs::component]] " &&
          found->fix[0].range.startRow == 2u &&
          found->fix[0].range.startColumn == 7u);

    // An empty struct, or one added as a tag, is marked a tag.
    bool tag = false;

    for (const auto& d : doc->diagnostics)
      tag = tag || (d.rule == RuleId::UnmarkedComponentUse &&
                    d.fix.size() == 1u && d.fix[0].text == "[[sfs::tag]] " &&
                    d.fix[0].file.filename() == "Flags.h");

    CHECK(tag);
    // An engine component of the same name, and the scene's query.
    const auto engine =
        lspTest::analysed("void f(sfs::Entity e)\n{\n"
                          "  e.getComponent<sfs::Scratch>();\n"
                          "  e.hasComponent<::sfs::Scratch>();\n"
                          "  scene().query<Scratch>();\n}\n",
                          project.root / "scripts/systems/Mover.cpp",
                          &project.index);
    CHECK(lspTest::count(*engine, RuleId::UnmarkedComponentUse) == 1u);
    // Outside a project there's no index to tell, and nothing is said.
    CHECK(lspTest::count(*lspTest::analysed(doc->text, "/t/Mover.cpp"),
                         RuleId::UnmarkedComponentUse) == 0u);
  }

  TEST("--check should report every rule over a project, from any folder")
  {
    // A whole rule gone quiet shows here: each must report at least once.
    Project project;

    for (const auto& [path, text] : everyRuleFixtures())
      lspTest::writeFile(project.root / "scripts" / path, text);

    const std::filesystem::path output = project.root / "every.txt";
    const std::string run = "cd \"" +
                            std::filesystem::temp_directory_path().string() +
                            "\" && \"" SFS_LSP_PATH "\" --check --root \"" +
                            project.root.string() + "\" ";
    // The path is the root's, not the working folder's. The fixtures have
    // errors, so it exits with 1.
    CHECK(testing::runCommand(
              (run + "scripts > \"" + output.string() + "\"")) != 0);
    std::ifstream in(output);
    std::stringstream printed;
    printed << in.rdbuf();

    // House rules need a .sfs-lint: lspHouseLintTests checks them.
    for (const sfs::codegen::RuleInfo& rule : sfs::codegen::rules())
    {
      if (rule.reserved || rule.house)
        continue;

      const bool reported = printed.str().find("[" + std::string(rule.name) +
                                               "]") != std::string::npos;

      if (!reported)
        std::printf(
            "      --check didn't report %s\n", std::string(rule.name).c_str());

      CHECK(reported);
    }

    // Paths with no C++ files under them are an error, not a clean run.
    const std::filesystem::path errors = project.root / "errors.txt";
    CHECK(testing::runCommand(
              (run + "nowhere 2> \"" + errors.string() + "\"")) != 0);
    std::ifstream errorsIn(errors);
    std::stringstream complaint;
    complaint << errorsIn.rdbuf();
    CHECK(complaint.str().find("no C++ files") != std::string::npos);
  }

  TEST("every rule's messages and summary should be plain sentences")
  {
    // Fixtures that make every rule report, codegen's included.
    Project project;
    std::vector<std::unique_ptr<Document>> docs;

    for (const auto& [path, text] : everyRuleFixtures())
      docs.push_back(lspTest::analysed(
          text, project.root / "scripts" / path, &project.index));

    std::vector<std::size_t> seen(static_cast<std::size_t>(RuleId::Count), 0);
    const auto sentence = [](std::string_view text)
    {
      return !text.empty() &&
             ((text.front() >= 'A' && text.front() <= 'Z') ||
              text.front() == '`') &&
             text.back() == '.';
    };

    for (const auto& doc : docs)
      for (const auto& d : doc->diagnostics)
      {
        ++seen[static_cast<std::size_t>(d.rule)];

        if (!sentence(d.message))
          std::printf("      not a sentence [%s]: %s\n",
                      std::string(sfs::codegen::ruleInfo(d.rule).name).c_str(),
                      d.message.c_str());

        CHECK(sentence(d.message));
      }

    for (const sfs::codegen::RuleInfo& rule : sfs::codegen::rules())
    {
      // The summary reads the same way (a code name may start it).
      CHECK(sentence(rule.summary));

      // House rules need a .sfs-lint: lspHouseLintTests checks them.
      if (rule.reserved || rule.house)
        continue;

      if (seen[static_cast<std::size_t>(rule.id)] == 0)
        std::printf(
            "      no fixture reports %s\n", std::string(rule.name).c_str());

      CHECK(seen[static_cast<std::size_t>(rule.id)] > 0);
    }
  }

  return testing::report("lspLintTests");
}
