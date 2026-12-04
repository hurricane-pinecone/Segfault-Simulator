// Writes every New Script template into a folder, as the editor's New Script
// dialog does, for scriptTemplatesTests to reflect and compile (see
// CMakeLists.txt). Each is named "Template" + its kind's label.
#include "scripting/scriptTemplates.h"

#include <cctype>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace
{
/** The class name scriptTemplatesTests expects for a kind. */
std::string nameOf(scriptTemplates::Kind kind)
{
  // Its response is then TemplateResponse.
  if (kind == scriptTemplates::Kind::Request)
    return "TemplateRequest";

  std::string name = "Template";

  for (const char* c = scriptTemplates::label(kind); *c; ++c)
    if (std::isalnum(static_cast<unsigned char>(*c)))
      name += *c;

  return name;
}
} // namespace

int main(int argc, char** argv)
{
  if (argc != 2)
  {
    std::fprintf(stderr, "usage: scriptTemplatesWriter <folder>\n");
    return 1;
  }

  const std::filesystem::path folder = argv[1];
  std::error_code error;
  std::filesystem::remove_all(folder, error);
  std::filesystem::create_directories(folder);

  for (const scriptTemplates::Kind kind : scriptTemplates::kinds())
    if (!scriptTemplates::create(kind, nameOf(kind), folder, folder))
      return 1;

  return 0;
}
