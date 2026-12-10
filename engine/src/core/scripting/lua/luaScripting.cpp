#include "engine/core/scripting/luaScripting.h"

#include "engine/core/Color/Color.h"
#include "engine/core/logger/logger.h"
#include "engine/core/scripting/iLuaApi.h"
#include "engine/core/scripting/iLuaConfigurable.h"
#include "engine/core/scripting/luaSchema.h"
#include "engine/core/util/random.h"
#include "luaC.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{

/**
 * Lua's `print(...)` and `sfs.log(...)`: the arguments as text, tab-separated
 * as Lua's own print writes them, to the host's captured output and the log.
 * @param L the state
 * @return the number of results (none)
 */
int luaLog(lua_State* L)
{
  const int n = lua_gettop(L);
  std::string line;

  for (int i = 1; i <= n; ++i)
  {
    if (i > 1)
      line += "\t";

    const char* s = luaL_tolstring(L, i, nullptr);
    line += s ? s : "";
    lua_pop(L, 1);
  }

  auto* self = *static_cast<LuaScripting**>(lua_getextraspace(L));

  if (self)
    self->logLine(line);

  return 0;
}

/**
 * Runs a bound function's body, turning a C++ exception into a Lua error.
 * Lua is built as C, and an exception crossing its longjmp frames is
 * undefined behaviour; the body has unwound before luaL_error jumps.
 * @param L the state
 * @param body the body, returning its number of results
 * @return the body's number of results (luaL_error doesn't return)
 */
template <typename Fn>
int guarded(lua_State* L, Fn&& body)
{
  try
  {
    return body();
  }
  catch (const std::exception& e)
  {
    return luaL_error(L, "%s", e.what());
  }
  catch (...)
  {
    return luaL_error(L, "unknown C++ exception in bound function");
  }
}

/**
 * Lua's allocator, with a budget: it counts the bytes in use and refuses an
 * allocation that would go past the cap, which Lua reports as an
 * out-of-memory error that pcall catches.
 * @param ud the host's LuaMemoryUsage
 * @param ptr the block to resize or free; null for a new one
 * @param osize the block's size; with no block, a Lua type tag instead
 * @param nsize the size wanted; 0 frees the block
 * @return the block; null when freed or refused
 */
void* cappedAlloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
  auto* mem = static_cast<LuaMemoryUsage*>(ud);
  const size_t oldSize = ptr ? osize : 0;

  if (nsize == 0)
  {
    std::free(ptr);
    mem->used -= oldSize;
    return nullptr;
  }

  if (mem->cap > 0 && nsize > oldSize &&
      mem->used + (nsize - oldSize) > mem->cap)
    return nullptr;

  void* block = std::realloc(ptr, nsize);

  // A failed realloc leaves the old block as it was.
  if (block)
    mem->used = mem->used - oldSize + nsize;

  return block;
}

/**
 * The instruction-count hook: stops a chunk that runs past its budget (an
 * endless loop) instead of hanging the thread or the browser tab.
 * @param L the state
 */
void instructionGuard(lua_State* L, lua_Debug* /*ar*/)
{
  luaL_error(L,
             "execution aborted: instruction budget exceeded (possible "
             "infinite loop)");
}

/**
 * Logs an unprotected Lua error, which Lua then aborts on. Every entry point
 * runs under lua_pcall, so it should never be called.
 * @param L the state
 * @return nothing Lua uses
 */
int panicHandler(lua_State* L)
{
  const char* msg = lua_tostring(L, -1);
  LOG_ERROR(std::string("Lua PANIC: ") + (msg ? msg : "unknown error"));
  return 0;
}

/**
 * Calls a function bound with no arguments (its std::function is the
 * closure's upvalue).
 * @param L the state
 * @return the number of results (none)
 */
int callVoid(lua_State* L)
{
  auto* fn = static_cast<std::function<void()>*>(
      lua_touserdata(L, lua_upvalueindex(1)));
  return guarded(L,
                 [&]
                 {
                   if (fn && *fn)
                     (*fn)();

                   return 0;
                 });
}

/**
 * Calls a function bound with one number (its std::function is the closure's
 * upvalue); a missing argument is 0.
 * @param L the state
 * @return the number of results (none)
 */
int callNumber(lua_State* L)
{
  auto* fn = static_cast<std::function<void(double)>*>(
      lua_touserdata(L, lua_upvalueindex(1)));
  return guarded(L,
                 [&]
                 {
                   if (fn && *fn)
                     (*fn)(luaL_optnumber(L, 1, 0.0));

                   return 0;
                 });
}

/**
 * Calls a function bound with two numbers (its std::function is the
 * closure's upvalue); a missing argument is 0.
 * @param L the state
 * @return the number of results (none)
 */
int callNumber2(lua_State* L)
{
  auto* fn = static_cast<std::function<void(double, double)>*>(
      lua_touserdata(L, lua_upvalueindex(1)));
  return guarded(L,
                 [&]
                 {
                   if (fn && *fn)
                     (*fn)(
                         luaL_optnumber(L, 1, 0.0), luaL_optnumber(L, 2, 0.0));

                   return 0;
                 });
}

/**
 * The configurable a config table's get or set closure stands for. The
 * upvalue is a slot that unregisterConfig() empties, so a closure Lua still
 * holds reads nothing and writes nothing once its configurable is gone.
 * @param L the state, in the closure
 * @return the configurable; null once it's unregistered
 */
ILuaConfigurable* configUpvalue(lua_State* L)
{
  auto* slot =
      static_cast<ILuaConfigurable**>(lua_touserdata(L, lua_upvalueindex(1)));
  return slot ? *slot : nullptr;
}

/**
 * A config table's get(): its configurable's values as a table (empty once
 * it's unregistered).
 * @param L the state
 * @return the number of results (one)
 */
int configGet(lua_State* L)
{
  return guarded(L,
                 [&]
                 {
                   ILuaConfigurable* config = configUpvalue(L);

                   if (config)
                     luaschema::pushValues(
                         L, config->luaConfigData(), config->luaConfigSchema());
                   else
                     lua_newtable(L);

                   return 1;
                 });
}

/**
 * A config table's set(table): writes the table's values into its
 * configurable and tells it they changed.
 * @param L the state
 * @return the number of results (none)
 */
int configSet(lua_State* L)
{
  return guarded(
      L,
      [&]
      {
        ILuaConfigurable* config = configUpvalue(L);

        if (!config)
          return 0;

        luaL_checktype(L, 1, LUA_TTABLE);
        luaschema::readTable(
            L, 1, config->luaConfigData(), config->luaConfigSchema());
        config->onLuaConfigChanged();
        return 0;
      });
}

/**
 * The indent of a nesting depth in the console's printed values.
 * @param depth the depth
 * @return two spaces a level
 */
std::string indentOf(int depth)
{
  return std::string(static_cast<std::size_t>(depth) * 2, ' ');
}

/**
 * A Lua value as the console shows it: scalars plainly, strings quoted,
 * tables one entry a line and indented, so a long result stays narrow enough
 * for the console's panel.
 * @param L the state
 * @param idx the value's stack index
 * @param depth its nesting depth (tables past 4 deep print as text)
 * @return the text
 */
std::string valueToString(lua_State* L, int idx, int depth)
{
  const int type = lua_type(L, idx);

  if (type == LUA_TSTRING)
    return std::string("\"") + lua_tostring(L, idx) + "\"";

  if (type == LUA_TFUNCTION)
    return "function";

  if (type == LUA_TTABLE && depth < 4)
  {
    const int table = lua_absindex(L, idx);
    std::string body;
    lua_pushnil(L);

    while (lua_next(L, table) != 0)
    {
      // Only a string key is printed: lua_tostring on any other converts it
      // in place, which breaks lua_next.
      body += indentOf(depth + 1);

      if (lua_type(L, -2) == LUA_TSTRING)
      {
        body += lua_tostring(L, -2);
        body += " = ";
      }

      body += valueToString(L, -1, depth + 1);
      body += ",\n";
      lua_pop(L, 1);
    }

    if (body.empty())
      return "{}";

    return "{\n" + body + indentOf(depth) + "}";
  }

  const char* str = luaL_tolstring(L, idx, nullptr);
  std::string out = str ? str : "";
  lua_pop(L, 1);
  return out;
}

/**
 * A dotted path's names ("sfs.colors" to "sfs", "colors").
 * @param path the path
 * @return its names, in order
 */
std::vector<std::string> splitPath(const std::string& path)
{
  std::vector<std::string> parts;
  std::size_t start = 0;

  while (start <= path.size())
  {
    const std::size_t dot = path.find('.', start);

    if (dot == std::string::npos)
    {
      parts.push_back(path.substr(start));
      break;
    }

    parts.push_back(path.substr(start, dot - start));
    start = dot + 1;
  }

  return parts;
}

/**
 * Seeds Lua's math.random from the engine's random source (sfs::random),
 * which a deterministic run seeds, where Lua's own seed mixes the time and an
 * address.
 * @param L the state, with the math library open
 */
void seedMathRandom(lua_State* L)
{
  lua_getglobal(L, LUA_MATHLIBNAME);
  lua_getfield(L, -1, "randomseed");
  lua_pushinteger(L, static_cast<lua_Integer>(random::next()));
  lua_pushinteger(L, static_cast<lua_Integer>(random::next()));

  if (lua_pcall(L, 2, 0, 0) != LUA_OK)
  {
    LOG_WARN("Lua: math.random couldn't be seeded; it keeps Lua's own seed");
    lua_pop(L, 1);
  }

  lua_pop(L, 1);
}

/**
 * Sets colors[name] = {r, g, b, a} in the table on top of the stack.
 * @param L the state
 * @param name the colour's name
 * @param c the colour
 */
void setColorField(lua_State* L, const char* name, const Color& c)
{
  lua_newtable(L);
  lua_pushinteger(L, c.r);
  lua_setfield(L, -2, "r");
  lua_pushinteger(L, c.g);
  lua_setfield(L, -2, "g");
  lua_pushinteger(L, c.b);
  lua_setfield(L, -2, "b");
  lua_pushinteger(L, c.a);
  lua_setfield(L, -2, "a");
  lua_setfield(L, -2, name);
}

} // namespace

LuaScripting::LuaScripting() = default;

LuaScripting::~LuaScripting()
{
  if (m_state)
    lua_close(m_state);
}

void LuaScripting::bind(const std::string& name, std::function<void()> fn)
{
  if (!m_state)
    return;

  m_voidCallbacks.push_back(
      std::make_unique<std::function<void()>>(std::move(fn)));
  lua_pushlightuserdata(m_state, m_voidCallbacks.back().get());
  lua_pushcclosure(m_state, &callVoid, 1);
  lua_setglobal(m_state, name.c_str());
}

void LuaScripting::bind(const std::string& name, std::function<void(double)> fn)
{
  if (!m_state)
    return;

  m_numberCallbacks.push_back(
      std::make_unique<std::function<void(double)>>(std::move(fn)));
  lua_pushlightuserdata(m_state, m_numberCallbacks.back().get());
  lua_pushcclosure(m_state, &callNumber, 1);
  lua_setglobal(m_state, name.c_str());
}

void LuaScripting::bind(const std::string& name,
                        std::function<void(double, double)> fn)
{
  if (!m_state)
    return;

  m_number2Callbacks.push_back(
      std::make_unique<std::function<void(double, double)>>(std::move(fn)));
  lua_pushlightuserdata(m_state, m_number2Callbacks.back().get());
  lua_pushcclosure(m_state, &callNumber2, 1);
  lua_setglobal(m_state, name.c_str());
}

std::string LuaScripting::eval(const std::string& source)
{
  if (!m_state)
    return "Lua VM not initialised";

  armExecutionGuard();

  if (luaL_loadstring(m_state, source.c_str()) != LUA_OK ||
      lua_pcall(m_state, 0, 0, 0) != LUA_OK)
  {
    const char* err = lua_tostring(m_state, -1);
    std::string message = err ? err : "unknown Lua error";
    lua_pop(m_state, 1);
    return message;
  }

  return {};
}

std::string LuaScripting::evalRepl(const std::string& source)
{
  if (!m_state)
    return "error: Lua VM not initialised";

  m_log.clear();
  m_outputTruncated = false;
  const int base = lua_gettop(m_state);

  // The input as an expression first, so a bare value prints; else as
  // statements.
  const std::string asExpr = "return " + source;

  if (luaL_loadstring(m_state, asExpr.c_str()) != LUA_OK)
  {
    lua_pop(m_state, 1);

    if (luaL_loadstring(m_state, source.c_str()) != LUA_OK)
    {
      const char* err = lua_tostring(m_state, -1);
      std::string message =
          std::string("error: ") + (err ? err : "compile error");
      lua_pop(m_state, 1);
      return message;
    }
  }

  armExecutionGuard();

  if (lua_pcall(m_state, 0, LUA_MULTRET, 0) != LUA_OK)
  {
    const char* err = lua_tostring(m_state, -1);
    std::string message =
        std::string("error: ") + (err ? err : "runtime error");
    lua_pop(m_state, 1);
    return cappedOutput(m_log + message);
  }

  std::string out;

  for (int i = base + 1; i <= lua_gettop(m_state); ++i)
  {
    if (!out.empty())
      out += "\t";

    out += valueToString(m_state, i, 0);
  }

  lua_settop(m_state, base);

  // What it printed first, then its value.
  std::string result = m_log;

  if (!out.empty())
  {
    if (!result.empty() && result.back() != '\n')
      result += "\n";

    result += out;
  }

  return cappedOutput(std::move(result));
}

bool LuaScripting::init()
{
  // The capped allocator from the start, so the budget covers everything.
  m_state = lua_newstate(&cappedAlloc, &m_memory);

  if (!m_state)
    return false;

  // The host in the state's extra space, where luaLog finds it.
  *static_cast<LuaScripting**>(lua_getextraspace(m_state)) = this;

  lua_atpanic(m_state, &panicHandler);

  // A safe part of the standard library only: no io, os or package, which
  // keeps scripts sandboxed and the web build off file and dlopen calls the
  // browser doesn't have.
  const luaL_Reg safeLibs[] = {
      {LUA_GNAME, luaopen_base},
      {LUA_TABLIBNAME, luaopen_table},
      {LUA_STRLIBNAME, luaopen_string},
      {LUA_MATHLIBNAME, luaopen_math},
      {LUA_COLIBNAME, luaopen_coroutine},
      {LUA_UTF8LIBNAME, luaopen_utf8},
  };

  for (const luaL_Reg& lib : safeLibs)
  {
    luaL_requiref(m_state, lib.name, lib.func, 1);
    lua_pop(m_state, 1);
  }

  // The base library still has ways out of the sandbox: load compiles text
  // and raw bytecode (crafted bytecode can crash the VM), and loadfile and
  // dofile read files through C's stdio.
  for (const char* unsafe : {"load", "loadfile", "dofile"})
  {
    lua_pushnil(m_state);
    lua_setglobal(m_state, unsafe);
  }

  seedMathRandom(m_state);

  lua_newtable(m_state);

  lua_pushcfunction(m_state, &luaLog);
  lua_setfield(m_state, -2, "log");

  // print() too, so what a console line prints shows in the console.
  lua_pushcfunction(m_state, &luaLog);
  lua_setglobal(m_state, "print");

  // sfs.colors is a plain table, so keysOf() and pairs() list it too.
  lua_newtable(m_state);
  setColorField(m_state, "White", Colors::White);
  setColorField(m_state, "Black", Colors::Black);
  setColorField(m_state, "Red", Colors::Red);
  setColorField(m_state, "Green", Colors::Green);
  setColorField(m_state, "Blue", Colors::Blue);
  setColorField(m_state, "Yellow", Colors::Yellow);
  setColorField(m_state, "Cyan", Colors::Cyan);
  setColorField(m_state, "Magenta", Colors::Magenta);
  setColorField(m_state, "Orange", Colors::Orange);
  setColorField(m_state, "Purple", Colors::Purple);
  setColorField(m_state, "Pink", Colors::Pink);
  setColorField(m_state, "Gray", Colors::Gray);
  setColorField(m_state, "LightGray", Colors::LightGray);
  setColorField(m_state, "DarkGray", Colors::DarkGray);
  setColorField(m_state, "Brown", Colors::Brown);
  setColorField(m_state, "Lime", Colors::Lime);
  setColorField(m_state, "Navy", Colors::Navy);
  setColorField(m_state, "Turqoise", Colors::Turqoise);
  setColorField(m_state, "Transparent", Colors::Transparent);
  lua_setfield(m_state, -2, "colors");

  lua_setglobal(m_state, "sfs");
  return true;
}

std::vector<std::string> LuaScripting::keysOf(const std::string& path) const
{
  std::vector<std::string> keys;

  if (!m_state || path.empty())
    return keys;

  const std::vector<std::string> parts = splitPath(path);

  // The path's value onto the stack, one name at a time.
  lua_getglobal(m_state, parts[0].c_str());

  for (std::size_t i = 1; i < parts.size(); ++i)
  {
    if (!lua_istable(m_state, -1))
    {
      lua_pop(m_state, 1);
      return keys;
    }

    lua_getfield(m_state, -1, parts[i].c_str());
    lua_remove(m_state, -2);
  }

  if (lua_istable(m_state, -1))
  {
    lua_pushnil(m_state);

    while (lua_next(m_state, -2) != 0)
    {
      // String keys only: lua_tostring on any other converts it in place,
      // which breaks lua_next.
      if (lua_type(m_state, -2) == LUA_TSTRING)
        keys.emplace_back(lua_tostring(m_state, -2));

      lua_pop(m_state, 1);
    }
  }

  lua_pop(m_state, 1);
  std::sort(keys.begin(), keys.end());
  return keys;
}

void LuaScripting::logLine(const std::string& line)
{
  LOG_INFO(line);

  // The captured text stops growing at the cap, so a tight print loop can't
  // balloon it; cappedOutput() cuts the result again.
  if (m_outputLimit > 0 && m_log.size() >= m_outputLimit)
  {
    m_outputTruncated = true;
    return;
  }

  m_log += line;
  m_log += "\n";
}

void LuaScripting::registerApi(ILuaApi& api) { api.registerBindings(*this); }

void LuaScripting::registerConfig(ILuaConfigurable& config)
{
  if (!m_state)
    return;

  // The closures share one slot, which unregisterConfig() empties.
  m_configSlots.push_back(std::make_unique<ILuaConfigurable*>(&config));
  ILuaConfigurable** slot = m_configSlots.back().get();

  lua_newtable(m_state);

  lua_pushlightuserdata(m_state, slot);
  lua_pushcclosure(m_state, &configGet, 1);
  lua_setfield(m_state, -2, "get");

  lua_pushlightuserdata(m_state, slot);
  lua_pushcclosure(m_state, &configSet, 1);
  lua_setfield(m_state, -2, "set");

  // options: each key's hint, from the config's own schema.
  luaschema::pushSchema(m_state, config.luaConfigSchema());
  lua_setfield(m_state, -2, "options");

  lua_setglobal(m_state, config.luaConfigName().c_str());
}

void LuaScripting::unregisterConfig(ILuaConfigurable& config)
{
  if (!m_state)
    return;

  // Closures Lua still holds then read and write nothing.
  for (std::unique_ptr<ILuaConfigurable*>& slot : m_configSlots)
    if (*slot == &config)
      *slot = nullptr;

  lua_pushnil(m_state);
  lua_setglobal(m_state, config.luaConfigName().c_str());
}

void LuaScripting::armExecutionGuard()
{
  if (m_instructionLimit > 0)
    lua_sethook(m_state, &instructionGuard, LUA_MASKCOUNT, m_instructionLimit);
  else
    lua_sethook(m_state, nullptr, 0, 0);
}

std::string LuaScripting::cappedOutput(std::string text)
{
  if (m_outputLimit > 0 && text.size() > m_outputLimit)
  {
    text.resize(m_outputLimit);
    m_outputTruncated = true;
  }

  if (m_outputTruncated)
    text += "\n...[output truncated]";

  return text;
}

} // namespace sfs
