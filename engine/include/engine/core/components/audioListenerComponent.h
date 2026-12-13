#pragma once

namespace sfs
{

/**
 * Where the scene's sounds are heard from, as Unity's AudioListener: the
 * entity's position, facing its +X with +Z up. The first one (in id order) is
 * the listener; with none, the active camera is. Put it on the player in a
 * game whose camera looks on from afar (a top-down view), so sounds pan and
 * fade around them, not around the camera.
 */
struct [[sfs::component]] AudioListenerComponent
{
};

} // namespace sfs
