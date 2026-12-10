// Stands in for sfs-codegen: writes the registration and the "real" traits
// only when they differ, as codegen does, reading its arguments as codegen
// does, response files (@file) included.
#include <cstddef>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace
{

void writeIfChanged(const char* path, const std::string& text)
{
  std::string was;

  if (FILE* in = std::fopen(path, "rb"))
  {
    char buffer[512];
    std::size_t read = 0;

    while ((read = std::fread(buffer, 1, sizeof buffer, in)) > 0)
      was.append(buffer, read);

    std::fclose(in);
  }

  if (was == text)
    return;

  if (FILE* out = std::fopen(path, "wb"))
  {
    std::fputs(text.c_str(), out);
    std::fclose(out);
  }
}

} // namespace

int main(int argc, char** argv)
{
  std::vector<std::string> arguments;

  for (int i = 1; i < argc; ++i)
  {
    const std::string arg = argv[i];

    if (arg.empty() || arg[0] != '@')
    {
      arguments.push_back(arg);
      continue;
    }

    std::ifstream file(arg.substr(1));
    std::string line;

    while (std::getline(file, line))
      if (!line.empty())
        arguments.push_back(line);
  }

  for (std::size_t i = 0; i + 1 < arguments.size(); ++i)
    if (arguments[i] == "--event-traits")
      writeIfChanged(
          arguments[i + 1].c_str(), "#pragma once\n#define REAL_TRAITS 1\n");
    else if (arguments[i] == "--output")
      writeIfChanged(arguments[i + 1].c_str(), "void fixtureRegister() {}\n");

  return 0;
}
