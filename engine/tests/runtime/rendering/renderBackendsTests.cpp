#include "../../testHarness.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/runtime/rendering/backend/iRenderBackend.h"
#include "engine/runtime/rendering/backend/nullRenderBackend.h"
#include "engine/runtime/rendering/backend/renderBackends.h"
#include "engine/runtime/rendering/nullRenderer.h"
#include "engine/runtime/sceneManager/scene.h"

#include <glm/glm/ext/vector_int2.hpp>
#include <SDL.h>
#include <SDL_video.h>

#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace sfs;

namespace
{
// A backend that knows its name, and starts or doesn't.
class Named : public IRenderBackend
{
public:
  explicit Named(std::string name, bool starts = false)
      : m_name(std::move(name)), m_starts(starts)
  {
  }

  void beginFrame(int, int) override {}
  void endFrame() override {}
  bool init(const char*, int, int) override { return m_starts; }
  std::string_view name() const override { return m_name; }
  void onResize(int, int) override {}
  SceneBackends* sceneBackends() override { return nullptr; }
  void shutdown() override {}
  SDL_Window* window() const override { return nullptr; }

private:
  std::string m_name;
  bool m_starts = false;
};
} // namespace

int main()
{
  const testing::ScopedEnvironment video("SDL_VIDEODRIVER", "dummy");

  TEST("backends should be offered by name, in the order added")
  {
    RenderBackends::add("first", [] { return std::make_unique<Named>("1"); });
    RenderBackends::add("second", [] { return std::make_unique<Named>("2"); });
    const std::vector<std::string> names = RenderBackends::names();
    CHECK(names.size() == 2u);
    CHECK(names[0] == "first" && names[1] == "second");
    CHECK(RenderBackends::make("second")->name() == "2");
    CHECK(RenderBackends::make("missing") == nullptr);
  }

  TEST("adding a name again should replace its backend, keeping its place")
  {
    RenderBackends::add("first", [] { return std::make_unique<Named>("1b"); });
    CHECK(RenderBackends::names().front() == "first");
    CHECK(RenderBackends::make("first")->name() == "1b");
  }

  TEST("a null renderer should hand out a new handle for each mesh, material "
       "and grass field, and none for an empty one")
  {
    NullRenderer renderer({800, 600});
    const MeshHandle cube =
        renderer.createMesh(meshes::box({1.0f, 1.0f, 1.0f}));
    const MeshHandle ball = renderer.createMesh(meshes::sphere(0.5f, 8, 6));
    CHECK(cube.valid() && ball.valid() && cube.id != ball.id);
    CHECK(!renderer.createMesh(MeshData{}).valid());
    const MaterialHandle paint = renderer.createMaterial(MeshMaterial{});
    CHECK(paint.valid() &&
          renderer.createMaterial(MeshMaterial{}).id != paint.id);
    CHECK(!renderer.createGrass(GrassGround{}).valid());
    CHECK(renderer.headless());
    CHECK(renderer.viewportSize() == glm::ivec2(800, 600));
  }

  TEST("a headless backend should start with no video, its renderer at the "
       "window's size")
  {
    std::unique_ptr<IRenderBackend> started = RenderBackends::start(
        std::make_unique<NullRenderBackend>(), "test", 320, 180);
    CHECK(started && started->headless() && started->name() == "null");
    CHECK(SDL_WasInit(SDL_INIT_VIDEO) == 0);
    CHECK(started && started->window() == nullptr && !started->deviceLost());
    SceneBackends* backends = started ? started->sceneBackends() : nullptr;
    CHECK(backends && backends->renderer && backends->renderer->headless() &&
          backends->renderer->viewportSize() == glm::ivec2(320, 180));

    if (started)
    {
      started->onResize(640, 360);
      CHECK(backends->renderer->viewportSize() == glm::ivec2(640, 360));
      started->shutdown();
      CHECK(started->sceneBackends() == nullptr);
    }
  }

  TEST("a backend that can't start should give way to one that shows a "
       "picture, never to a headless one")
  {
    registerNullRenderBackend();
    RenderBackends::add(
        "works", [] { return std::make_unique<Named>("works", true); });
    std::unique_ptr<IRenderBackend> started =
        RenderBackends::start(std::make_unique<Named>("first"), "test", 64, 64);
    CHECK(started && started->name() == "works");
    SDL_Quit();
  }

  return testing::report("renderBackendsTests");
}
