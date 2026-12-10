#include "../../testHarness.h"
#include "engine/core/scripting/iLuaConfigurable.h"
#include "engine/core/scripting/luaSchema.h"
#include "engine/core/scripting/luaScripting.h"
#include "engine/core/util/random.h"

#include <stdexcept>
#include <string>

namespace
{
// A configurable, for the ILuaConfigurable and schema path end to end.
struct Range2
{
  float min = 0.0f;
  float max = 0.0f;
};

struct TestConfig : sfs::ILuaConfigurable
{
  int count = 1;
  float speed = 2.0f;
  bool flag = false;
  Range2 span;
  int changedCount = 0;

  std::string luaConfigName() const override { return "cfg"; }

  sfs::LuaSchema luaConfigSchema() const override
  {
    return {
        sfs::field("count", &TestConfig::count, "int"),
        sfs::field("speed", &TestConfig::speed, "float"),
        sfs::field("flag", &TestConfig::flag, "bool"),
        sfs::rangeField("span", &TestConfig::span, "range"),
    };
  }

  void* luaConfigData() override { return this; }
  void onLuaConfigChanged() override { ++changedCount; }
};

bool contains(const std::string& haystack, const std::string& needle)
{
  return haystack.find(needle) != std::string::npos;
}
} // namespace

int main()
{
  sfs::LuaScripting vm;

  TEST("the VM should initialise") { CHECK(vm.init()); }

  TEST("eval and evalRepl should handle expressions and report errors")
  {
    CHECK(vm.evalRepl("return 1 + 1") == "2");
    CHECK(contains(vm.evalRepl("return 1 +"), "error:"));
    CHECK(contains(vm.evalRepl("error('boom')"), "boom"));
    CHECK(vm.eval("x = 5").empty());
    CHECK(vm.evalRepl("return x") == "5");
  }

  TEST("the execution guard should abort an infinite loop")
  {
    CHECK(contains(vm.evalRepl("while true do end"), "error:"));
    CHECK(vm.evalRepl(
              "local s = 0; for i = 1, 1000 do s = s + i end; return s") ==
          "500500");
  }

  TEST("the sandbox should hide unsafe globals")
  {
    CHECK(vm.evalRepl("return load") == "nil");
    CHECK(vm.evalRepl("return loadfile") == "nil");
    CHECK(vm.evalRepl("return dofile") == "nil");
    CHECK(vm.evalRepl("return io") == "nil");
    CHECK(vm.evalRepl("return os") == "nil");
  }

  TEST("a bound function should run and contain a thrown exception")
  {
    int counter = 0;
    vm.bind("inc", [&counter] { ++counter; });
    vm.eval("inc(); inc()");
    CHECK(counter == 2);

    vm.bind("boom", [] { throw std::runtime_error("kaboom"); });
    CHECK(contains(vm.evalRepl("boom()"), "kaboom"));
  }

  TestConfig cfg;

  TEST("a configurable should round-trip through its generated table")
  {
    vm.registerConfig(cfg);
    CHECK(vm.eval("cfg.set{ count = 5, speed = 3.5, flag = true, "
                  "spanMin = 1, spanMax = 2 }")
              .empty());
    CHECK(cfg.count == 5);
    CHECK(cfg.flag == true);
    CHECK(cfg.span.min == 1.0f && cfg.span.max == 2.0f);
    CHECK(cfg.changedCount == 1);
    CHECK(vm.evalRepl("return cfg.get().count") == "5");
    CHECK(contains(vm.evalRepl("return cfg.options.count"), "int"));
  }

  TEST("unregister should neutralise a lingering reference")
  {
    vm.eval("saved = cfg");
    vm.unregisterConfig(cfg);
    CHECK(vm.evalRepl("return cfg") == "nil");
    CHECK(vm.evalRepl("return saved.get().count") == "nil");
  }

  TEST("the memory cap should turn a huge allocation into an error")
  {
    sfs::LuaScripting memVm;
    CHECK(memVm.init());
    memVm.setMemoryLimit(4 * 1024 * 1024);
    const std::string r =
        memVm.evalRepl("return string.rep('x', 50 * 1024 * 1024)");
    CHECK(contains(r, "error:"));
    CHECK(memVm.memoryUsed() <= 4 * 1024 * 1024);
  }

  TEST("the output cap should truncate a giant print")
  {
    sfs::LuaScripting outVm;
    CHECK(outVm.init());
    outVm.setOutputLimit(128);
    const std::string r = outVm.evalRepl("print(string.rep('x', 5000))");
    CHECK(contains(r, "truncated"));
    CHECK(r.size() < 5000);
  }

  TEST("math.random should follow the engine's random seed")
  {
    const std::string draws =
        "return math.random(1, 1000000), math.random(1, 1000000)";

    sfs::random::seed(7);
    sfs::LuaScripting first;
    CHECK(first.init());
    const std::string firstDraws = first.evalRepl(draws);

    sfs::random::seed(7);
    sfs::LuaScripting again;
    CHECK(again.init());
    CHECK(again.evalRepl(draws) == firstDraws);

    sfs::random::seed(8);
    sfs::LuaScripting other;
    CHECK(other.init());
    CHECK(other.evalRepl(draws) != firstDraws);
  }

  TEST("pairs should go over string keys in the same order in every VM")
  {
    const std::string order =
        "local t = {} "
        "for i = 1, 64 do t['key' .. i] = i end "
        "local keys = {} "
        "for key in pairs(t) do keys[#keys + 1] = key end "
        "return table.concat(keys, ',')";

    sfs::LuaScripting first;
    CHECK(first.init());
    sfs::LuaScripting second;
    CHECK(second.init());
    CHECK(first.evalRepl(order) == second.evalRepl(order));
  }

  return testing::report("luaTests");
}
