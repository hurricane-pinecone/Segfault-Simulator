// The New Script templates: what they write, and (the templates written,
// reflected and compiled at the build by scriptTemplatesWriter: a template
// that doesn't compile fails the build) that every type they declare is what
// it should be once registered.
#include "../../engine/tests/testHarness.h"
#include "engine/core/events/eventTraits.h"
#include "engine/core/reflection/reflection.h"
#include "registerTemplateScripts.h"
#include "scripting/scriptTemplates.h"
#include "TemplateEntityNewsEvent.h"
#include "TemplateHolder.h"
#include "TemplateNewsEvent.h"
#include "TemplateRequest.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <type_traits>

namespace fs = std::filesystem;
using scriptTemplates::Kind;
using sfs::reflect::TypeKind;

namespace
{
template <typename T>
constexpr sfs::detail::EventKind EVENT_KIND = sfs::detail::EventTraits<T>::kind;

std::string read(const fs::path& file)
{
  std::ifstream in(file);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

const sfs::reflect::TypeInfo* registered(const std::string& name, TypeKind kind)
{
  const sfs::reflect::TypeInfo* type = sfs::reflect::types().find(name);
  return type && type->kind == kind ? type : nullptr;
}
} // namespace

// The events are compile-time types only: their traits say what they are.
static_assert(EVENT_KIND<TemplateNewsEvent> == sfs::detail::EventKind::News);
static_assert(EVENT_KIND<TemplateEntityNewsEvent> ==
              sfs::detail::EventKind::EntityNews);
static_assert(EVENT_KIND<TemplateRequest> == sfs::detail::EventKind::Request);
static_assert(EVENT_KIND<TemplateResponse> == sfs::detail::EventKind::Response);
static_assert(std::is_same_v<sfs::detail::EventTraits<TemplateRequest>::Success,
                             TemplateResponse>);

int main()
{
  tests::registerTemplateScripts(sfs::reflect::types());

  TEST("every template's type should register as its kind")
  {
    CHECK(registered("TemplateGameObjectScript", TypeKind::GameObject));
    CHECK(registered("TemplateSystem", TypeKind::System));
    CHECK(registered("TemplateService", TypeKind::Service));
    CHECK(registered(
        "TemplateScriptableObjectTemplate", TypeKind::ScriptableObject));

    const sfs::reflect::TypeInfo* component =
        registered("TemplateComponent", TypeKind::Component);
    CHECK(component && !component->tag && !component->relation);
    const sfs::reflect::TypeInfo* tag =
        registered("TemplateTag", TypeKind::Component);
    CHECK(tag && tag->tag);
    const sfs::reflect::TypeInfo* relation =
        registered("TemplateRelationship", TypeKind::Component);
    CHECK(relation && relation->relation);
    CHECK(registered("TemplateValueStruct", TypeKind::Struct));

    // The enum, as a field holds it.
    const sfs::reflect::TypeInfo* holder =
        registered("TemplateHolder", TypeKind::Component);
    CHECK(holder && holder->fields.size() == 3);

    if (holder && holder->fields.size() == 3)
    {
      const sfs::reflect::FieldInfo& choice = holder->fields[0];
      CHECK(choice.kind == sfs::reflect::FieldKind::Enum);
      CHECK(choice.enumType && choice.enumType->values.size() == 2);
      CHECK(holder->fields[1].kind == sfs::reflect::FieldKind::Struct);
      CHECK(holder->fields[2].kind == sfs::reflect::FieldKind::List);
    }
  }

  TEST("a request's response should be named after it")
  {
    CHECK(scriptTemplates::responseName("OpenDoorRequest") ==
          "OpenDoorResponse");
    CHECK(scriptTemplates::responseName("Search") == "SearchResponse");
    const std::string text =
        scriptTemplates::source(Kind::Request, "OpenDoorRequest");
    CHECK(text.find("struct [[sfs::event_response]] OpenDoorResponse") !=
          std::string::npos);
    CHECK(
        text.find("[[sfs::event_request(OpenDoorResponse)]] OpenDoorRequest") !=
        std::string::npos);
  }

  TEST("every kind should be listed once, with a label")
  {
    for (const Kind kind : scriptTemplates::kinds())
      CHECK(std::string(scriptTemplates::label(kind)).size() > 0);

    CHECK(scriptTemplates::kinds().size() == 12);
    CHECK(scriptTemplates::startsGroup(Kind::Component));
    CHECK(!scriptTemplates::startsGroup(Kind::System));
  }

  TEST("create() should write the file, and refuse a bad name or one taken, "
       "a request's response's and a registered type's included")
  {
    const fs::path scripts = fs::temp_directory_path() / "sfs-templates-test";
    fs::remove_all(scripts);
    fs::create_directories(scripts / "events");
    const auto made = scriptTemplates::create(
        Kind::Component, "Health", scripts, scripts / "components");
    CHECK(made && *made == scripts / "components" / "Health.h");
    CHECK(made && read(*made).find("struct [[sfs::component]] Health") !=
                      std::string::npos);

    CHECK(!scriptTemplates::create(Kind::Tag, "Health", scripts, scripts));
    CHECK(!scriptTemplates::create(Kind::Tag, "9Lives", scripts, scripts));
    std::ofstream(scripts / "events" / "OpenDoorResponse.h") << "";
    CHECK(!scriptTemplates::create(
        Kind::Request, "OpenDoorRequest", scripts, scripts));
    CHECK(!fs::exists(scripts / "OpenDoorRequest.h"));

    // A type of that name registered from a file named otherwise.
    sfs::reflect::TypeInfo taken;
    taken.key = "Taken";
    sfs::reflect::types().add(taken);
    CHECK(!scriptTemplates::create(Kind::Component, "Taken", scripts, scripts));
    CHECK(!fs::exists(scripts / "Taken.h"));
    fs::remove_all(scripts);
  }

  return testing::report("scriptTemplatesTests");
}
