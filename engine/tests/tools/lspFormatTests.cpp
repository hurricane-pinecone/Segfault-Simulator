#include "../testHarness.h"
#include "format.h"
#include "formatBlankLines.h"
#include "formatOrder.h"
#include "lspTestSupport.h"
#include "runProcess.h"
#include "server.h"

#include <cstdlib>
#include <iostream>
#include <random>
#include <sstream>

using namespace sfs::lsp;

namespace
{

// The fixtures: inputs and what the house passes make of them, as .txt so
// clang-format leaves them alone.
const std::filesystem::path kData =
    std::filesystem::path(SFS_LSP_TEST_SOURCE).parent_path() / "format";

std::string readText(const std::filesystem::path& path)
{
  std::ifstream in(path, std::ios::binary);
  std::ostringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

std::string fixture(const std::string& name) { return readText(kData / name); }

// A folder of its own for one run of these tests.
std::filesystem::path scratch()
{
  static const std::filesystem::path folder = []
  {
    std::random_device random;
    const std::filesystem::path made =
        std::filesystem::temp_directory_path() /
        ("sfs-lsp-format-" + std::to_string(random()));
    std::filesystem::create_directories(made);
    return made;
  }();
  return folder;
}

// A stand-in for clang-format that changes nothing, so the tests see the
// house passes alone. Empty where it can't be made.
std::string identity()
{
#if defined(_WIN32)
  return {};
#else
  static const std::string path = []
  {
    const std::filesystem::path script = scratch() / "identity-format";
    lspTest::writeFile(script, "#!/bin/sh\nexec cat\n");
    std::filesystem::permissions(script,
                                 std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::add);
    return script.string();
  }();
  return path;
#endif
}

// A file's text formatted as `path` (with the house passes, under a folder
// with a .sfs-format) by the stand-in clang-format.
FormatResult formatted(const std::filesystem::path& path,
                       std::string_view text,
                       uint32_t firstLine = 0,
                       uint32_t lastLine = 0)
{
  FormatRequest request;
  request.text = text;
  request.path = path;
  request.clangFormat = identity();
  request.firstLine = firstLine;
  request.lastLine = lastLine;
  return formatSource(request, lspTest::parser());
}

// The house passes' tree for `text`.
std::unique_ptr<TSTree, decltype(&ts_tree_delete)> treeOf(std::string_view text)
{
  return {ts_parser_parse_string(lspTest::parser(),
                                 nullptr,
                                 text.data(),
                                 static_cast<uint32_t>(text.size())),
          &ts_tree_delete};
}

std::string classOrder(std::string_view text,
                       std::vector<std::string>& notes,
                       bool sortFields = false)
{
  return orderClassBodies(text, treeOf(text).get(), sortFields, notes);
}

std::string definitionOrder(std::string_view text,
                            const std::filesystem::path& path,
                            std::vector<std::string>& notes)
{
  const FileReader read = [](const std::filesystem::path& file)
  { return readText(file); };
  return orderDefinitions(
      text, treeOf(text).get(), path, lspTest::parser(), read, notes);
}

bool mentions(const std::vector<std::string>& notes, std::string_view text)
{
  for (const std::string& note : notes)
    if (note.find(text) != std::string::npos)
      return true;

  return false;
}

// Prints a mismatch so the fixture can be checked by eye.
void showIfDifferent(const std::string& got, const std::string& expected)
{
  if (got != expected)
    std::cerr << "--- got:\n" << got << "--- expected:\n" << expected;
}

} // namespace

int main()
{
  const std::filesystem::path house = scratch() / "house";
  lspTest::writeFile(house / ".sfs-format",
                     "# The house passes, for these tests.\n"
                     "sort-fields: false\n"
                     "exclude: vendor\n");
  lspTest::writeFile(house / "playerSystem.h", fixture("playerSystem.h.txt"));

  TEST("a header's classes should take the house order")
  {
    std::vector<std::string> notes;
    const std::string got = classOrder(fixture("playerSystem.h.txt"), notes);
    const std::string expected = fixture("playerSystem.h.expected.txt");
    CHECK(got == expected);
    showIfDifferent(got, expected);
    CHECK(notes.empty());
  }

  TEST("a source's definitions should take the house order")
  {
    std::vector<std::string> notes;
    const std::string ordered = definitionOrder(
        fixture("playerSystem.cpp.txt"), house / "playerSystem.cpp", notes);
    const std::string got =
        addControlBlankLines(ordered, treeOf(ordered).get());
    const std::string expected = fixture("playerSystem.cpp.expected.txt");
    CHECK(got == expected);
    showIfDifferent(got, expected);
    CHECK(notes.empty());
  }

  TEST("control blocks should get blank lines above and below")
  {
    const std::string text = fixture("blankLines.cpp.txt");
    const std::string got = addControlBlankLines(text, treeOf(text).get());
    const std::string expected = fixture("blankLines.cpp.expected.txt");
    CHECK(got == expected);
    showIfDifferent(got, expected);
  }

  TEST("formatting should be idempotent and keep every line")
  {
    if (identity().empty())
      break;

    for (const auto& [name, input] :
         {std::pair<std::string, std::string>{
              "playerSystem.h", "playerSystem.h.txt"},
          {"playerSystem.cpp", "playerSystem.cpp.txt"},
          {"blankLines.cpp", "blankLines.cpp.txt"}})
    {
      const std::string text = fixture(input);
      const FormatResult once = formatted(house / name, text);
      const FormatResult twice = formatted(house / name, once.text);
      CHECK(once.text != text);
      CHECK(twice.text == once.text);
      CHECK(sameLines(text, once.text));
      CHECK(!once.refused);
      CHECK(!once.noClangFormat);
    }
  }

  TEST("comments, docstrings and attributes should move with their "
       "declarations")
  {
    const std::string got = fixture("playerSystem.h.expected.txt");
    CHECK(got.find("  /** Makes one. */\n  explicit PlayerSystem(") !=
          std::string::npos);
    CHECK(got.find("  [[sfs::hide]]\n  float m_speed") != std::string::npos);
    CHECK(got.find("  int m_count = 0; // how many there are\n") !=
          std::string::npos);
    CHECK(got.find("  // Scratch, reused each frame.\n  std::vector<int> "
                   "m_scratch;") != std::string::npos);
  }

  TEST("overloads and equal names should keep their order")
  {
    std::vector<std::string> notes;
    const std::string got = classOrder("struct Door\n"
                                       "{\n"
                                       "  void open(float speed);\n"
                                       "  void close();\n"
                                       "  void open();\n"
                                       "  void Open(int);\n"
                                       "};\n",
                                       notes);
    CHECK(got == "struct Door\n"
                 "{\n"
                 "  void close();\n"
                 "  void open(float speed);\n"
                 "  void open();\n"
                 "  void Open(int);\n"
                 "};\n");
  }

  TEST("a struct without labels should gain one only where a section moves")
  {
    std::vector<std::string> notes;
    const std::string got = classOrder("class Enemy\n"
                                       "{\n"
                                       "  int m_health = 0;\n"
                                       "  void heal();\n"
                                       "\n"
                                       "public:\n"
                                       "  void hit();\n"
                                       "};\n",
                                       notes);
    CHECK(got == "class Enemy\n"
                 "{\n"
                 "public:\n"
                 "  void hit();\n"
                 "\n"
                 "private:\n"
                 "  void heal();\n"
                 "\n"
                 "  int m_health = 0;\n"
                 "};\n");
    CHECK(notes.empty());
  }

  TEST("fields should keep their order unless sort-fields is on")
  {
    const std::string text = "struct Color\n"
                             "{\n"
                             "  float r = 0.0f;\n"
                             "  float g = 0.0f;\n"
                             "  float b = 0.0f;\n"
                             "  float a = 1.0f;\n"
                             "};\n";
    std::vector<std::string> notes;
    CHECK(classOrder(text, notes) == text);
    CHECK(classOrder(text, notes, true) == "struct Color\n"
                                           "{\n"
                                           "  float a = 1.0f;\n"
                                           "  float b = 0.0f;\n"
                                           "  float g = 0.0f;\n"
                                           "  float r = 0.0f;\n"
                                           "};\n");
    // Merging the sections would put y before x.
    const std::string split = "class Point\n"
                              "{\n"
                              "public:\n"
                              "  float x;\n"
                              "\n"
                              "private:\n"
                              "  float y;\n"
                              "\n"
                              "public:\n"
                              "  float z;\n"
                              "};\n";
    notes.clear();
    CHECK(classOrder(split, notes) == split);
    CHECK(mentions(notes, "class Point keeps its order"));
    CHECK(mentions(notes, "order of its fields"));
    notes.clear();
    CHECK(classOrder(split, notes, true) != split);
  }

  TEST("a declaration should never move above a name it uses")
  {
    const std::string text = "class Grid\n"
                             "{\n"
                             "private:\n"
                             "  static constexpr int SIZE = 4;\n"
                             "\n"
                             "public:\n"
                             "  std::array<int, SIZE> cells() const;\n"
                             "};\n";
    std::vector<std::string> notes;
    CHECK(classOrder(text, notes) == text);
    CHECK(mentions(notes, "uses SIZE, which would come after it"));
    // A type used in a signature is in the head, before the methods.
    const std::string types = "struct Spawner\n"
                              "{\n"
                              "  void spawn(Wave wave);\n"
                              "  struct Wave\n"
                              "  {\n"
                              "    int size;\n"
                              "  };\n"
                              "};\n";
    notes.clear();
    CHECK(classOrder(types, notes) == "struct Spawner\n"
                                      "{\n"
                                      "  struct Wave\n"
                                      "  {\n"
                                      "    int size;\n"
                                      "  };\n"
                                      "\n"
                                      "  void spawn(Wave wave);\n"
                                      "};\n");
    CHECK(notes.empty());
  }

  TEST("an enum with an attribute after its key should keep its place")
  {
    if (identity().empty())
      break;

    // Read whole (codegen::parseCpp()), the enum is a type the struct after
    // it uses, not a field to sort.
    const std::string text = "#pragma once\n\nstruct Door\n{\n"
                             "  enum class [[sfs::reflect]] Side : int\n"
                             "  {\n    Left,\n    Right,\n  };\n\n"
                             "  struct Hinge\n  {\n"
                             "    Side side = Side::Left;\n  };\n\n"
                             "  Hinge hinge;\n};\n";
    CHECK(formatted(house / "Door.h", text).text == text);
  }

  TEST("a class with a macro or a preprocessor line should keep its order")
  {
    for (const std::string text : {"class Pickup\n"
                                   "{\n"
                                   "  int m_value;\n"
                                   "  void take();\n"
                                   "#if defined(DEBUG)\n"
                                   "  void dump();\n"
                                   "#endif\n"
                                   "};\n",
                                   "class Pickup\n"
                                   "{\n"
                                   "  REFLECT(Pickup)\n"
                                   "  void take();\n"
                                   "  void drop();\n"
                                   "};\n",
                                   "class Pickup\n"
                                   "{\n"
                                   "  void take(); void drop();\n"
                                   "  void give();\n"
                                   "};\n",
                                   "class Pickup\n"
                                   "{\n"
                                   "public: // the API\n"
                                   "  void take();\n"
                                   "  void drop();\n"
                                   "};\n"})
    {
      std::vector<std::string> notes;
      CHECK(classOrder(text, notes) == text);
      CHECK(mentions(notes, "class Pickup keeps its order"));
    }
  }

  TEST("a source with an #if region should keep its order")
  {
    const std::string text = "#include \"playerSystem.h\"\n"
                             "\n"
                             "void PlayerSystem::update(double deltaTime) {}\n"
                             "\n"
                             "#if defined(DEBUG)\n"
                             "void PlayerSystem::add(int id) {}\n"
                             "#endif\n"
                             "\n"
                             "PlayerSystem::PlayerSystem(float speed) {}\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(text, house / "playerSystem.cpp", notes) == text);
    CHECK(mentions(notes, "#if or #ifdef region"));
  }

  TEST("several classes in one source should follow their header's order")
  {
    lspTest::writeFile(house / "pair.h",
                       "struct Wall\n"
                       "{\n"
                       "  void build();\n"
                       "};\n"
                       "struct Door\n"
                       "{\n"
                       "  void open();\n"
                       "  void close();\n"
                       "};\n");
    const std::string text = "#include \"pair.h\"\n"
                             "\n"
                             "void Door::open() {}\n"
                             "\n"
                             "void Wall::build() {}\n"
                             "\n"
                             "void Door::close() {}\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(text, house / "pair.cpp", notes) ==
          "#include \"pair.h\"\n"
          "\n"
          "void Wall::build() {}\n"
          "\n"
          "void Door::close() {}\n"
          "\n"
          "void Door::open() {}\n");
    CHECK(notes.empty());
  }

  TEST("a source's other methods should be grouped by their header's access")
  {
    lspTest::writeFile(house / "turret.h",
                       "class Turret : public sfs::System\n"
                       "{\n"
                       "public:\n"
                       "  explicit Turret(float range);\n"
                       "  void aim(float angle);\n"
                       "  float range() const;\n"
                       "\n"
                       "protected:\n"
                       "  void create() override;\n"
                       "  void update(double deltaTime) override;\n"
                       "  void reload();\n"
                       "  void cool();\n"
                       "\n"
                       "private:\n"
                       "  bool canFire() const;\n"
                       "  void fire();\n"
                       "\n"
                       "  float m_range = 0.0f;\n"
                       "};\n");
    const std::string text = "#include \"turret.h\"\n"
                             "\n"
                             "// Fires once.\n"
                             "void Turret::fire() {}\n"
                             "\n"
                             "void Turret::update(double deltaTime) {}\n"
                             "\n"
                             "/** Cools the barrel. */\n"
                             "void Turret::cool() {}\n"
                             "\n"
                             "float Turret::range() const { return m_range; }\n"
                             "\n"
                             "bool Turret::canFire() const { return true; } "
                             "// always ready\n"
                             "\n"
                             "void Turret::create() {}\n"
                             "\n"
                             "void Turret::reload() {}\n"
                             "\n"
                             "Turret::Turret(float range) : m_range(range) {}\n"
                             "\n"
                             "void Turret::aim(float angle) {}\n";
    const std::string expected =
        "#include \"turret.h\"\n"
        "\n"
        "Turret::Turret(float range) : m_range(range) {}\n"
        "\n"
        "void Turret::create() {}\n"
        "\n"
        "void Turret::update(double deltaTime) {}\n"
        "\n"
        "void Turret::aim(float angle) {}\n"
        "\n"
        "float Turret::range() const { return m_range; }\n"
        "\n"
        "/** Cools the barrel. */\n"
        "void Turret::cool() {}\n"
        "\n"
        "void Turret::reload() {}\n"
        "\n"
        "bool Turret::canFire() const { return true; } // always ready\n"
        "\n"
        "// Fires once.\n"
        "void Turret::fire() {}\n";
    std::vector<std::string> notes;
    const std::string once = definitionOrder(text, house / "turret.cpp", notes);
    CHECK(once == expected);
    showIfDifferent(once, expected);
    CHECK(notes.empty());
    CHECK(definitionOrder(once, house / "turret.cpp", notes) == once);
    CHECK(notes.empty());

    if (identity().empty())
      break;

    const FormatResult first = formatted(house / "turret.cpp", text);
    CHECK(first.text == expected);
    CHECK(formatted(house / "turret.cpp", first.text).text == first.text);
  }

  TEST("label-less sections should give a struct's methods public access and "
       "a class's private")
  {
    lspTest::writeFile(house / "crate.h",
                       "struct Crate\n"
                       "{\n"
                       "  void open();\n"
                       "\n"
                       "private:\n"
                       "  void check();\n"
                       "};\n"
                       "class Barrel\n"
                       "{\n"
                       "  void leak();\n"
                       "\n"
                       "public:\n"
                       "  void roll();\n"
                       "};\n");
    const std::string text = "#include \"crate.h\"\n"
                             "\n"
                             "void Crate::check() {}\n"
                             "\n"
                             "void Crate::open() {}\n"
                             "\n"
                             "void Barrel::leak() {}\n"
                             "\n"
                             "void Barrel::roll() {}\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(text, house / "crate.cpp", notes) ==
          "#include \"crate.h\"\n"
          "\n"
          "void Crate::open() {}\n"
          "\n"
          "void Crate::check() {}\n"
          "\n"
          "void Barrel::roll() {}\n"
          "\n"
          "void Barrel::leak() {}\n");
    CHECK(notes.empty());
  }

  TEST("other methods whose access isn't known should keep their order")
  {
    // No header: the constructor and the hook still go first.
    const std::string guessed = "void Spawner::spawn() {}\n"
                                "\n"
                                "void Spawner::despawn() {}\n"
                                "\n"
                                "Spawner::Spawner() {}\n"
                                "\n"
                                "void Spawner::update(double deltaTime) {}\n";
    std::vector<std::string> notes;
    const std::string once =
        definitionOrder(guessed, house / "nothing.cpp", notes);
    CHECK(once == "Spawner::Spawner() {}\n"
                  "\n"
                  "void Spawner::update(double deltaTime) {}\n"
                  "\n"
                  "void Spawner::spawn() {}\n"
                  "\n"
                  "void Spawner::despawn() {}\n");
    CHECK(mentions(notes,
                   "the other methods of Spawner keep their order: no header "
                   "it can find declares Spawner"));
    notes.clear();
    CHECK(definitionOrder(once, house / "nothing.cpp", notes) == once);
    // Overloads under two accesses, and a method in an #if region.
    lspTest::writeFile(house / "lamp.h",
                       "class Lamp\n"
                       "{\n"
                       "public:\n"
                       "  void dim();\n"
                       "  void light(int level);\n"
                       "\n"
                       "private:\n"
                       "  void light();\n"
                       "#if defined(DEBUG)\n"
                       "  void dump();\n"
                       "#endif\n"
                       "};\n");
    const std::string overloads = "#include \"lamp.h\"\n"
                                  "\n"
                                  "void Lamp::light(int level) {}\n"
                                  "\n"
                                  "void Lamp::light() {}\n"
                                  "\n"
                                  "void Lamp::dim() {}\n";
    notes.clear();
    CHECK(definitionOrder(overloads, house / "lamp.cpp", notes) == overloads);
    CHECK(
        mentions(notes, "Lamp::light is declared under more than one access"));
    const std::string region = "#include \"lamp.h\"\n"
                               "\n"
                               "void Lamp::dump() {}\n"
                               "\n"
                               "void Lamp::dim() {}\n";
    notes.clear();
    CHECK(definitionOrder(region, house / "lamp.cpp", notes) == region);
    CHECK(mentions(notes, "Lamp::dump isn't declared plainly in its class"));
  }

  TEST("what no header declares should be worked out or left alone")
  {
    // A constructor in the file makes Spawner a class.
    const std::string guessed = "void Spawner::spawn() {}\n"
                                "\n"
                                "Spawner::Spawner() {}\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(guessed, house / "nothing.cpp", notes) ==
          "Spawner::Spawner() {}\n"
          "\n"
          "void Spawner::spawn() {}\n");
    // A namespace a header declares holds free functions, which keep their
    // order.
    lspTest::writeFile(house / "maths.h",
                       "namespace Maths\n"
                       "{\n"
                       "float lerp(float a, float b, float t);\n"
                       "float clamp(float x);\n"
                       "} // namespace Maths\n");
    const std::string free = "#include \"maths.h\"\n"
                             "\n"
                             "float Maths::lerp(float a, float b, float t) "
                             "{ return a; }\n"
                             "\n"
                             "float Maths::clamp(float x) { return x; }\n";
    notes.clear();
    CHECK(definitionOrder(free, house / "maths.cpp", notes) == free);
    CHECK(notes.empty());
    // Unknown, and nothing tells: the file keeps its order.
    const std::string unknown = "void Mystery::b() {}\n"
                                "\n"
                                "void Mystery::a() {}\n";
    notes.clear();
    CHECK(definitionOrder(unknown, house / "nothing.cpp", notes) == unknown);
    CHECK(mentions(notes, "Mystery is a class or a namespace"));
  }

  TEST("a definition another moved above needs first should keep the order")
  {
    const std::string text = "auto Enemy::size() { return 2; }\n"
                             "\n"
                             "Enemy::Enemy() { m_size = size(); }\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(text, house / "enemy.cpp", notes) == text);
    CHECK(mentions(notes, "uses size"));
  }

  TEST("a helper should stay put when moving it would change a call")
  {
    // helper(double) would move above b(), whose helper(2) meant another
    // overload.
    const std::string text = "void Spawner::b() { helper(2); }\n"
                             "\n"
                             "static void helper(double x) {}\n"
                             "\n"
                             "void Spawner::a() { helper(2.0); }\n"
                             "\n"
                             "Spawner::Spawner() {}\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(text, house / "spawner.cpp", notes) == text);
    CHECK(mentions(notes, "would see the helper declared after it"));
  }

  TEST("a divider comment should split a scope into parts that keep apart")
  {
    const std::string text = "// --- Doors ---\n"
                             "\n"
                             "void Door::open() {}\n"
                             "\n"
                             "Door::Door() {}\n"
                             "\n"
                             "// --- Walls ---\n"
                             "\n"
                             "void Wall::build() {}\n"
                             "\n"
                             "Wall::Wall() {}\n";
    std::vector<std::string> notes;
    CHECK(definitionOrder(text, house / "parts.cpp", notes) ==
          "// --- Doors ---\n"
          "\n"
          "Door::Door() {}\n"
          "\n"
          "void Door::open() {}\n"
          "\n"
          "// --- Walls ---\n"
          "\n"
          "Wall::Wall() {}\n"
          "\n"
          "void Wall::build() {}\n");
    CHECK(notes.empty());
    const std::string divided = "struct Door\n"
                                "{\n"
                                "  // --- Opening ---\n"
                                "  void open();\n"
                                "  void close();\n"
                                "};\n";
    CHECK(classOrder(divided, notes) == divided);
    CHECK(mentions(notes, "divided into parts"));
  }

  TEST("the safety check should compare non-blank lines, labels aside")
  {
    CHECK(sameLines("a\nb\n\nc\n", "c\n\na\n\n\nb\n"));
    CHECK(sameLines("  int x;  \n", "  int x;\n"));
    CHECK(sameLines(
        "class A\n{\n  int x;\n};\n", "class A\n{\npublic:\n  int x;\n};\n"));
    CHECK(!sameLines("a\nb\n", "a\n"));
    CHECK(!sameLines("a\nb\n", "a\nb\nb\n"));
    CHECK(!sameLines("a\nb\n", "a b\n"));
    CHECK(!sameLines("  a\n", "a\n"));
  }

  TEST("line edits should turn the old text into the new")
  {
    const auto apply = [](std::string text, const std::vector<LineEdit>& edits)
    {
      for (auto it = edits.rbegin(); it != edits.rend(); ++it)
        text.replace(it->from, it->to - it->from, it->text);

      return text;
    };
    CHECK(lineEdits("a\nb\n", "a\nb\n").empty());
    const std::vector<LineEdit> one = lineEdits("a\nb\nc\n", "a\n\nb\nc\n");
    CHECK(one.size() == 1u);

    if (one.size() == 1u)
    {
      CHECK(one[0].from == 2u);
      CHECK(one[0].to == 2u);
      CHECK(one[0].text == "\n");
    }

    CHECK(apply("a\nb", lineEdits("a\nb", "a\nb\n")) == "a\nb\n");
    CHECK(apply("x\ny\n", lineEdits("x\ny\n", "y\nx")) == "y\nx");
    std::mt19937 random(7);

    for (int round = 0; round < 200; ++round)
    {
      std::string before;
      std::string after;

      for (int line = 0; line < 30; ++line)
      {
        const std::string text(1, static_cast<char>('a' + random() % 5));

        if (random() % 4 != 0)
          before += text + "\n";

        if (random() % 4 != 0)
          after += text + "\n";
      }

      const std::vector<LineEdit> edits = lineEdits(before, after);
      CHECK(apply(before, edits) == after);

      for (std::size_t i = 1; i < edits.size(); ++i)
        CHECK(edits[i - 1].to <= edits[i].from);
    }
  }

  TEST("a process should get its input and give back its output")
  {
#if !defined(_WIN32)
    const std::string big(3 * 1024 * 1024, 'x');
    const ProcessResult echoed =
        runProcess({"cat"}, big, std::chrono::milliseconds(20000));
    CHECK(echoed.started);
    CHECK(echoed.exitCode == 0);
    CHECK(echoed.output == big);
    const ProcessResult failed = runProcess(
        {"sh", "-c", "echo oops >&2; exit 3"}, "", std::chrono::seconds(20));
    CHECK(failed.exitCode == 3);
    CHECK(failed.errors == "oops\n");
    const ProcessResult missing =
        runProcess({"sfs-no-such-program"}, "x", std::chrono::seconds(5));
    CHECK(!missing.started);
    const ProcessResult slow =
        runProcess({"sleep", "5"}, "", std::chrono::milliseconds(200));
    CHECK(slow.timedOut);
#endif
  }

  TEST(".sfs-format should be found above a file and read")
  {
    const HouseStyle style = houseStyleFor(house / "deep" / "a.cpp");
    CHECK(style.on);
    CHECK(style.root == house);
    CHECK(!style.sortFields);
    CHECK(style.exclude == std::vector<std::string>{"vendor"});
    CHECK(isExcluded(style, house / "vendor" / "lib.cpp"));
    CHECK(!isExcluded(style, house / "vendors.cpp"));
    CHECK(!houseStyleFor(scratch() / "plain" / "a.cpp").on);
    const HouseStyle odd =
        parseHouseStyle("sort-fields: yes\ncolour: blue\nexclude: a/, b\n");
    CHECK(odd.problems.size() == 2u);
    CHECK(odd.exclude == std::vector<std::string>{"a", "b"});
  }

  TEST("without .sfs-format only clang-format should run, and excluded files "
       "not at all")
  {
    if (identity().empty())
      break;

    const std::string text = fixture("blankLines.cpp.txt");
    CHECK(formatted(scratch() / "plain" / "a.cpp", text).text == text);
    const FormatResult skipped = formatted(house / "vendor" / "a.cpp", text);
    CHECK(skipped.excluded);
    CHECK(skipped.text == text);
    FormatRequest request;
    request.text = text;
    request.path = house / "a.cpp";
    request.clangFormat = (scratch() / "no-such-clang-format").string();
    const FormatResult alone = formatSource(request, lspTest::parser());
    CHECK(alone.noClangFormat);
    CHECK(alone.text == fixture("blankLines.cpp.expected.txt"));
  }

  TEST("line breaks should be kept: CRLF, and none at the end")
  {
    if (identity().empty())
      break;

    const std::string crlf = "void f()\r\n{\r\n  int x = 0;\r\n  if (x)\r\n    "
                             "x = 1;\r\n  x = 2;\r\n}";
    CHECK(
        formatted(house / "crlf.cpp", crlf).text ==
        "void f()\r\n{\r\n  int x = 0;\r\n\r\n  if (x)\r\n    x = 1;\r\n\r\n  "
        "x = 2;\r\n}");
  }

  TEST("range formatting should add blank lines only in the range, and not "
       "reorder")
  {
    if (identity().empty())
      break;

    const std::string text = "void Spawner::b()\n"
                             "{\n"
                             "  int x = 0;\n"
                             "  if (x)\n"
                             "    x = 1;\n"
                             "  x = 2;\n"
                             "  if (x)\n"
                             "    x = 3;\n"
                             "}\n"
                             "\n"
                             "Spawner::Spawner() {}\n";
    const FormatResult got = formatted(house / "range.cpp", text, 3, 5);
    CHECK(got.text == "void Spawner::b()\n"
                      "{\n"
                      "  int x = 0;\n"
                      "\n"
                      "  if (x)\n"
                      "    x = 1;\n"
                      "\n"
                      "  x = 2;\n"
                      "  if (x)\n"
                      "    x = 3;\n"
                      "}\n"
                      "\n"
                      "Spawner::Spawner() {}\n");
  }

  TEST("--format should rewrite files, and --format --check list them")
  {
    if (identity().empty())
      break;

    const std::filesystem::path tree = scratch() / "cli";
    lspTest::writeFile(tree / ".sfs-format", "exclude: vendor\n");
    lspTest::writeFile(
        tree / "src" / "playerSystem.h", fixture("playerSystem.h.txt"));
    lspTest::writeFile(tree / "src" / "tidy.cpp", "int one() { return 1; }\n");
    lspTest::writeFile(
        tree / "vendor" / "lib.cpp", fixture("blankLines.cpp.txt"));
    const std::vector<std::string> check = {
        "--check", "--clang-format", identity(), tree.string()};
    CHECK(runFormat(check) == 1);
    CHECK(readText(tree / "src" / "playerSystem.h") ==
          fixture("playerSystem.h.txt"));
    CHECK(runFormat({"--clang-format", identity(), tree.string()}) == 0);
    CHECK(readText(tree / "src" / "playerSystem.h") ==
          fixture("playerSystem.h.expected.txt"));
    CHECK(readText(tree / "vendor" / "lib.cpp") ==
          fixture("blankLines.cpp.txt"));
    CHECK(runFormat(check) == 0);
    CHECK(runFormat({"--clang-format",
                     (tree / "no-such-clang-format").string(),
                     tree.string()}) == 2);
    CHECK(runFormat({"--check"}) == 2);
  }

  TEST("with clang-format, formatting twice should change nothing")
  {
    const std::string clangFormat = findClangFormat("");

    if (clangFormat.empty())
    {
      std::cerr << "  (no clang-format: set SFS_CLANG_FORMAT to test it)\n";
      break;
    }

    const std::filesystem::path tree = scratch() / "real";
    lspTest::writeFile(tree / ".clang-format",
                       "BasedOnStyle: LLVM\n"
                       "BreakBeforeBraces: Allman\n"
                       "ColumnLimit: 120\n");
    lspTest::writeFile(tree / ".sfs-format", "\n");
    lspTest::writeFile(tree / "playerSystem.h", fixture("playerSystem.h.txt"));

    for (const auto& [name, input] :
         {std::pair<std::string, std::string>{
              "playerSystem.h", "playerSystem.h.txt"},
          {"playerSystem.cpp", "playerSystem.cpp.txt"},
          {"blankLines.cpp", "blankLines.cpp.txt"}})
    {
      FormatRequest request;
      const std::string text = fixture(input);
      request.text = text;
      request.path = tree / name;
      request.clangFormat = clangFormat;
      const FormatResult once = formatSource(request, lspTest::parser());
      request.text = once.text;
      const FormatResult twice = formatSource(request, lspTest::parser());
      CHECK(!once.clangFormatFailed);
      CHECK(!once.refused);
      CHECK(twice.text == once.text);
    }
  }

  TEST(".sfs-format's break-ternaries should be read, off by default")
  {
    CHECK(!parseHouseStyle("sort-fields: false\n").breakTernaries);
    CHECK(parseHouseStyle("break-ternaries: true\n").breakTernaries);
    CHECK(!parseHouseStyle("break-ternaries: false\n").breakTernaries);
    const HouseStyle odd = parseHouseStyle("break-ternaries: yes\n");
    CHECK(odd.problems.size() == 1u);
    CHECK(!odd.breakTernaries);
  }

  TEST(".sfs-format's clang-format pin should be read, and need a version")
  {
    CHECK(parseHouseStyle("sort-fields: false\n").clangFormatVersion.empty());
    CHECK(parseHouseStyle("clang-format: 17.0.6\n").clangFormatVersion ==
          "17.0.6");
    const HouseStyle odd = parseHouseStyle("clang-format: latest\n");
    CHECK(odd.problems.size() == 1u);
    CHECK(odd.clangFormatVersion.empty());
  }

  TEST("a clang-format version should match only exactly")
  {
    const std::string pinned = "17.0.6";
    CHECK(isClangFormatVersion(
        "clang-format version 17.0.6 (https://x)\n", pinned));
    CHECK(isClangFormatVersion("Ubuntu clang-format version 17.0.6", pinned));
    CHECK(!isClangFormatVersion("clang-format version 17.0.60\n", pinned));
    CHECK(!isClangFormatVersion("clang-format version 17.0.6.1\n", pinned));
    CHECK(!isClangFormatVersion("clang-format version 23.1.5\n", pinned));
    CHECK(!isClangFormatVersion("", pinned));
  }

  TEST("a pinned clang-format should be the hook's copy, and nothing else")
  {
#if defined(_WIN32)
    break;
#endif
    if (std::getenv("SFS_CLANG_FORMAT"))
      break;

    // A stand-in installed where the pre-commit hook installs the pinned
    // version, in a repo's .git; it reports its version and changes nothing.
    const std::filesystem::path repo = scratch() / "pinned";
    const std::filesystem::path installed =
        repo / ".git" / "clang-format-9.9.9" / "bin" / "clang-format";
    lspTest::writeFile(installed,
                       "#!/bin/sh\n"
                       "if [ \"$1\" = --version ]; then\n"
                       "  echo 'clang-format version 9.9.9 (stand-in)'\n"
                       "else\n"
                       "  exec cat\n"
                       "fi\n");
    std::filesystem::permissions(installed,
                                 std::filesystem::perms::owner_all,
                                 std::filesystem::perm_options::add);

    CHECK(findClangFormat("", "9.9.9", repo / "engine") == installed.string());
    // Another version is never used in its place.
    CHECK(findClangFormat("", "9.9.8", repo / "engine").empty());
    // A name given outright is used as it is.
    CHECK(findClangFormat(installed.string(), "9.9.8", repo) ==
          installed.string());

    // A worktree's .git is a file; the copy is in the shared git folder.
    const std::filesystem::path worktree = scratch() / "worktree";
    const std::filesystem::path own = repo / ".git" / "worktrees" / "wt";
    lspTest::writeFile(worktree / ".git", "gitdir: " + own.string() + "\n");
    lspTest::writeFile(own / "commondir", "../..\n");
    CHECK(findClangFormat("", "9.9.9", worktree) == installed.string());

    // A tree pinning a version that isn't there is left as it is.
    lspTest::writeFile(repo / ".sfs-format", "clang-format: 9.9.8\n");
    const std::string text = "int  main( ) { return 0; }\n";
    FormatRequest request;
    request.text = text;
    request.path = repo / "main.cpp";
    const FormatResult missing = formatSource(request, lspTest::parser());
    CHECK(missing.noClangFormat);
    CHECK(missing.pinnedClangFormat == "9.9.8");
    CHECK(missing.text == text);
    CHECK(
        mentions(missing.notes, "clang-format 9.9.8, which .sfs-format pins"));

    lspTest::writeFile(repo / ".sfs-format", "clang-format: 9.9.9\n");
    const FormatResult found = formatSource(request, lspTest::parser());
    CHECK(!found.noClangFormat);
    CHECK(found.pinnedClangFormat.empty());
  }

  // The ternary pass needs a real clang-format: it reads its settings and
  // asks it how tokens are spaced.
  const std::string realClangFormat = findClangFormat("");
  const std::filesystem::path ternaries = scratch() / "ternaries";
  lspTest::writeFile(ternaries / ".clang-format",
                     "BasedOnStyle: LLVM\n"
                     "BreakBeforeBraces: Allman\n"
                     "ColumnLimit: 80\n");
  lspTest::writeFile(
      ternaries / "on" / ".sfs-format", "break-ternaries: true\n");
  lspTest::writeFile(ternaries / "off" / ".sfs-format", "sort-fields: false\n");
  const auto withClangFormat =
      [&](const std::string& folder, std::string_view text)
  {
    FormatRequest request;
    request.text = text;
    request.path = ternaries / folder / "door.cpp";
    request.clangFormat = realClangFormat;
    return formatSource(request, lspTest::parser());
  };
  // Wraps a function body's lines in a function, so each case reads alone.
  const auto inFunction = [](std::string_view body) {
    return "void open(bool ready, int count)\n{\n" + std::string(body) + "}\n";
  };

  TEST("a long ternary should break before ? and :, two spaces in, wherever "
       "it's a statement's whole value")
  {
    if (realClangFormat.empty())
      break;

    const std::string input = inFunction(
        "  const char* label = ready ? \"the player is ready to go\" : \"still "
        "waiting for the player\";\n"
        "  label = count > 3 ? \"more enemies than the door can hold\" : \"few "
        "enough enemies\";\n"
        "  count += ready ? spawnEnemiesAtTheDoor(count, count) : "
        "closeTheDoorBehindThem(count);\n"
        "  return ready ? openTheDoorFor(count, \"with a fairly long "
        "message\") "
        ": closeTheDoor(count);\n");
    const FormatResult got = withClangFormat("on", input);
    const std::string expected = inFunction(
        "  const char *label = ready\n"
        "    ? \"the player is ready to go\"\n"
        "    : \"still waiting for the player\";\n"
        "  label = count > 3\n"
        "    ? \"more enemies than the door can hold\"\n"
        "    : \"few enough enemies\";\n"
        "  count += ready\n"
        "    ? spawnEnemiesAtTheDoor(count, count)\n"
        "    : closeTheDoorBehindThem(count);\n"
        "  return ready\n"
        "    ? openTheDoorFor(count, \"with a fairly long message\")\n"
        "    : closeTheDoor(count);\n");
    CHECK(got.text == expected);
    showIfDifferent(got.text, expected);
    CHECK(got.notes.empty());
  }

  TEST("a member's initial value should break the same way")
  {
    if (realClangFormat.empty())
      break;

    const FormatResult got = withClangFormat(
        "on",
        "struct Door\n"
        "{\n"
        "  float speed = openingQuicklyForThePlayer ? openingSpeedFor(width) : "
        "closingSpeedFor(width);\n"
        "};\n");
    const std::string expected = "struct Door\n"
                                 "{\n"
                                 "  float speed = openingQuicklyForThePlayer\n"
                                 "    ? openingSpeedFor(width)\n"
                                 "    : closingSpeedFor(width);\n"
                                 "};\n";
    CHECK(got.text == expected);
    showIfDifferent(got.text, expected);
  }

  TEST("a ternary that fits should stay on one line")
  {
    if (realClangFormat.empty())
      break;

    const std::string input = inFunction("  const int small = ready ? 1 : 2;\n"
                                         "  return ready ? count : 0;\n");
    CHECK(withClangFormat("on", input).text == input);
  }

  TEST("a branch too long for its line should keep clang-format's wrapping")
  {
    if (realClangFormat.empty())
      break;

    const FormatResult got = withClangFormat(
        "on",
        inFunction(
            "  const int wide = ready ? spawnEnemiesAtTheDoor("
            "firstArgumentValue, secondArgumentValue, thirdArgumentValue) "
            ": 0;\n"));
    const std::string expected =
        inFunction("  const int wide = ready\n"
                   "    ? spawnEnemiesAtTheDoor(firstArgumentValue, "
                   "secondArgumentValue,\n"
                   "                            thirdArgumentValue)\n"
                   "    : 0;\n");
    CHECK(got.text == expected);
    showIfDifferent(got.text, expected);

    for (std::size_t at = 0; at < got.text.size();)
    {
      const std::size_t end = got.text.find('\n', at);
      CHECK(end - at <= 80u);
      at = end + 1;
    }
  }

  TEST("? and : in strings should be text, and a comment should leave the "
       "ternary to clang-format")
  {
    if (realClangFormat.empty())
      break;

    const FormatResult strings = withClangFormat(
        "on",
        inFunction("  const char* odd = ready ? \"a ? and a : in a string\" : "
                   "\"another: with ? too, and more\";\n"));
    const std::string expected =
        inFunction("  const char *odd = ready\n"
                   "    ? \"a ? and a : in a string\"\n"
                   "    : \"another: with ? too, and more\";\n");
    CHECK(strings.text == expected);
    showIfDifferent(strings.text, expected);

    const std::string commented = inFunction(
        "  const int inside = ready ? spawnEnemiesAtTheDoor(first, second) /* "
        "a ? b : c */ : 0;\n"
        "  const int after = ready ? spawnEnemiesAtTheDoor(first, second) : "
        "count + 100; // a ? b : c\n");
    CHECK(withClangFormat("on", commented).text ==
          withClangFormat("off", commented).text);
  }

  TEST("ternaries in arguments, nested ones and those inside expressions "
       "should be left to clang-format")
  {
    if (realClangFormat.empty())
      break;

    const std::string input = inFunction(
        "  spawn(ready ? \"a long argument for the call to take\" : \"another "
        "long one here\", 2);\n"
        "  const int nested = ready ? (count > 2 ? count * 2 + 100 : count * 3 "
        "+ 200) : 1;\n"
        "  const int sum = count + (ready ? spawnEnemiesAtTheDoor(count, "
        "count) "
        ": 100);\n");
    const FormatResult on = withClangFormat("on", input);
    CHECK(on.text == withClangFormat("off", input).text);
    CHECK(on.text.find("\n    ?") == std::string::npos);
  }

  TEST("break-ternaries should be off without the key, and formatting with it "
       "twice should change nothing")
  {
    if (realClangFormat.empty())
      break;

    const std::string input = inFunction(
        "  const char* label = ready ? \"the player is ready to go\" : \"still "
        "waiting for the player\";\n"
        "  const int wide = ready ? spawnEnemiesAtTheDoor(firstValue, "
        "secondArgumentValue, thirdArgumentValue) : 0;\n"
        "  return ready ? openTheDoorFor(count, \"with a fairly long "
        "message\") "
        ": closeTheDoor(count);\n");
    const FormatResult off = withClangFormat("off", input);
    CHECK(off.text.find("\n    ?") == std::string::npos);
    CHECK(off.text.find("label =\n") != std::string::npos);

    const FormatResult once = withClangFormat("on", input);
    const FormatResult twice = withClangFormat("on", once.text);
    CHECK(once.text != off.text);
    CHECK(once.text.find("\n    ? ") != std::string::npos);
    CHECK(twice.text == once.text);
    showIfDifferent(twice.text, once.text);
  }

  TEST("range formatting should break ternaries only in the range")
  {
    if (realClangFormat.empty())
      break;

    const std::string input = inFunction(
        "  const char* first = ready ? \"the player is ready to go\" : \"still "
        "waiting for the player\";\n"
        "  const char* second = ready ? \"the player is ready to go\" : "
        "\"still "
        "waiting for the player\";\n");
    FormatRequest request;
    request.text = input;
    request.path = ternaries / "on" / "door.cpp";
    request.clangFormat = realClangFormat;
    request.firstLine = 4;
    request.lastLine = 4;
    const FormatResult got = formatSource(request, lspTest::parser());
    CHECK(got.text.find("first = ready ? \"the player") != std::string::npos);
    CHECK(got.text.find("second = ready\n    ? \"the player") !=
          std::string::npos);
  }

  std::error_code error;
  std::filesystem::remove_all(scratch(), error);
  return testing::report("lspFormatTests");
}
