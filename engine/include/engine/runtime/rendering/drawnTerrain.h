#pragma once

#include "engine/core/rendering/mesh.h"

#include <optional>

namespace sfs
{

class MeshLibrary;
struct MeshRendererComponent;

/** A mesh drawn as a terrain: the material it's drawn with now, and what it is.
 */
struct DrawnTerrain
{
  /** What the material is; its `terrain` is set. */
  const MeshMaterial* look = nullptr;
  /** The material as drawn: its variant or override for the visual style. */
  MaterialHandle material;
};

/**
 * Whether a mesh renderer draws a terrain, the one way the ground's render
 * modules and systems find theirs (deformable surfaces, puddles, grass): its
 * first material as it's drawn now, when that's a terrain material
 * (MeshMaterial::terrain). Asking uploads the material the first time
 * (MeshLibrary::material()).
 * @param meshes the library its materials are drawn from
 * @param renderer the mesh renderer
 * @return its material and what it is; none when it has no material or the
 *         first isn't a terrain material
 */
std::optional<DrawnTerrain> drawnTerrain(MeshLibrary& meshes,
                                         const MeshRendererComponent& renderer);

} // namespace sfs
