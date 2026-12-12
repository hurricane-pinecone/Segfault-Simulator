#include "../../testHarness.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/terrain.h"
#include "engine/runtime/rendering/drawnTerrain.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "mockRenderer.h"

#include <memory>
#include <optional>

using namespace sfs;
using sfs::testing3d::MockRenderer;

int main()
{
  TEST("a mesh drawn with a terrain material first should be a drawn terrain")
  {
    MockRenderer renderer;
    MeshLibrary meshes{renderer};
    MeshMaterial ground;
    ground.terrain = std::make_shared<const TerrainMaterial>();
    const MaterialHandle groundHandle = meshes.setMaterial("ground", ground);
    meshes.setMaterial("plain", MeshMaterial{});

    MeshRendererComponent drawn;
    drawn.materials = {"ground", "plain"};
    const std::optional<DrawnTerrain> terrain = drawnTerrain(meshes, drawn);
    CHECK(terrain.has_value());
    CHECK(terrain && terrain->material == groundHandle);
    CHECK(terrain && terrain->look && terrain->look->terrain);
  }

  TEST("a mesh without a terrain material first should be no drawn terrain")
  {
    MockRenderer renderer;
    MeshLibrary meshes{renderer};
    MeshMaterial ground;
    ground.terrain = std::make_shared<const TerrainMaterial>();
    meshes.setMaterial("ground", ground);
    meshes.setMaterial("plain", MeshMaterial{});

    MeshRendererComponent drawn;
    drawn.materials = {"plain", "ground"};
    CHECK(!drawnTerrain(meshes, drawn));

    drawn.materials.clear();
    CHECK(!drawnTerrain(meshes, drawn));
  }

  return testing::report("drawnTerrainTests");
}
