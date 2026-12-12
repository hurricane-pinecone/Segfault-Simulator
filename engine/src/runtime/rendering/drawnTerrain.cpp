#include "engine/runtime/rendering/drawnTerrain.h"

#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/meshLibrary.h"

#include <optional>

namespace sfs
{

std::optional<DrawnTerrain> drawnTerrain(MeshLibrary& meshes,
                                         const MeshRendererComponent& renderer)
{
  if (renderer.materials.empty())
    return std::nullopt;

  const MaterialHandle material = meshes.material(renderer.materials[0]);
  const MeshMaterial* look = meshes.materialData(material);

  if (!look || !look->terrain)
    return std::nullopt;

  return DrawnTerrain{.look = look, .material = material};
}

} // namespace sfs
