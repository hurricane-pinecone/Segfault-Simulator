#include "engine/runtime/game/game.h"
#include "playerApp.h"

#include <exception>
#include <string>
#include <vector>

// Plays a game: an export's, as the game.json beside the executable says
// (see sfs::GameManifest), or any game folder as the command line says (see
// sfs::RunOptions).
int main(int argc, char* argv[])
{
  const std::vector<std::string> arguments(
      argv + (argc > 0 ? 1 : 0), argv + argc);

#ifdef __EMSCRIPTEN__
  // In a browser, run() hands the loop to the page and main's stack unwinds
  // (destructors and all, with WebAssembly exceptions on): the player has to
  // outlive it. Nothing is caught here: the page's loop unwinds main by
  // throwing, and each frame catches its own errors (see sfs::Game).
  static PlayerApp player;
  return player.play(arguments);
#else
  PlayerApp player;

  // Each frame catches its own errors; this is for starting and stopping.
  try
  {
    return player.play(arguments);
  }
  catch (const std::exception& error)
  {
    player.fail(
        std::string("The game stopped because of an error: ") + error.what(),
        sfs::exitCodes::CRASHED);
  }
  catch (...)
  {
    player.fail("The game stopped because of an unknown error.",
                sfs::exitCodes::CRASHED);
  }

  return player.exitCode();
#endif
}
