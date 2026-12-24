#include "../../testHarness.h"
#include "engine/core/components/boxCollider3DComponent.h"
#include "engine/core/components/cameraComponent.h"
#include "engine/core/components/cameraFeedComponent.h"
#include "engine/core/components/cameraFollowComponent.h"
#include "engine/core/components/grassBenderComponent.h"
#include "engine/core/components/grassComponent.h"
#include "engine/core/components/lightningComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/pointLightComponent.h"
#include "engine/core/components/rigidBody3DComponent.h"
#include "engine/core/components/sphereCollider3DComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/jobSystem.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/colorGrading.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/lighting.h"
#include "engine/core/rendering/materialGraph.h"
#include "engine/core/rendering/materialGraphCompiler.h"
#include "engine/core/rendering/materialNodes.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/core/rendering/sky.h"
#include "engine/core/rendering/sunShadow.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/sceneData/ambientLighting.h"
#include "engine/core/sceneData/celestialBodies.h"
#include "engine/core/sceneData/clouds.h"
#include "engine/core/sceneData/directionalLighting.h"
#include "engine/core/sceneData/fog.h"
#include "engine/core/sceneData/rain.h"
#include "engine/core/sceneData/shaderGlobals.h"
#include "engine/core/sceneData/wind.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/game/gameObject.h"
#include "engine/runtime/input/input.h"
#include "engine/runtime/input/mouseInput.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/framePlan.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/modules/grassModule.h"
#include "engine/runtime/rendering/modules/meshModule.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/modules/uiModule.h"
#include "engine/runtime/rendering/renderContext.h"
#include "engine/runtime/rendering/renderSystem.h"
#include "engine/runtime/rendering/space2D.h"
#include "engine/runtime/rendering/visualStyles.h"
#include "engine/runtime/sceneManager/scene.h"
#include "engine/runtime/systems/cameraSystem.h"
#include "engine/runtime/ui/layer.h"
#include "engine/runtime/ui/layout.h"
#include "engine/runtime/ui/ui.h"
#include "mockRenderer.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_clip_space.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/quaternion_trigonometric.hpp>
#include <glm/glm/ext/scalar_constants.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sfs;
using sfs::testing3d::MockRenderer;

namespace
{
// A scene wired to the mock renderer, with a render system drawing meshes.
// The camera looks along +X at the origin from 20 units away.
struct Harness
{
  // Whether its scene's jobs run in lockstep.
  bool lockstep = false;
  AssetStore store;
  MockRenderer renderer;
  Scene scene{
      0,
      SceneBackends{.assetStore = store,
                    .lockstep = lockstep
                                    ? std::optional(JobSystem::LockstepTiming{})
                                    : std::nullopt,
                    .renderer = &renderer}};
  RenderSystem& system = scene.addSystem<RenderSystem>(renderer);

  explicit Harness(bool lockstep = false) : lockstep(lockstep)
  {
    system.withModule<MeshModule>();
    system.camera().target = {0.0f, 0.0f, 0.0f};
    system.camera().yaw = 0.0f;
    system.camera().distance = 20.0f;
  }

  Entity spawn(MeshHandle mesh, const glm::vec3& position, bool shadow = true)
  {
    Entity e = scene.createEntity();
    e.addComponent<TransformComponent>(TransformComponent{position});
    e.addComponent<MeshRendererComponent>(
        MeshRendererComponent{mesh, glm::vec4(1.0f), shadow});
    return e;
  }

  void frame()
  {
    scene.update(0.0); // flush so systems see new entities
    scene.render();
  }

  // The scene's light, sky and rain (every scene has them, at their
  // defaults: a sun and the light all round, a clear and dry sky).
  DirectionalLighting& light()
  {
    return scene.requireSceneData<DirectionalLighting>();
  }
  AmbientLighting& ambient()
  {
    return scene.requireSceneData<AmbientLighting>();
  }
  CelestialBodies& bodies()
  {
    return scene.requireSceneData<CelestialBodies>();
  }
  Clouds& clouds() { return scene.requireSceneData<Clouds>(); }
  Rain& rain() { return scene.requireSceneData<Rain>(); }
};

// A material from a graph, as the asset store makes one.
MeshMaterial graphMaterial(const materialGraph::Graph& graph)
{
  const materialGraph::CompiledGraph compiled = materialGraph::compile(graph);
  MeshMaterial material;
  material.shader = compiled.shader;
  material.shaderParameters = compiled.parameters;
  material.shaderTextures.resize(compiled.textures.size());
  return material;
}

// A graph material glowing `emission` all over (black otherwise).
MeshMaterial glowMaterial(glm::vec3 emission)
{
  materialGraph::Graph graph;
  const auto out = graph.add(std::string(materialGraph::kOutputType), {});
  graph.find(out)->inputs[materialGraph::kBaseColor] = glm::vec4(0.0f);
  graph.find(out)->inputs[materialGraph::kEmission] = glm::vec4(emission, 1.0f);
  return graphMaterial(graph);
}
} // namespace

int main()
{
  TEST("the scene should expose the backend's renderer")
  {
    Harness h;
    CHECK(h.scene.tryRenderer() == &h.renderer);
  }

  TEST("entities sharing a mesh should batch into one draw")
  {
    Harness h;
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));

    for (int i = 0; i < 5; ++i)
      h.spawn(box, {0.0f, static_cast<float>(i) - 2.0f, 0.0f});

    h.frame();

    CHECK(h.renderer.batches.size() == 1u);
    CHECK(h.renderer.batches[0].mesh == box);
    CHECK(h.renderer.batches[0].instances == 5u);
    CHECK(h.system.stats().drawCalls == 1u);
    CHECK(h.system.stats().instances == 5u);
  }

  TEST("the renderer should be told a named mesh's name, and the stats the "
       "instances of the biggest batch")
  {
    Harness h;
    const MeshHandle crate =
        h.system.meshes().add(meshes::box({1, 1, 1}), "test:crate");
    const MeshHandle ball = h.system.meshes().add(meshes::sphere(0.5f, 8, 6));

    for (int i = 0; i < 3; ++i)
      h.spawn(crate, {0.0f, static_cast<float>(i) - 1.0f, 0.0f});

    h.spawn(ball, {2.0f, 0.0f, 0.0f});
    h.frame();

    const MeshHandle gpu = h.system.meshes().gpuHandle(crate);
    CHECK(h.renderer.names.size() == 1u);
    CHECK(h.renderer.names.contains(gpu.id) &&
          h.renderer.names.at(gpu.id) == "test:crate");
    CHECK(h.system.stats().drawCalls == 2u);
    CHECK(h.system.stats().largestBatch == 3u);
  }

  TEST("modules' commands should draw whole every frame, built afresh or "
       "kept")
  {
    // Built once and emitted again every frame (as a game's module that
    // takes its draws only when they change does).
    class Kept : public CommandModule<RenderContext, MeshDrawCommand>
    {
    public:
      MeshHandle mesh;
      void computeCommands(const RenderContext&) override
      {
        if (!m_commands.empty())
          return;

        MeshDrawCommand command{.mesh = mesh};
        command.instances.resize(3);
        command.instances[0].model =
            glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 1.0f, 0.0f));
        m_commands.push_back(std::move(command));
      }
    };
    Harness h;
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    const MeshHandle ball = h.system.meshes().add(meshes::sphere(0.5f, 8, 6));

    for (int i = 0; i < 4; ++i)
      h.spawn(box, {0.0f, static_cast<float>(i) - 2.0f, 0.0f});

    h.system.withModule<Kept>().mesh = ball;

    for (int frame = 0; frame < 3; ++frame)
    {
      h.frame();
      CHECK(h.renderer.batches.size() == 2u);
      std::size_t boxes = 0, balls = 0;

      for (const MockRenderer::Batch& batch : h.renderer.batches)
        (batch.mesh == box ? boxes : balls) += batch.instances;

      CHECK(boxes == 4u);
      CHECK(balls == 3u);
      CHECK(h.renderer.drawn.size() == 7u);
    }
  }

  TEST("each shadow cascade should get the casters whose bounds reach it, in "
       "order, but not those a finer one shows whole")
  {
    // Cascade 0 sees x and y within 5 of the origin, cascade 1 within 20;
    // casters' bounds are a unit sphere at their middle, scaled with them.
    FrameParams frame;
    frame.shadows.enabled = true;
    frame.cascades.count = 2;
    const auto cascade = [](float radius)
    {
      SunCascade c;
      c.viewProjection =
          glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 0.0f, 0.5f)) *
          glm::scale(
              glm::mat4(1.0f), glm::vec3(1.0f / radius, 1.0f / radius, 0.05f));
      c.radius = radius;
      c.depthRange = 20.0f;
      c.towardSun = 10.0f;
      return c;
    };
    frame.cascades.cascades[0] = cascade(5.0f);
    frame.cascades.cascades[1] = cascade(20.0f);
    const auto at = [](float x, float scale)
    {
      MeshInstance instance;
      instance.model =
          glm::scale(glm::translate(glm::mat4(1.0f), glm::vec3(x, 0.0f, 0.0f)),
                     glm::vec3(scale));
      return instance;
    };
    const MeshInstance casters[] = {
        at(0.0f, 1.0f), at(8.0f, 1.0f), at(30.0f, 1.0f), at(6.5f, 2.0f)};
    PlannedMesh planned;
    planned.sections = 1;
    planned.boundsRadius = 1.0f;

    FramePlan plan;
    plan.begin(frame);
    MeshBatch batch;
    batch.shadowInstances = casters;
    plan.addMesh(batch, 1, planned, false);
    plan.addMesh(batch, 2, planned, false); // its mesh gone by the finish
    plan.finish({64, 64},
                1024,
                256,
                [&](uint32_t slot) -> const PlannedMesh*
                { return slot == 1 ? &planned : nullptr; });

    // The x of each instance a cascade's draws draw, in order.
    const auto drawnX = [&](std::size_t c)
    {
      std::vector<float> xs;

      for (const FramePlan::Draw& draw : plan.cascadeDraws(c))
      {
        CHECK(draw.meshSlot == 1u);

        for (uint32_t k = 0; k < draw.instanceCount; ++k)
          xs.push_back(plan.instances()[draw.firstInstance + k].model[3].x);
      }

      return xs;
    };
    CHECK((drawnX(0) == std::vector<float>{0.0f, 6.5f}));
    // The one at the origin is well inside cascade 0, so its shadow is only
    // ever looked up there.
    CHECK((drawnX(1) == std::vector<float>{8.0f, 6.5f}));
    CHECK(plan.shadowDraws().size() == 2u);
  }

  TEST("a renderer that presents nothing should be given nothing to draw, "
       "its grass's maps still kept")
  {
    Harness h;
    h.renderer.headlessRun = true;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    h.spawn(box, {0, 0, 0});
    const MeshHandle plane = h.system.meshes().add(meshes::plane({4.0f, 4.0f}));
    Entity lawn = h.spawn(plane, {0.0f, 0.0f, 0.0f});
    lawn.addComponent<GrassComponent>(GrassComponent{.density = 20.0f});

    h.frame();
    CHECK(h.renderer.batches.empty());
    CHECK(h.renderer.grassDrawn.empty());
    CHECK(grassModule.maps(lawn) != nullptr);
  }

  TEST("different meshes should draw separately")
  {
    Harness h;
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    const MeshHandle ball = h.system.meshes().add(meshes::sphere(0.5f, 8, 6));
    h.spawn(box, {0, 0, 0});
    h.spawn(ball, {0, 1, 0});
    h.spawn(box, {0, -1, 0});

    h.frame();

    CHECK(h.renderer.batches.size() == 2u);
  }

  TEST("an object behind the camera should not be drawn lit")
  {
    Harness h;
    h.system.setShadowSettings({.enabled = false});
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    h.spawn(box, {-60.0f, 0.0f, 0.0f}); // camera sits at x ~ -16, facing +X

    h.frame();

    CHECK(h.renderer.batches.empty());
    CHECK(h.system.stats().instances == 0u);
  }

  TEST("an off-screen caster near the target should still cast a shadow")
  {
    Harness h;
    h.system.camera().projection = Camera::Projection::Orthographic;
    h.system.camera().orthoHeight = 4.0f; // a narrow view
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    h.spawn(box, {0.0f, 15.0f, 0.0f}); // out of view, inside shadow distance

    h.frame();

    CHECK(h.renderer.batches.size() == 1u);
    CHECK(h.renderer.batches[0].instances == 0u);
    CHECK(h.renderer.batches[0].shadowInstances == 1u);
  }

  TEST("non-casters and a set sun should produce no shadow instances")
  {
    Harness h;
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    h.spawn(box, {0, 0, 0}, false);
    h.frame();
    CHECK(h.renderer.batches[0].shadowInstances == 0u);

    Harness night;
    night.light().direction = {0.3f, 0.2f, -0.5f}; // below the horizon
    const MeshHandle nightBox =
        night.system.meshes().add(meshes::box({1, 1, 1}));
    night.spawn(nightBox, {0, 0, 0});
    night.frame();
    CHECK(!night.renderer.frame.shadows.enabled);
    CHECK(night.renderer.batches[0].shadowInstances == 0u);
  }

  TEST("an entity without a valid mesh should be skipped")
  {
    Harness h;
    h.spawn(MeshHandle{}, {0, 0, 0});
    h.spawn(MeshHandle{999}, {0, 0, 0}); // not from this library
    h.frame();
    CHECK(h.renderer.batches.empty());
  }

  TEST("instances should carry the entity's transform and tint")
  {
    Harness h;
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    Entity e = h.spawn(box, {1.0f, 2.0f, 3.0f});
    e.getComponent<MeshRendererComponent>()->tint = {1.0f, 0.0f, 0.0f, 1.0f};

    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    const MeshInstance& instance = h.renderer.drawn.front();
    CHECK(testing::approx(instance.model[3].x, 1.0f));
    CHECK(testing::approx(instance.model[3].y, 2.0f));
    CHECK(testing::approx(instance.model[3].z, 3.0f));
    CHECK(testing::approx(instance.tint.g, 0.0f));
  }

  TEST("point lights should resolve their offset into world space")
  {
    Harness h;
    Entity lamp = h.scene.createEntity();
    lamp.addComponent<TransformComponent>(
        TransformComponent{{4.0f, 5.0f, 0.0f}});
    lamp.addComponent<PointLightComponent>(
        PointLightComponent{{1, 1, 1}, 1.0f, 6.0f, {0.0f, 0.0f, 2.0f}});

    h.frame();

    CHECK(h.renderer.lights.size() == 1u);
    CHECK(testing::approx(h.renderer.lights[0].position.z, 2.0f));
    CHECK(testing::approx(h.renderer.lights[0].radius, 6.0f));
  }

  TEST("children should draw and light where their parents put them")
  {
    Harness h;
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    Entity cart = h.scene.createEntity();
    cart.addComponent<TransformComponent>(
        TransformComponent{{2.0f, 0.0f, 0.0f}});
    Entity crate = h.spawn(box, {0.0f, 1.0f, 0.0f});
    hierarchy::setParent(crate, cart);
    Entity lantern = h.scene.createEntity();
    lantern.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 1.0f}});
    lantern.addComponent<PointLightComponent>();
    hierarchy::setParent(lantern, crate);

    h.frame();

    CHECK(h.renderer.drawn.size() == 1u);
    CHECK(testing::approx(h.renderer.drawn.front().model[3].x, 2.0f));
    CHECK(testing::approx(h.renderer.drawn.front().model[3].y, 1.0f));
    CHECK(h.renderer.lights.size() == 1u);
    CHECK(testing::approx(h.renderer.lights[0].position.x, 2.0f));
    CHECK(testing::approx(h.renderer.lights[0].position.z, 1.0f));
  }

  TEST("a camera feed nothing shows should cost nothing; one shown should be "
       "filmed with what it sees, at its rate")
  {
    Harness h;
    h.system.setShadowSettings({.enabled = false});
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    // Behind the scene's camera (at x ~ -16, facing +X), in front of the
    // feed's: at x -40, looking back along -X (turned about Z).
    h.spawn(box, {-60.0f, 0.0f, 0.0f});
    Entity mount = h.scene.createEntity();
    TransformComponent placed{glm::vec3(-40.0f, 0.0f, 1.0f)};
    placed.rotation = glm::angleAxis(glm::pi<float>(), glm::vec3(0, 0, 1));
    mount.addComponent<TransformComponent>(placed);
    mount.addComponent<CameraFeedComponent>();
    const std::shared_ptr<const RenderTexture> picture =
        h.system.cameraFeed(mount);
    CHECK(picture && picture->size() == glm::ivec2(320, 180) &&
          picture->texture().gpu);
    CHECK(h.system.cameraFeed(mount) == picture);

    // Not shown: not filmed, nothing gathered for it.
    h.frame();
    CHECK(!h.renderer.feed && h.renderer.batches.empty());

    // Shown: filmed, the box among what it sees (and not the scene's).
    h.renderer.shown = {picture->texture().id};
    h.frame();
    CHECK(h.renderer.feed.has_value());
    CHECK(h.renderer.feedInto == picture->texture().id);
    CHECK(h.renderer.feed && h.renderer.feed->size == glm::ivec2(320, 180) &&
          !h.renderer.feed->grassBlades);
    CHECK(h.renderer.feed && glm::dot(h.renderer.feed->cameraForward,
                                      glm::vec3(-1, 0, 0)) > 0.99f);
    CHECK(h.renderer.batches.size() == 1u &&
          h.renderer.batches[0].instances == 0u &&
          h.renderer.batches[0].feedInstances == 1u);
    // Straight after: not due yet (15 a second).
    h.frame();
    CHECK(!h.renderer.feed);
    // Off: not filmed, however long it's been.
    mount.getComponent<CameraFeedComponent>()->enabled = false;
    h.frame();
    CHECK(!h.renderer.feed);
  }

  TEST("a camera feed should have its picture after one update, with no "
       "call, resized with it and not filmed while not shown")
  {
    Harness h;
    Entity mount = h.scene.createEntity();
    mount.addComponent<TransformComponent>();
    mount.addComponent<CameraFeedComponent>();
    auto* feed = mount.getComponent<CameraFeedComponent>();
    CHECK(!feed->picture);
    h.frame();
    CHECK(feed->picture && feed->picture->size() == glm::ivec2(320, 180));
    CHECK(!h.renderer.feed);
    CHECK(h.system.cameraFeed(mount) == feed->picture);

    const RenderTexture* made = feed->picture.get();
    feed->width = 200;
    feed->height = 100;
    h.frame();
    CHECK(feed->picture.get() == made);
    CHECK(feed->picture->size() == glm::ivec2(200, 100));
    CHECK(!h.renderer.feed);
  }

  TEST("a mesh renderer's bounds should appear after the update that sees its "
       "mesh loaded, follow a changed mesh and stay empty for an unknown one")
  {
    Harness h;
    MeshLibrary& meshes = h.system.meshes();
    const MeshHandle small = meshes.add(meshes::box({1, 1, 1}));
    const MeshHandle big = meshes.add(meshes::box({4, 2, 6}));
    Entity entity = h.spawn(small, {0.0f, 0.0f, 0.0f});
    auto* renderer = entity.getComponent<MeshRendererComponent>();
    CHECK(renderer->bounds.empty());
    h.frame();
    CHECK(!renderer->bounds.empty() && renderer->boundsOf == small);
    CHECK(testing::approx(renderer->bounds.extents().x, 0.5f, 1e-4f));

    renderer->mesh = big;
    CHECK(testing::approx(renderer->bounds.extents().x, 0.5f, 1e-4f));
    h.frame();
    CHECK(testing::approx(renderer->bounds.extents().x, 2.0f, 1e-4f));
    CHECK(testing::approx(renderer->bounds.extents().z, 3.0f, 1e-4f));

    renderer->mesh = MeshHandle{999}; // not from this library
    h.frame();
    CHECK(renderer->bounds.empty());
    h.frame();
    CHECK(renderer->bounds.empty());

    renderer->mesh = big;
    h.frame();
    CHECK(testing::approx(renderer->bounds.extents().y, 1.0f, 1e-4f));
  }

  TEST("a mesh renderer's bounds should stay empty while its mesh loads, and "
       "appear once it has")
  {
    Harness h;
    MeshLibrary& meshes = h.system.meshes();
    const MeshData box = meshes::box({2, 2, 2});
    bool ready = false;
    MeshLibrary::Provider provider;
    provider.load = [](MeshLibrary& library, std::string_view name)
    { return library.pending(name); };
    provider.loaded = [&](std::string_view, bool& waiting) -> const MeshData*
    {
      waiting = !ready;
      return ready ? &box : nullptr;
    };
    meshes.setProvider(provider);
    Entity entity = h.spawn(meshes.resolve("asset:crate"), {0.0f, 0.0f, 0.0f});
    const auto* renderer = entity.getComponent<const MeshRendererComponent>();
    h.frame();
    CHECK(renderer->bounds.empty());
    ready = true;
    meshes.fulfilPending();
    h.frame();
    CHECK(testing::approx(renderer->bounds.extents().x, 1.0f, 1e-4f));
  }

  TEST("the scene should render through its active camera entity")
  {
    Harness h;
    Entity off = h.scene.createEntity();
    off.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 50.0f}});
    off.addComponent<CameraComponent>()
        .getComponent<CameraComponent>()
        ->active = false;

    Entity rig = h.scene.createEntity();
    rig.addComponent<TransformComponent>(
        TransformComponent{{-5.0f, 2.0f, 3.0f}});
    Entity eye = h.scene.createEntity();
    TransformComponent eyeTransform{{0.0f, 0.0f, 1.0f}};
    eyeTransform.setYaw(1.5707964f); // facing +Y
    eye.addComponent<TransformComponent>(eyeTransform);
    CameraComponent lens;
    lens.orthographic = true;
    lens.orthoHeight = 9.0f;
    lens.focusDistance = 4.0f;
    eye.addComponent<CameraComponent>(lens);
    hierarchy::setParent(eye, rig);

    h.frame();

    CHECK(h.system.sceneCamera() == eye);
    const Camera& camera = h.system.camera();
    CHECK(testing::approx(camera.position().x, -5.0f));
    CHECK(testing::approx(camera.position().y, 2.0f));
    CHECK(testing::approx(camera.position().z, 4.0f));
    CHECK(testing::approx(camera.target.y, 6.0f)); // 4 ahead along +Y
    CHECK(camera.projection == Camera::Projection::Orthographic);
    CHECK(testing::approx(camera.orthoHeight, 9.0f));
  }

  TEST("the scene camera's zoom and its follow's shake should reach the view")
  {
    Harness h;
    Entity eye = h.scene.createEntity();
    eye.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.0f, 1.0f}}); // facing +X
    CameraComponent lens;
    lens.orthographic = true;
    lens.orthoHeight = 10.0f;
    lens.focusDistance = 4.0f;
    lens.zoom = 2.0f;
    eye.addComponent<CameraComponent>(lens);
    CameraFollowComponent follow;
    follow.shakeMaxOffset = 1.0f;
    eye.addComponent<CameraFollowComponent>(follow);
    CameraSystem::shake(eye, 1.0f, 1.0f);
    auto* shaken = eye.getComponent<CameraFollowComponent>();
    CameraSystem::advanceShake(*shaken, 0.1f);

    h.frame();

    const Camera& camera = h.system.camera();
    CHECK(testing::approx(camera.orthoHeight, 5.0f)); // twice as big
    // Shaken across the view: sideways is -Y here, up is +Z.
    const glm::vec2 shake = shaken->shakeOffset;
    CHECK(std::abs(shake.x) > 0.0f || std::abs(shake.y) > 0.0f);
    CHECK(testing::approx(camera.target.x, 4.0f));
    CHECK(testing::approx(camera.target.y, -shake.x));
    CHECK(testing::approx(camera.target.z, 1.0f + shake.y));
  }

  TEST("not following the scene camera should leave camera() to its driver")
  {
    Harness h;
    Entity eye = h.scene.createEntity();
    eye.addComponent<TransformComponent>(
        TransformComponent{{40.0f, 0.0f, 0.0f}});
    eye.addComponent<CameraComponent>();
    h.system.setFollowSceneCamera(false);

    h.frame();

    CHECK(testing::approx(h.system.camera().target.x, 0.0f));
    CHECK(testing::approx(h.system.camera().distance, 20.0f));
  }

  TEST("screenRay should go through the view's centre pixel to the target")
  {
    Harness h;
    h.frame();
    const glm::ivec2 size = h.renderer.viewportSize();
    const Ray ray = h.system.screenRay(glm::vec2(size) * 0.5f);
    const glm::vec3 toTarget =
        glm::normalize(h.system.camera().target - ray.origin);
    CHECK(testing::approx(glm::dot(ray.direction, toTarget), 1.0f, 1e-3f));
  }

  TEST("screenRay should use the size the scene was drawn at, not a later one")
  {
    Harness h;
    h.frame();
    const glm::vec2 drawn = glm::vec2(h.renderer.viewportSize());
    const Ray before = h.system.screenRay(drawn * 0.5f);
    // E.g. the window, between frames.
    h.renderer.setViewportSize(h.renderer.viewportSize() * 3);
    const Ray after = h.system.screenRay(drawn * 0.5f);
    CHECK(testing::approx(
        glm::dot(before.direction, after.direction), 1.0f, 1e-5f));
  }

  TEST("worldToScreen should put the target at the centre of the size the "
       "scene was drawn at")
  {
    Harness h;
    h.frame();
    const glm::vec2 drawn = glm::vec2(h.renderer.viewportSize());
    h.renderer.setViewportSize(h.renderer.viewportSize() * 3);
    const auto pixel = h.system.worldToScreen(h.system.camera().target);
    CHECK(pixel && testing::approx(pixel->x, drawn.x * 0.5f, 0.05f));
    CHECK(pixel && testing::approx(pixel->y, drawn.y * 0.5f, 0.05f));
    CHECK(!h.system.worldToScreen(h.system.camera().position() -
                                  h.system.camera().viewDirection()));
  }

  TEST("too many point lights should keep the ones nearest the target")
  {
    Harness h;
    const auto count = static_cast<int>(kMaxPointLights) + 8;

    for (int i = 0; i < count; ++i)
    {
      Entity lamp = h.scene.createEntity();
      lamp.addComponent<TransformComponent>(
          TransformComponent{{static_cast<float>(i), 0.0f, 0.0f}});
      lamp.addComponent<PointLightComponent>();
    }

    h.frame();

    CHECK(h.renderer.lights.size() == kMaxPointLights);
    float furthest = 0.0f;

    for (const PointLight& light : h.renderer.lights)
      furthest = std::max(furthest, light.position.x);

    CHECK(furthest < static_cast<float>(kMaxPointLights));
  }

  TEST("a glowing material should light what's around it, through a light "
       "where it glows")
  {
    Harness h;
    const MeshHandle sphere =
        h.system.meshes().add(meshes::sphere(0.5f, 24, 16, glm::vec3(1.0f)));
    h.system.meshes().setMaterial(
        "glow", glowMaterial(glm::vec3(4.0f, 2.0f, 0.0f)));
    Entity lamp = h.spawn(sphere, {2.0f, 3.0f, 0.0f});
    lamp.getComponent<MeshRendererComponent>()->materials = {"glow"};

    h.frame();

    CHECK(h.renderer.lights.size() == 1u);
    CHECK(h.system.stats().emissionLights == 1u);

    if (h.renderer.lights.size() == 1u)
    {
      const PointLight& light = h.renderer.lights[0];
      CHECK(glm::length(light.position - glm::vec3(2.0f, 3.0f, 0.5f)) < 0.05f);
      CHECK(testing::approx(light.color.g, 0.5f, 1e-3f));
      CHECK(testing::approx(light.intensity, 4.0f, 1e-3f));
    }

    // Twice the size: four times the glowing area, so it reaches twice as far.
    const float radius =
        h.renderer.lights.empty() ? 0.0f : h.renderer.lights[0].radius;
    lamp.getComponent<TransformComponent>()->scale = glm::vec3(2.0f);
    h.frame();
    CHECK(h.renderer.lights.size() == 1u &&
          testing::approx(h.renderer.lights[0].radius, radius * 2.0f, 1e-2f));

    // Half see-through: half the light.
    lamp.getComponent<MeshRendererComponent>()->tint.a = 0.5f;
    h.frame();
    CHECK(h.renderer.lights.size() == 1u &&
          testing::approx(h.renderer.lights[0].intensity, 2.0f, 1e-3f));
  }

  TEST(
      "only glowing, light-giving objects should, while emission lights are on")
  {
    Harness h;
    const MeshHandle sphere =
        h.system.meshes().add(meshes::sphere(0.5f, 24, 16, glm::vec3(1.0f)));
    h.system.meshes().setMaterial("glow", glowMaterial(glm::vec3(1.0f)));
    h.system.meshes().setMaterial("dark", glowMaterial(glm::vec3(0.0f)));
    MeshMaterial standard;
    standard.baseColor = glm::vec4(5.0f);
    h.system.meshes().setMaterial("standard", standard);

    h.spawn(sphere, {0.0f, 0.0f, 0.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"dark"};
    h.spawn(sphere, {0.0f, 2.0f, 0.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"standard"};
    Entity off = h.spawn(sphere, {0.0f, 4.0f, 0.0f});
    off.getComponent<MeshRendererComponent>()->materials = {"glow"};
    off.getComponent<MeshRendererComponent>()->emitsLight = false;
    h.spawn(sphere, {0.0f, 6.0f, 0.0f}); // its own (standard) material
    h.frame();
    CHECK(h.renderer.lights.empty());

    Entity glowing = h.spawn(sphere, {0.0f, 8.0f, 0.0f});
    glowing.getComponent<MeshRendererComponent>()->materials = {"glow"};
    h.frame();
    CHECK(h.renderer.lights.size() == 1u);

    // Its own strength and range: twice as bright, half as far.
    const PointLight normal =
        h.renderer.lights.empty() ? PointLight{} : h.renderer.lights[0];
    auto* renderer = glowing.getComponent<MeshRendererComponent>();
    renderer->lightStrength = 2.0f;
    renderer->lightRange = 0.5f;
    h.frame();
    CHECK(h.renderer.lights.size() == 1u &&
          testing::approx(
              h.renderer.lights[0].intensity, normal.intensity * 2.0f) &&
          testing::approx(h.renderer.lights[0].radius, normal.radius * 0.5f));
    renderer->lightStrength = 0.0f;
    h.frame();
    CHECK(h.renderer.lights.empty());
  }

  TEST("bloom should be the scene camera's, or the system's without one")
  {
    Harness h;
    h.system.setBloomSettings({.enabled = false});
    h.frame();
    CHECK(!h.renderer.frame.bloom.enabled);

    Entity camera = h.scene.createEntity();
    camera.addComponent<TransformComponent>();
    CameraComponent lens;
    lens.bloomIntensity = 0.3f;
    lens.bloomRadius = 2.5f;
    camera.addComponent<CameraComponent>(lens);
    h.system.setFollowSceneCamera(false); // as the editor, looking around
    h.frame();
    CHECK(h.renderer.frame.bloom.enabled);
    CHECK(testing::approx(h.renderer.frame.bloom.intensity, 0.3f));
    CHECK(testing::approx(h.renderer.frame.bloom.radius, 2.5f));
  }

  TEST("many objects sharing a glowing material should each light their own "
       "place")
  {
    Harness h;
    const MeshHandle sphere =
        h.system.meshes().add(meshes::sphere(0.5f, 24, 16, glm::vec3(1.0f)));
    h.system.meshes().setMaterial("glow", glowMaterial(glm::vec3(2.0f)));

    for (int i = 0; i < 300; ++i)
      h.spawn(sphere,
              {static_cast<float>(i % 20) * 3.0f,
               static_cast<float>(i / 20) * 3.0f,
               0.0f})
          .getComponent<MeshRendererComponent>()
          ->materials = {"glow"};

    h.frame();
    CHECK(h.renderer.lights.size() == 300u);
    bool eachAtOne = true;

    for (const PointLight& light : h.renderer.lights)
    {
      const glm::vec2 grid = glm::vec2(light.position) / 3.0f;
      eachAtOne = eachAtOne && glm::length(grid - glm::round(grid)) < 0.02f;
    }

    CHECK(eachAtOne);
  }

  TEST("glow that depends on where or when should be worked out there and then")
  {
    Harness h;
    const MeshHandle sphere =
        h.system.meshes().add(meshes::sphere(0.5f, 24, 16, glm::vec3(1.0f)));

    // Emission = the world position (clamped at 0 on the GPU and here): only
    // the object out on the positive side glows.
    {
      materialGraph::Graph g;
      const auto out = g.add(std::string(materialGraph::kOutputType), {});
      const auto position = g.add("position", {});
      g.connect(position, 0, out, materialGraph::kEmission);
      h.system.meshes().setMaterial("where", graphMaterial(g));
    }
    h.spawn(sphere, {-5.0f, -5.0f, -5.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"where"};
    h.spawn(sphere, {5.0f, 5.0f, 5.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"where"};
    h.frame();
    CHECK(h.renderer.lights.size() == 1u &&
          h.renderer.lights[0].position.x > 4.0f);
  }

  TEST("a pulsing glow should pulse its light, and a glowing rim should light "
       "too")
  {
    Harness h;
    const MeshHandle sphere =
        h.system.meshes().add(meshes::sphere(0.5f, 24, 16, glm::vec3(1.0f)));
    {
      // Emission = Sine Time + 1.
      materialGraph::Graph g;
      const auto out = g.add(std::string(materialGraph::kOutputType), {});
      const auto time = g.add("time", {});
      const auto add = g.add("add", {});
      g.find(add)->inputs[1] = glm::vec4(1.0f);
      g.connect(time, 1, add, 0);
      g.connect(add, 0, out, materialGraph::kEmission);
      h.system.meshes().setMaterial("pulse", graphMaterial(g));
    }
    h.spawn(sphere, {}).getComponent<MeshRendererComponent>()->materials = {
        "pulse"};
    h.frame(); // time 0: sin 0 + 1 = 1
    CHECK(h.renderer.lights.size() == 1u &&
          testing::approx(h.renderer.lights[0].intensity, 1.0f, 1e-3f));
    h.scene.update(1.5707963); // a quarter turn: sin + 1 = 2
    h.frame();
    CHECK(h.renderer.lights.size() == 1u &&
          testing::approx(h.renderer.lights[0].intensity, 2.0f, 1e-3f));

    // A Fresnel rim glows only seen edge-on: it gives off light all the same.
    Harness rim;
    const MeshHandle ball =
        rim.system.meshes().add(meshes::sphere(0.5f, 24, 16, glm::vec3(1.0f)));
    {
      materialGraph::Graph g;
      const auto out = g.add(std::string(materialGraph::kOutputType), {});
      const auto fresnel = g.add("fresnel", {});
      g.connect(fresnel, 0, out, materialGraph::kEmission);
      rim.system.meshes().setMaterial("rim", graphMaterial(g));
    }
    rim.spawn(ball, {}).getComponent<MeshRendererComponent>()->materials = {
        "rim"};
    rim.frame();
    CHECK(rim.renderer.lights.size() == 1u);
  }

  TEST(
      "the point lights nearest the view should cast shadows, up to the budget")
  {
    Harness h;
    ShadowSettings shadows;
    shadows.pointLights = 2;
    h.system.setShadowSettings(shadows);

    // Five lights along y through the target, one off behind the camera, one
    // that doesn't cast, and one that's off (nearest of all, but dark).
    for (int i = 0; i < 5; ++i)
    {
      Entity lamp = h.scene.createEntity();
      lamp.addComponent<TransformComponent>(
          TransformComponent{{0.0f, static_cast<float>(i) * 3.0f, 0.0f}});
      lamp.addComponent<PointLightComponent>(
          PointLightComponent{glm::vec3(1.0f), 1.0f, 2.0f});
    }

    Entity behind = h.scene.createEntity();
    behind.addComponent<TransformComponent>(
        TransformComponent{{-60.0f, 0.0f, 0.0f}});
    behind.addComponent<PointLightComponent>(
        PointLightComponent{glm::vec3(1.0f), 1.0f, 2.0f});
    Entity plain = h.scene.createEntity();
    plain.addComponent<TransformComponent>(
        TransformComponent{{0.0f, -1.0f, 0.0f}});
    PointLightComponent noShadow{glm::vec3(1.0f), 1.0f, 2.0f};
    noShadow.castsShadow = false;
    plain.addComponent<PointLightComponent>(noShadow);
    Entity dark = h.scene.createEntity();
    dark.addComponent<TransformComponent>(
        TransformComponent{{0.0f, 0.5f, 0.0f}});
    dark.addComponent<PointLightComponent>(
        PointLightComponent{glm::vec3(1.0f), 0.0f, 2.0f});

    // A box by the first light, and one well away from every light.
    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    h.spawn(box, {0.0f, 1.0f, 0.0f});
    h.spawn(box, {0.0f, 30.0f, 0.0f});

    h.frame();

    std::vector<float> shadowed;

    for (const PointLight& light : h.renderer.lights)
      if (light.castsShadow)
        shadowed.push_back(light.position.y);

    std::sort(shadowed.begin(), shadowed.end());
    CHECK(shadowed == std::vector<float>({0.0f, 3.0f}));
    CHECK(h.system.stats().shadowedLights == 2u);
    // Only the box near a shadowed light casts into its shadow map.
    std::size_t casters = 0;

    for (const MockRenderer::Batch& batch : h.renderer.batches)
      casters += batch.lightShadowInstances;

    CHECK(casters == 1u);

    shadows.pointLights = 0;
    h.system.setShadowSettings(shadows);
    h.frame();
    CHECK(std::none_of(h.renderer.lights.begin(),
                       h.renderer.lights.end(),
                       [](const PointLight& light)
                       { return light.castsShadow; }));
  }

  TEST("under a physical sky, only lamps bright enough to see by day should "
       "cast shadows, and all of them at night")
  {
    const auto shadowedAt = [](const glm::vec3& toSun)
    {
      Harness h;
      ShadowSettings shadows;
      shadows.pointLights = 4;
      h.system.setShadowSettings(shadows);
      SkySettings physical;
      physical.model = SkyModel::Physical;
      h.system.setSkySettings(physical);
      h.bodies().sunDirection = toSun;

      // A dim lamp (x = 0) and a strong one (x = 3).
      for (int i = 0; i < 2; ++i)
      {
        Entity lamp = h.scene.createEntity();
        lamp.addComponent<TransformComponent>(
            TransformComponent{{static_cast<float>(i) * 3.0f, 0.0f, 0.0f}});
        lamp.addComponent<PointLightComponent>(
            PointLightComponent{glm::vec3(1.0f), i == 0 ? 1.0f : 4.0f, 2.0f});
      }

      h.frame();
      std::vector<float> shadowed;

      for (const PointLight& light : h.renderer.lights)
        if (light.castsShadow)
          shadowed.push_back(light.position.x);

      std::sort(shadowed.begin(), shadowed.end());
      return std::make_pair(shadowed, h.renderer.frame.sky.lampContrast);
    };
    const auto [day, dayLamps] = shadowedAt({0.3f, 0.2f, 0.9f});
    CHECK(dayLamps < 0.2f);
    CHECK(day == std::vector<float>({3.0f}));
    const auto [night, nightLamps] = shadowedAt({0.3f, 0.2f, -0.5f});
    CHECK(nightLamps > dayLamps);
    CHECK(night == std::vector<float>({0.0f, 3.0f}));
  }

  TEST("grass's ground should be built once, and again only when its mesh is "
       "turned or scaled; its maps sent up as they change")
  {
    Harness h;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle plane = h.system.meshes().add(meshes::plane({4.0f, 4.0f}));
    Entity lawn = h.spawn(plane, {0.0f, 0.0f, 0.0f});
    lawn.addComponent<GrassComponent>(GrassComponent{.density = 20.0f});

    h.frame();
    CHECK(h.renderer.liveGrass.size() == 1u);
    CHECK(h.renderer.grassDrawn.size() == 1u);
    CHECK(grassModule.ground(lawn) &&
          grassModule.ground(lawn)->groundTexels() == 256u);
    CHECK(h.system.stats().grassFields == 1u);
    // Without a material of its own: the module's green. Unpainted: sent up
    // as such.
    CHECK(!h.renderer.grassDrawn.empty() &&
          h.renderer.grassDrawn[0].material.valid() &&
          h.renderer.grassDrawn[0].shape.density == 20.0f);
    CHECK(h.renderer.mapUpdates.size() == 1u &&
          h.renderer.mapUpdates[0].grid.empty());

    // Denser, or moved: the same ground, drawn as it now is.
    const uint32_t first = h.renderer.liveGrass.begin()->first;
    lawn.getComponent<GrassComponent>()->density = 40.0f;
    lawn.getComponent<TransformComponent>()->position = {10.0f, 0.0f, 0.0f};
    h.frame();
    CHECK(h.renderer.liveGrass.size() == 1u &&
          h.renderer.liveGrass.begin()->first == first);
    CHECK(!h.renderer.grassDrawn.empty() &&
          h.renderer.grassDrawn[0].shape.density == 40.0f &&
          h.renderer.grassDrawn[0].model[3].x == 10.0f);
    CHECK(h.renderer.mapUpdates.size() == 1u); // nothing new

    // Scaled: built again (more texels), the old one freed.
    lawn.getComponent<TransformComponent>()->scale = {2.0f, 2.0f, 1.0f};
    h.frame();
    CHECK(h.renderer.liveGrass.size() == 1u &&
          h.renderer.liveGrass.begin()->first != first);
    CHECK(grassModule.ground(lawn)->groundTexels() == 1024u);

    // Painted: its maps go up, all of them.
    GrassMaps bare(grassModule.ground(lawn)->grid());
    bare.fill(GrassMaps::Coverage, 0.0f);
    lawn.getComponent<GrassComponent>()->paint = bare.toJson();
    h.frame();
    CHECK(!h.renderer.mapUpdates.empty() &&
          h.renderer.mapUpdates.back().grid == bare.grid() &&
          h.renderer.mapUpdates.back().to == bare.grid().size);
    CHECK(grassModule.sample(lawn, GrassMaps::Coverage, {10.0f, 0.0f, 0.0f}) ==
          0.0f);

    // A game wearing a path: just that part goes up, and isn't saved.
    const std::size_t updates = h.renderer.mapUpdates.size();
    grassModule.stamp(lawn,
                      GrassMaps::Coverage,
                      {11.0f, 1.0f, 0.0f},
                      0.5f,
                      1.0f,
                      GrassMaps::Blend::Toward,
                      1.0f,
                      0.0f);
    CHECK(grassModule.sample(lawn, GrassMaps::Coverage, {11.0f, 1.0f, 0.0f}) ==
          1.0f);
    CHECK(grassModule.sample(lawn, GrassMaps::Coverage, {9.0f, -1.0f, 0.0f}) ==
          0.0f);
    h.frame();
    CHECK(h.renderer.mapUpdates.size() == updates + 1);
    const auto& stamped = h.renderer.mapUpdates.back();
    const glm::ivec2 area = stamped.to - stamped.from;
    // (Round it, the band where grass gives out: kGrassEdgeBand more a side.)
    CHECK(area.x > 0 && area.x <= 6 + 2 * kGrassEdgeBand && area.y > 0 &&
          area.y <= 6 + 2 * kGrassEdgeBand);
    CHECK(lawn.getComponent<const GrassComponent>()->paint == bare.toJson());

    // Painting over it starts the maps over from the paint: unpainted.
    lawn.getComponent<GrassComponent>()->paint = nlohmann::json::object();
    h.frame();
    CHECK(h.renderer.mapUpdates.back().grid.empty());
    CHECK(grassModule.sample(lawn, GrassMaps::Coverage, {10.0f, 0.0f, 0.0f}) ==
          1.0f);
    // A script asking for unpainted grass's maps gets them, full.
    GrassMaps* maps = grassModule.maps(lawn);
    CHECK(maps && maps->grid() == grassModule.ground(lawn)->grid());

    // Gone with its component.
    lawn.removeComponent<GrassComponent>();
    h.frame();
    CHECK(h.renderer.liveGrass.empty());
    CHECK(h.renderer.grassDrawn.empty());
    CHECK(grassModule.maps(lawn) == nullptr);
  }

  TEST("grass near the camera should cast the sun's shadow into its nearest "
       "cascade only, as its component says, and list room for its casters")
  {
    Harness h;
    h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle plane = h.system.meshes().add(meshes::plane({4.0f, 4.0f}));
    Entity lawn = h.spawn(plane, {0.0f, 0.0f, 0.0f});
    lawn.addComponent<GrassComponent>(
        GrassComponent{.density = 20.0f, .selfShadow = 0.7f});
    h.frame();
    CHECK(!h.renderer.grassDrawn.empty() &&
          h.renderer.grassDrawn[0].castsShadows &&
          h.renderer.grassDrawn[0].selfShadow == 0.7f);
    lawn.getComponent<GrassComponent>()->castsShadows = false;
    h.frame();
    CHECK(!h.renderer.grassDrawn.empty() &&
          !h.renderer.grassDrawn[0].castsShadows);

    GrassBatch batch;
    batch.shape = {.density = 100.0f, .height = 0.3f};
    batch.drawDistance = 60.0f;
    FrameParams frame;
    frame.shadows.enabled = true;
    // One map: just the first few metres.
    CHECK(grassShadowReach(batch, frame) == kGrassShadowOneMapReach);
    // Cascades: the reach of the nearest it casts into, at most
    // kGrassShadowMostReach.
    frame.cascades.count = 4;
    const uint32_t last = kGrassShadowCascades - 1;
    frame.cascades.cascades[last].splitFar = 12.0f;
    CHECK(grassShadowReach(batch, frame) == 12.0f);
    frame.cascades.cascades[last].splitFar = 50.0f;
    CHECK(grassShadowReach(batch, frame) == kGrassShadowMostReach);
    // Never past where grass is drawn; none with it off, or without shadows.
    batch.drawDistance = 10.0f;
    CHECK(grassShadowReach(batch, frame) == 10.0f);
    batch.castsShadows = false;
    CHECK(grassShadowReach(batch, frame) == 0.0f);
    batch.castsShadows = true;
    frame.shadows.enabled = false;
    CHECK(grassShadowReach(batch, frame) == 0.0f);

    // Planned: the reach for growing and drawing, room for its casters, and
    // the self-shadow strength.
    frame.shadows.enabled = true;
    frame.cascades.cascades[last].splitFar = 12.0f;
    batch.drawDistance = 60.0f;
    batch.selfShadow = 0.4f;
    frame.viewProjection =
        glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 200.0f) *
        glm::lookAt(glm::vec3(0.0f, -5.0f, 2.0f),
                    glm::vec3(0.0f),
                    glm::vec3(0.0f, 0.0f, 1.0f));
    frame.cameraPosition = {0.0f, -5.0f, 2.0f};
    GrassFieldState field;
    field.groundGrid = GrassGrid::over({-50.0f, -50.0f}, {50.0f, 50.0f}, 0.25f);
    field.groundArea = 100.0f * 100.0f;
    const std::optional<GrassPlan> plan = planGrass(batch, field, frame);
    CHECK(plan && plan->grows);
    CHECK(plan && plan->grow.detail.z == 12.0f && plan->draw.shadow.y == 12.0f);
    CHECK(plan && plan->draw.shadow.x == 0.4f && plan->draw.shadow.z > 1.0f);
    // About the blades within 12 of the camera, all round: some, but far
    // fewer than all the field grows.
    CHECK(plan && plan->shadowCapacity > 100.0f * 3.14f * 144.0f * 0.75f &&
          plan->shadowCapacity == plan->grow.capacity.w &&
          plan->shadowCapacity <
              plan->capacity[0] + plan->capacity[1] + plan->capacity[2]);
    batch.castsShadows = false;
    const std::optional<GrassPlan> unshadowed = planGrass(batch, field, frame);
    CHECK(unshadowed && unshadowed->grow.detail.z == 0.0f &&
          unshadowed->shadowCapacity == 0u);
  }

  TEST("grass should keep fewer blades farther away, smoothly, to none at its "
       "draw distance")
  {
    GrassBatch batch;
    batch.shape.density = 400.0f;
    batch.drawDistance = 200.0f;
    FrameParams frame;
    frame.viewProjection =
        glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 500.0f) *
        glm::lookAt(glm::vec3(0.0f, -5.0f, 2.0f),
                    glm::vec3(0.0f),
                    glm::vec3(0.0f, 0.0f, 1.0f));
    frame.cameraPosition = {0.0f, -5.0f, 2.0f};
    GrassFieldState field;
    field.groundGrid =
        GrassGrid::over({-300.0f, -300.0f}, {300.0f, 300.0f}, 1.0f);
    field.groundArea = 600.0f * 600.0f;
    const std::optional<GrassPlan> plan = planGrass(batch, field, frame);
    CHECK(plan && plan->grows);

    if (!plan || grassLegacyThinning())
      break;

    const GrassGrowUniforms& grow = plan->grow;
    // All kept near the camera (out to 770 cells of 0.05), then fewer, with
    // no step anywhere, and none at the draw distance.
    CHECK(grow.thinning.w == 1.0f && std::abs(grow.thinning.x - 38.5f) < 0.01f);
    CHECK(grassKeptShare(grow, 0.0f) == 1.0f);
    CHECK(grassKeptShare(grow, 38.0f) == 1.0f);
    float last = 1.0f;

    for (float away = 38.5f; away <= 200.0f; away += 0.5f)
    {
      const float share = grassKeptShare(grow, away);
      CHECK(share <= last);
      CHECK(last - share < 0.05f);
      last = share;
    }

    CHECK(grassKeptShare(grow, 200.0f) == 0.0f);

    // Each lattice grown as far as any of its blades are kept, the coarsest
    // to the draw distance.
    for (int k = 0; k < 3; ++k)
    {
      CHECK(grow.reach[k] <= grow.reach[k + 1]);
      const float lowest = std::pow(0.25f, static_cast<float>(k + 1));
      CHECK(grassKeptShare(grow, grow.reach[k]) * 1.2f <= lowest * 1.001f);
    }

    CHECK(grow.reach[3] == 200.0f);

    // Its tiles hidden behind what's drawn opaque can be left out: from the
    // camera's own view, allowing for its blades' shadows (a blade's as long
    // as it's tall with the sun at 45 degrees), unless the sun's too low.
    CHECK(grow.viewProjection == frame.viewProjection);
    CHECK(glm::vec3(grow.eye) == frame.cameraPosition);
    frame.lighting.sun.direction = glm::vec3(1.0f, 0.0f, 1.0f);
    const std::optional<GrassPlan> high = planGrass(batch, field, frame);
    CHECK(high && std::abs(high->grow.forward.w - 1.0f) < 1e-4f);
    frame.lighting.sun.direction = glm::vec3(1.0f, 0.0f, 0.1f);
    const std::optional<GrassPlan> low = planGrass(batch, field, frame);
    CHECK(low && low->grow.forward.w < 0.0f);
  }

  TEST("grass's ground should carry on past its maps over its terrain's "
       "meadow layers, taking over as its blades thin out")
  {
    GrassBatch batch;
    batch.shape.density = 400.0f;
    batch.drawDistance = 120.0f;
    FrameParams frame;
    frame.viewProjection =
        glm::perspective(glm::radians(60.0f), 1.0f, 0.1f, 500.0f) *
        glm::lookAt(glm::vec3(0.0f, -5.0f, 2.0f),
                    glm::vec3(0.0f),
                    glm::vec3(0.0f, 0.0f, 1.0f));
    frame.cameraPosition = {0.0f, -5.0f, 2.0f};
    GrassFieldState field;
    field.groundGrid =
        GrassGrid::over({-300.0f, -300.0f}, {300.0f, 300.0f}, 1.0f);
    field.groundArea = 600.0f * 600.0f;
    const std::optional<GrassPlan> plan = planGrass(batch, field, frame);
    CHECK(plan.has_value());

    if (!plan)
      break;

    // Where the blades start thinning: the ground's look hands over to theirs
    // from afar from there.
    CHECK(plan->draw.far.z == plan->grow.thinning.x);
    CHECK(plan->draw.far.z > 0.0f && plan->draw.far.z < 120.0f);

    // Its blades take some of the sun's light past the reach of their shadows
    // too, the more the denser; none if they cast none.
    CHECK(plan->draw.vertexSun.z > 0.0f);
    GrassBatch other = batch;
    other.shape.density = 200.0f;
    const std::optional<GrassPlan> sparse = planGrass(other, field, frame);
    CHECK(sparse && sparse->draw.vertexSun.z < plan->draw.vertexSun.z);
    other.castsShadows = false;
    const std::optional<GrassPlan> unshaded = planGrass(other, field, frame);
    CHECK(unshaded && unshaded->draw.vertexSun.z == 0.0f);

    // Without a terrain, none past the maps.
    GrassUniforms draw = plan->draw;
    grassFarGround(draw, nullptr);
    CHECK(draw.far.y == 0.0f && draw.far.x == 0.0f &&
          draw.farMeadow == glm::vec4(0.0f));
    // With one, as much as each of its splat map's channels' layers is
    // meadow (a channel with no layer: the first's, as the terrain draws).
    TerrainMaterial terrain;
    terrain.layers.resize(3);
    terrain.layers[0].meadow = 1.0f;
    terrain.layers[1].meadow = 0.0f;
    terrain.layers[2].meadow = 0.5f;
    grassFarGround(draw, &terrain);
    CHECK(draw.far.y == 1.0f && draw.far.x == 1.0f);
    CHECK(draw.farMeadow == glm::vec4(0.0f, 0.5f, 1.0f, 1.0f));
    CHECK(draw.far.z == plan->draw.far.z);
  }

  TEST("grass on a big mesh should grow in a window around the camera, built "
       "again as the camera moves on")
  {
    Harness h;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle land =
        h.system.meshes().add(meshes::plane({2000.0f, 2000.0f}));
    Entity field = h.spawn(land, {0.0f, 0.0f, 0.0f});
    field.addComponent<GrassComponent>(
        GrassComponent{.density = 20.0f, .drawDistance = 40.0f});
    h.frame();
    CHECK(grassModule.windowed(field));
    const GrassGround* ground = grassModule.ground(field);
    const float reach = GrassModule::windowReach(40.0f);
    const glm::vec2 camera(h.system.camera().position());
    CHECK(ground && ground->grid().texelSize().x <= 0.5f);
    CHECK(ground && ground->grid().min.x <= camera.x - reach + 0.5f &&
          ground->grid().max.x >= camera.x + reach - 0.5f);
    CHECK(!h.renderer.grassDrawn.empty());

    // Moved a little: the same window. Moved on: a new one, built in the
    // background, then grown on.
    h.system.camera().target = {1.0f, 0.0f, 0.0f};
    h.frame();
    grassModule.finishWindows();
    CHECK(h.renderer.groundUpdates.empty());
    h.system.camera().target = {300.0f, 0.0f, 0.0f};
    h.frame();
    grassModule.finishWindows();
    h.frame();
    CHECK(h.renderer.groundUpdates.size() == 1u);
    const glm::vec2 moved(h.system.camera().position());
    ground = grassModule.ground(field);
    CHECK(ground && ground->grid().min.x <= moved.x - reach + 0.5f &&
          ground->grid().max.x >= moved.x + reach - 0.5f);

    // A small mesh: all of it, as ever.
    const MeshHandle lawn = h.system.meshes().add(meshes::plane({4.0f, 4.0f}));
    Entity small = h.spawn(lawn, {0.0f, 0.0f, 0.0f});
    small.addComponent<GrassComponent>(GrassComponent{.density = 20.0f});
    h.frame();
    CHECK(!grassModule.windowed(small));
  }

  TEST("a grass's painter should have painted every window's maps by the frame "
       "that first draws it")
  {
    Harness h;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle land =
        h.system.meshes().add(meshes::plane({2000.0f, 2000.0f}));
    Entity field = h.spawn(land, {0.0f, 0.0f, 0.0f});
    field.addComponent<GrassComponent>(
        GrassComponent{.density = 20.0f, .drawDistance = 40.0f});
    const GrassPainter bare = [](GrassMaps& maps, const glm::mat4&)
    { maps.fill(GrassMaps::Bounds, 0.0f); };
    const auto bounds = [&]
    {
      return grassModule.sample(
          field, GrassMaps::Bounds, h.system.camera().position());
    };

    // The first, then one built in the background as the camera moves on.
    grassModule.setPainter(field, bare);
    h.frame();
    CHECK(grassModule.windowed(field));
    CHECK(bounds() == 0.0f);
    h.system.camera().target = {300.0f, 0.0f, 0.0f};
    h.frame();
    grassModule.finishWindows();
    CHECK(bounds() == 0.0f);

    // None any more: grown over again.
    grassModule.setPainter(field, nullptr);
    h.frame();
    grassModule.finishWindows();
    CHECK(bounds() == 1.0f);

    // A small mesh's are painted as they start.
    const MeshHandle lawn = h.system.meshes().add(meshes::plane({4.0f, 4.0f}));
    Entity small = h.spawn(lawn, {0.0f, 0.0f, 0.0f});
    small.addComponent<GrassComponent>(GrassComponent{.density = 20.0f});
    grassModule.setPainter(small, bare);
    h.frame();
    CHECK(!grassModule.windowed(small));
    CHECK(grassModule.sample(small, GrassMaps::Bounds, glm::vec3(0.0f)) ==
          0.0f);
  }

  TEST("in lockstep a grass window built as the camera moves on should be "
       "used the frame after, however soon it was ready")
  {
    Harness h(true);
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle land =
        h.system.meshes().add(meshes::plane({2000.0f, 2000.0f}));
    Entity field = h.spawn(land, {0.0f, 0.0f, 0.0f});
    field.addComponent<GrassComponent>(
        GrassComponent{.density = 20.0f, .drawDistance = 40.0f});
    h.frame();
    CHECK(grassModule.windowed(field));
    const float reach = GrassModule::windowReach(40.0f);

    // Started this frame: long built, but not used until the next.
    h.system.camera().target = {300.0f, 0.0f, 0.0f};
    h.frame();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    h.scene.render();
    CHECK(h.renderer.groundUpdates.empty());
    h.frame();
    CHECK(h.renderer.groundUpdates.size() == 1u);
    const glm::vec2 moved(h.system.camera().position());
    const GrassGround* ground = grassModule.ground(field);
    CHECK(ground && ground->grid().min.x <= moved.x - reach + 0.5f &&
          ground->grid().max.x >= moved.x + reach - 0.5f);
  }

  TEST("a terrain's triplanar layers should get a side-projection exponent "
       "from its sharpness; the others none")
  {
    TerrainMaterial terrain;
    terrain.triplanarSharpness = 0.5f;
    terrain.layers.push_back({.name = "Grass"});
    terrain.layers.push_back({.name = "Rock", .triplanar = true});
    const TerrainUniforms uniforms = terrainMaterialUniforms(terrain);
    CHECK(uniforms.detail[0].w == 0.0f);
    CHECK(uniforms.detail[1].w == 2.5f);
    // Missing layers stand in as the first: not triplanar.
    CHECK(uniforms.detail[4].w == 0.0f);
    terrain.triplanarSharpness = 2.0f;
    CHECK(terrainMaterialUniforms(terrain).detail[1].w == 4.0f);
  }

  TEST("grass on a terrain should grow only where its layers let it, as the "
       "material drawn says")
  {
    Harness h;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle plane =
        h.system.meshes().add(meshes::plane({10.0f, 10.0f}));
    Entity lawn = h.spawn(plane, {0.0f, 0.0f, 0.0f});
    lawn.addComponent<GrassComponent>(GrassComponent{.density = 20.0f});
    // Dirt (no grass) painted over the left half (u below 0.5: x below 0).
    auto terrain = std::make_shared<TerrainMaterial>();
    auto splat = blankSplat(8);

    for (int y = 0; y < 8; ++y)
      for (int x = 0; x < 4; ++x)
        splat->rgba[(std::size_t(y) * 8 + x) * 4] = 255;

    terrain->splat = splat;
    terrain->layers = {TerrainLayer{}, TerrainLayer{.grass = 0.0f}};
    MeshMaterial ground;
    ground.terrain = terrain;
    h.system.meshes().setMaterial("ground", ground);
    lawn.getComponent<MeshRendererComponent>()->materials = {"ground"};

    h.frame();
    CHECK(!h.renderer.mapUpdates.empty());
    const auto coverageAt = [&](float x)
    {
      const auto& update = h.renderer.mapUpdates.back();
      const glm::ivec2 texel(
          glm::floor(update.grid.toTexels(glm::vec2(x, 0.0f))));
      const int width = update.to.x - update.from.x;
      return update.shape[(std::size_t(texel.y - update.from.y) * width +
                           (texel.x - update.from.x)) *
                          4];
    };
    CHECK(!h.renderer.mapUpdates.back().grid.empty());
    CHECK(coverageAt(-3.0f) < 10);
    CHECK(coverageAt(3.0f) == 255);
    // The maps themselves keep it all (the game's to read and wear).
    CHECK(grassModule.maps(lawn) &&
          testing::approx(grassModule.sample(
                              lawn, GrassMaps::Coverage, {-3.0f, 0.0f, 0.0f}),
                          1.0f));

    // Painted: grown again once told.
    paintSplat(*splat, {0.75f, 0.5f}, {0.3f, 0.6f}, 1, 1.0f, 0.0f);
    grassModule.terrainPainted(lawn);
    h.frame();
    CHECK(coverageAt(3.0f) < 10);

    // A plain material again: full grass, as unpainted grass is.
    h.system.meshes().setMaterial("ground", MeshMaterial{});
    h.renderer.mapUpdates.clear();
    h.frame();
    CHECK(!h.renderer.mapUpdates.empty() &&
          h.renderer.mapUpdates.back().grid.empty());
  }

  TEST("grass benders should flatten grass (fitted to their colliders, or a "
       "radius); a rigid body without one never does")
  {
    Harness h;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    const MeshHandle plane =
        h.system.meshes().add(meshes::plane({10.0f, 10.0f}));
    Entity lawn = h.spawn(plane, {0.0f, 0.0f, 0.0f});
    lawn.addComponent<GrassComponent>(GrassComponent{.density = 30.0f});

    // Collider-fitted benders: a ball resting at (-3, 0), a crate (box) at
    // (3, 0); a ball with no bender at (0, 3); and a bender with no physics
    // at (0, -3).
    const MeshHandle ballMesh =
        h.system.meshes().add(meshes::sphere(0.5f, 12, 8));
    Entity ball = h.spawn(ballMesh, {-3.0f, 0.0f, 0.0f});
    ball.addComponent<RigidBody3DComponent>();
    ball.addComponent<SphereCollider3DComponent>(
        SphereCollider3DComponent{0.5f, {0.0f, 0.0f, 0.5f}});
    ball.addComponent<GrassBenderComponent>(
        GrassBenderComponent{.fitColliders = true});
    Entity crate = h.spawn(ballMesh, {3.0f, 0.0f, 0.0f});
    crate.addComponent<RigidBody3DComponent>();
    crate.addComponent<BoxCollider3DComponent>(
        BoxCollider3DComponent{{1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.5f}});
    crate.addComponent<GrassBenderComponent>(
        GrassBenderComponent{.fitColliders = true});
    Entity aloof = h.spawn(ballMesh, {0.0f, 3.0f, 0.0f});
    aloof.addComponent<RigidBody3DComponent>();
    aloof.addComponent<SphereCollider3DComponent>(
        SphereCollider3DComponent{0.5f, {0.0f, 0.0f, 0.5f}});
    Entity walker = h.scene.createEntity();
    walker.addComponent<TransformComponent>(
        TransformComponent{{0.0f, -3.0f, 0.4f}});
    walker.addComponent<GrassBenderComponent>(
        GrassBenderComponent{.radius = 0.4f});

    h.frame(); // builds the field
    h.frame(); // and presses it
    CHECK(grassModule.benders().size() == 3u);
    CHECK(grassModule.flattened(lawn, {-3.0f, 0.0f}) > 0.9f);
    CHECK(grassModule.flattened(lawn, {3.0f, 0.0f}) > 0.9f);
    CHECK(grassModule.flattened(lawn, {0.0f, -3.0f}) > 0.9f);
    CHECK(grassModule.flattened(lawn, {0.0f, 3.0f}) == 0.0f);
    CHECK(grassModule.flattened(lawn, {0.0f, 0.0f}) == 0.0f);
    CHECK(!h.renderer.trampleUpdates.empty());

    // The ball rolls away: where it was springs back over its recovery time.
    ball.getComponent<TransformComponent>()->position = {-3.0f, -3.0f, 5.0f};
    h.scene.update(1.0);
    h.scene.render();
    const float rising = grassModule.flattened(lawn, {-3.0f, 0.0f});
    CHECK(rising > 0.5f && rising < 0.8f); // a third of the way up
    h.scene.update(3.0);
    h.scene.render();
    CHECK(grassModule.flattened(lawn, {-3.0f, 0.0f}) == 0.0f);
  }

  TEST("a grass bender on a mesh should fit it, wherever and however big it "
       "is; else take its radius")
  {
    Harness h;
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    // A wheel: a cylinder 0.4 across, its middle 0.2 up, scaled 1.5.
    const MeshHandle wheelMesh =
        h.system.meshes().add(meshes::cylinder(0.2f, 0.3f, 12));
    Entity wheel = h.spawn(wheelMesh, {2.0f, 1.0f, 0.0f});
    wheel.getComponent<TransformComponent>()->scale = glm::vec3(1.5f);
    wheel.addComponent<GrassBenderComponent>();
    Entity unfitted = h.spawn(wheelMesh, {-2.0f, 0.0f, 0.0f});
    unfitted.addComponent<GrassBenderComponent>(
        GrassBenderComponent{.fitMesh = false, .radius = 0.7f});

    h.frame(); // the module learns the meshes
    h.frame();
    CHECK(grassModule.benders().size() == 2u);

    for (const GrassBender& bender : grassModule.benders())
      if (bender.center.x > 0.0f)
      {
        // Its widest: 0.4 x 1.5 across, so 0.3; its middle where it's placed.
        CHECK(testing::approx(bender.radius, 0.3f));
        CHECK(testing::approx(bender.center.x, 2.0f));
        CHECK(testing::approx(bender.center.y, 1.0f));
      }
      else
        CHECK(testing::approx(bender.radius, 0.7f));
  }

  TEST("UI layers should be drawn over the scene, their buttons clicked, and "
       "clicks on them kept from the game")
  {
    // A layer with a button in the top left, and an object that sees what
    // input the game gets.
    struct Hud : public ui::Layer
    {
      int clicks = 0;
      ui::View body() override
      {
        using namespace ui;
        return VStack{Text("Day 1"), Button("Go", [this] { ++clicks; })}
            .padding()
            .background(Panel())
            .align(Alignment::TopLeading);
      }
    };
    struct Game : public GameObject
    {
      int presses = 0;
      void onProcessInput(const Input& input) override
      {
        presses += input.mouse().mousePressed(MouseButton::Left);
      }
    };

    Harness h;
    UiModule& ui = h.system.withModule<UiModule>(h.scene);
    Hud& hud = h.scene.createObject<Hud>();
    Game& game = h.scene.createObject<Game>();
    h.frame();
    CHECK(!h.renderer.uiDrawn.empty());
    const ui::Hit* button = nullptr;

    for (const ui::Hit& hit : ui.hits())
      if (hit.action)
        button = &hit;

    CHECK(button != nullptr);

    if (!button)
      return testing::report("renderSystemTests");

    const glm::vec2 on(button->rect.x + button->rect.width * 0.5f,
                       button->rect.y + button->rect.height * 0.5f);

    // The scene's input, the UI first (as StandardScene does).
    Input input;
    input.mouse().setViewSize(
        h.renderer.viewportSize().x, h.renderer.viewportSize().y);
    const auto send = [&]
    {
      Input seen = input;
      ui.handleInput(seen);

      for (GameObject* object : std::vector<GameObject*>{&game})
        static_cast<Game*>(object)->onProcessInput(seen);

      input.mouse().beginFrame();
    };

    // Pressed and let go on the button: clicked, and the game saw nothing.
    input.mouse().setPosition(static_cast<int>(on.x), static_cast<int>(on.y));
    input.mouse().pressButton(MouseButton::Left);
    send();
    input.mouse().releaseButton(MouseButton::Left);
    send();
    CHECK(hud.clicks == 1);
    CHECK(game.presses == 0);

    // Off the UI: the game's click.
    input.mouse().setPosition(
        static_cast<int>(h.renderer.viewportSize().x - 5),
        static_cast<int>(h.renderer.viewportSize().y - 5));
    input.mouse().pressButton(MouseButton::Left);
    send();
    input.mouse().releaseButton(MouseButton::Left);
    send();
    CHECK(hud.clicks == 1);
    CHECK(game.presses == 1);

    // Hidden: nothing drawn.
    hud.visible = false;
    h.frame();
    CHECK(h.renderer.uiDrawn.empty());
  }

  TEST("a mesh's icon should be drawn once from the scene's meshes, and none "
       "be made for a mesh there isn't")
  {
    Harness h;
    UiModule& ui = h.system.withModule<UiModule>(h.scene);
    const MeshHandle crate = h.system.meshes().add(
        meshes::box({1.0f, 1.0f, 1.0f}, glm::vec3(0.8f, 0.3f, 0.2f)),
        "test:crate");
    h.frame(); // the module learns the meshes
    const ui::SourceImage* icon = ui.image("test:crate", true);
    CHECK(icon != nullptr && icon->texture != nullptr);

    if (icon && icon->texture)
    {
      CHECK(icon->size() == glm::ivec2(128, 128));
      // Drawn, on nothing, into its place on an atlas page: some pixels
      // solid, its corner clear.
      const UiTexture& page = *icon->texture;
      const glm::ivec2 at(
          glm::round(glm::vec2(icon->level[0].uv.x, icon->level[0].uv.y) *
                     glm::vec2(page.size)));
      const auto alpha = [&](int x, int y)
      {
        return page
            .pixels[(std::size_t(at.y + y) * page.size.x + (at.x + x)) * 4 + 3];
      };
      bool solid = false;

      for (int y = 0; y < 128; ++y)
        for (int x = 0; x < 128; ++x)
          solid = solid || alpha(x, y) > 200;

      CHECK(solid && alpha(0, 0) == 0);
      CHECK(ui.image("test:crate", true) == icon); // once
      // By handle (Image::mesh(MeshHandle)), the same picture.
      CHECK(ui.image("#" + std::to_string(crate.id), true) != nullptr);
    }

    CHECK(ui.image("test:nothing", true) == nullptr);
    CHECK(ui.image("no/such/file.png", false) == nullptr);
  }

  TEST("the clock should run while animating, and hold while not")
  {
    Harness h;
    h.scene.update(0.5);
    h.scene.render();
    CHECK(testing::approx(h.renderer.frame.time, 0.5f));
    h.system.setAnimating(false);
    h.scene.update(2.0);
    h.scene.render();
    CHECK(testing::approx(h.renderer.frame.time, 0.5f)); // held
    h.system.setAnimating(true);
    h.scene.update(0.25);
    h.scene.render();
    CHECK(testing::approx(h.renderer.frame.time, 0.75f)); // on from there
  }

  TEST("the scene's wind should reach the renderer as it is each frame, still "
       "air by default")
  {
    Harness h;
    h.frame();
    CHECK(h.renderer.frame.wind.speed == 0.0f);
    // A light stir even in calm air.
    CHECK(testing::approx(h.renderer.frame.sway, kSwayAtBreeze * kLeastSway));

    // Things sway as hard as its speed makes them: twice a breeze's at 8 m/s.
    Wind& wind = h.scene.requireSceneData<Wind>();
    wind = Wind{.direction = 90.0f, .speed = 8.0f, .gustiness = 0.2f};
    h.frame();
    CHECK(testing::approx(h.renderer.frame.wind.direction, 90.0f));
    CHECK(testing::approx(h.renderer.frame.sway, 0.7f));
    wind.speed = 1.6f;
    h.frame();
    CHECK(testing::approx(h.renderer.frame.sway, 0.14f));
  }

  TEST("the scene camera's depth of field, focused where the view is, should "
       "reach the renderer")
  {
    Harness h;
    h.frame();
    CHECK(!h.renderer.frame.depthOfField.enabled); // no camera: none
    CHECK(testing::approx(
        h.renderer.frame.focusDistance, h.system.camera().distance));

    Entity eye = h.scene.createEntity();
    eye.addComponent<TransformComponent>();
    CameraComponent lens;
    lens.depthOfField = true;
    lens.focusDistance = 7.0f;
    lens.fStop = 1.4f;
    lens.sensorHeight = 15.0f;
    lens.maxBlur = 0.1f;
    eye.addComponent<CameraComponent>(lens);
    h.frame();
    CHECK(h.renderer.frame.depthOfField.enabled);
    CHECK(testing::approx(h.renderer.frame.depthOfField.fStop, 1.4f));
    CHECK(testing::approx(h.renderer.frame.depthOfField.sensorHeight, 15.0f));
    CHECK(testing::approx(h.renderer.frame.depthOfField.maxBlur, 0.1f));
    CHECK(testing::approx(h.renderer.frame.focusDistance, 7.0f));

    // Looking around freely (the editor), focused on its own target.
    h.system.setFollowSceneCamera(false);
    h.system.camera().distance = 12.0f;
    h.frame();
    CHECK(h.renderer.frame.depthOfField.enabled);
    CHECK(testing::approx(h.renderer.frame.focusDistance, 12.0f));
  }

  TEST("how thick the scene's fog is should be its Fog's, live")
  {
    Harness h;
    h.scene.requireSceneData<Fog>().density = 0.003f;
    h.system.setFogSettings({.enabled = true});
    h.frame();
    CHECK(testing::approx(h.renderer.frame.fogDensity, 0.003f));
    h.scene.requireSceneData<Fog>().density = 0.03f;
    h.frame();
    CHECK(testing::approx(h.renderer.frame.fogDensity, 0.03f));
  }

  TEST("a zero-size viewport should skip the frame")
  {
    Harness h;
    h.renderer.setViewportSize({0, 0});
    h.frame();
    CHECK(h.renderer.frames == 0);
  }

  TEST("meshes should be freed with the render system")
  {
    MockRenderer renderer;
    {
      AssetStore store;
      Scene scene{0, SceneBackends{.assetStore = store, .renderer = &renderer}};
      auto& system = scene.addSystem<RenderSystem>(renderer);
      system.meshes().add(meshes::box({1, 1, 1}));
      system.meshes().add(meshes::plane({1, 1}));
      CHECK(renderer.live.size() == 2u);
    }
    CHECK(renderer.live.empty());
  }

  TEST("a mesh loading in the background should draw once it has loaded, under "
       "the same handle")
  {
    Harness h;
    MeshLibrary& meshes = h.system.meshes();
    const MeshData box = meshes::box({1, 1, 1});
    bool ready = false;
    MeshLibrary::Provider provider;
    provider.load = [](MeshLibrary& library, std::string_view name)
    { return library.pending(name); };
    provider.loaded = [&](std::string_view, bool& waiting) -> const MeshData*
    {
      waiting = !ready;
      return ready ? &box : nullptr;
    };
    meshes.setProvider(provider);

    const MeshHandle handle = meshes.resolve("asset:crate");
    CHECK(handle.valid());
    CHECK(meshes.isPending(handle));
    CHECK(meshes.resolve("asset:crate") == handle); // one stand-in per name
    h.spawn(handle, {0.0f, 0.0f, 0.0f});
    h.frame();
    CHECK(h.renderer.batches.empty()); // nothing to draw yet
    CHECK(h.renderer.live.empty());

    meshes.fulfilPending(); // still loading: unchanged
    CHECK(meshes.isPending(handle));

    ready = true;
    meshes.fulfilPending();
    CHECK(!meshes.isPending(handle));
    CHECK(!meshes.isMissing(handle));
    CHECK(meshes.pendingCount() == 0u);
    CHECK(meshes.bounds(handle) != nullptr);
    CHECK(meshes.nameOf(handle) ==
          "asset:crate"); // saved scenes keep naming it
    h.frame();
    CHECK(h.renderer.batches.size() == 1u);
    CHECK(h.renderer.batches[0].mesh ==
          meshes.gpuHandle(handle)); // the renderer's own handle
    CHECK(h.renderer.live.size() == 1u);

    meshes.remove(handle);
    CHECK(h.renderer.live.empty());
  }

  TEST("a mesh that fails to load in the background should stay a stand-in")
  {
    Harness h;
    MeshLibrary& meshes = h.system.meshes();
    MeshLibrary::Provider provider;
    provider.load = [](MeshLibrary& library, std::string_view name)
    { return library.pending(name); };
    provider.loaded = [](std::string_view, bool& waiting) -> const MeshData*
    {
      waiting = false;
      return nullptr;
    };
    meshes.setProvider(provider);
    const MeshHandle handle = meshes.resolve("asset:broken");
    meshes.fulfilPending();
    CHECK(!meshes.isPending(handle));
    CHECK(meshes.isMissing(handle));
    CHECK(meshes.bounds(handle) == nullptr);
  }

  TEST("kept vertices should give a mesh's data back")
  {
    Harness h;
    MeshLibrary::setKeepVertices(true);
    const MeshData box = meshes::box({1, 2, 3}, glm::vec3(0.5f));
    const MeshHandle kept = h.system.meshes().add(box);
    MeshLibrary::setKeepVertices(false);
    const MeshHandle notKept = h.system.meshes().add(box);
    const std::optional<MeshData> data = h.system.meshes().meshData(kept);
    CHECK(data && data->vertices.size() == box.vertices.size() &&
          data->indices == box.indices);
    CHECK(data && data->vertices[0].color == box.vertices[0].color);
    CHECK(!h.system.meshes().meshData(notKept));
  }

  TEST("an empty mesh should not upload")
  {
    Harness h;
    CHECK(!h.system.meshes().add(MeshData{}).valid());
    CHECK(h.system.meshes().size() == 0u);
  }

  TEST("objects with their own materials should batch apart, uploading each "
       "once")
  {
    Harness h;
    MeshLibrary::Provider provider;
    int loads = 0;
    provider.loadMaterial =
        [&loads](std::string_view name) -> std::shared_ptr<const MeshMaterial>
    {
      ++loads;
      return name == "wood" ? std::make_shared<MeshMaterial>() : nullptr;
    };
    h.system.meshes().setProvider(provider);

    const MeshHandle box = h.system.meshes().add(meshes::box({1, 1, 1}));
    h.spawn(box, {0.0f, -2.0f, 0.0f});

    for (const float y : {0.0f, 2.0f})
      h.spawn(box, {0.0f, y, 0.0f})
          .getComponent<MeshRendererComponent>()
          ->materials = {"wood"};

    // A missing material, or an empty slot, is the mesh's own: batches with the
    // first.
    h.spawn(box, {0.0f, 4.0f, 0.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"missing"};
    h.spawn(box, {0.0f, 6.0f, 0.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {""};

    h.frame();
    h.frame();

    CHECK(h.renderer.batches.size() == 2u);
    const auto wood = std::find_if(h.renderer.batches.begin(),
                                   h.renderer.batches.end(),
                                   [](const auto& batch)
                                   { return !batch.materials.empty(); });
    CHECK(wood != h.renderer.batches.end());

    if (wood != h.renderer.batches.end())
    {
      CHECK(wood->instances == 2u);
      CHECK(wood->materials.size() == 1u);
    }

    CHECK(h.renderer.liveMaterials.size() == 1u);
    CHECK(loads == 2); // wood and missing, each asked for once
  }

  TEST("a material set from game code should be made once, then updated in "
       "place")
  {
    Harness h;
    MeshMaterial painted;
    painted.baseColor = glm::vec4(0.5f);
    const MaterialHandle first =
        h.system.meshes().setMaterial("game:painted", painted);
    CHECK(first.valid());
    CHECK(h.system.meshes().material("game:painted") == first);
    painted.baseColor = glm::vec4(1.0f);
    const int updates = h.renderer.materialUpdates;
    CHECK(h.system.meshes().setMaterial("game:painted", painted) == first);
    CHECK(h.renderer.materialUpdates == updates + 1);
    CHECK(h.renderer.liveMaterials.size() == 1u);
  }

  TEST("reloading a material should update it in place")
  {
    Harness h;
    MeshLibrary::Provider provider;
    provider.loadMaterial = [](std::string_view)
    { return std::make_shared<const MeshMaterial>(); };
    h.system.meshes().setProvider(provider);
    const MaterialHandle wood = h.system.meshes().material("wood");
    h.system.meshes().reloadMaterial("wood");
    CHECK(h.system.meshes().material("wood") == wood);
    CHECK(h.renderer.materialUpdates == 1);
    h.system.meshes().reloadMaterial("never loaded"); // ignored
    CHECK(h.renderer.materialUpdates == 1);
  }

  TEST("a visual style should stand in for the scene's look while it's on, "
       "and re-balance its light")
  {
    Harness h;
    std::vector<std::string> asked;
    VisualStyle style;
    style.grading.toneMapper = ToneMapper::Aces;
    style.grading.exposure = 0.5f;
    style.sunIntensity = 2.0f;
    style.ambientTint = {0.5f, 1.0f, 1.0f};
    style.skyIntensity = 0.5f;
    style.bloom = BloomSettings{.intensity = 0.1f, .radius = 2.0f};
    style.shadowSoftness = 3.0f;
    h.system.setStyleSource(
        [&](std::string_view name) -> std::optional<VisualStyle>
        {
          asked.emplace_back(name);

          if (name == "asset:real")
            return style;

          return std::nullopt;
        });

    AmbientLighting& ambient = h.ambient();
    ambient.skyColor = {0.4f, 0.6f, 0.8f};
    h.system.setFogSettings({.enabled = true, .maxOpacity = 0.3f});
    ColorGrading own;
    own.saturation = 1.5f;
    h.system.setColorGrading(own);

    // No style: the scene's own look, its light as it is.
    h.frame();
    CHECK(h.renderer.frame.grading == own);
    CHECK(h.renderer.frame.lightBalance.neutral());
    CHECK(testing::approx(h.renderer.frame.lighting.skyColor.g, 0.6f));
    CHECK(testing::approx(
        h.renderer.frame.bloom.intensity, BloomSettings{}.intensity));

    // On: its grading, bloom and shadow softness; the fog it leaves alone
    // stays the scene's; the sun doubled, ambient tinted, the sky halved.
    CHECK(h.system.setVisualStyle("asset:real"));
    CHECK(h.system.visualStyle() != nullptr);
    h.frame();
    CHECK(h.renderer.frame.grading == style.grading);
    CHECK(testing::approx(h.renderer.frame.bloom.radius, 2.0f));
    CHECK(testing::approx(h.renderer.frame.shadows.softness, 3.0f));
    CHECK(testing::approx(h.renderer.frame.fog.maxOpacity, 0.3f));
    CHECK(h.renderer.frame.lightBalance.sun == glm::vec3(2.0f));
    CHECK(h.renderer.frame.lightBalance.ambient == style.ambientTint);
    CHECK(testing::approx(h.renderer.frame.lighting.skyColor.g, 0.3f));
    // The scene's own settings are untouched: they come back with it off.
    CHECK(h.system.colorGrading() == own);
    CHECK(testing::approx(ambient.skyColor.g, 0.6f));

    // A day/night cycle setting the lighting each frame stays re-balanced.
    ambient.skyColor = {1.0f, 1.0f, 1.0f};
    h.frame();
    CHECK(testing::approx(h.renderer.frame.lighting.skyColor.r, 0.5f));

    // One it can't load: the name kept, the scene's own look.
    CHECK(!h.system.setVisualStyle("asset:gone"));
    CHECK(h.system.visualStyleName() == "asset:gone");
    h.frame();
    CHECK(h.renderer.frame.grading == own);

    // Off.
    CHECK(h.system.setVisualStyle(""));
    h.frame();
    CHECK(h.renderer.frame.grading == own);
    CHECK(h.renderer.frame.lightBalance.neutral());
    CHECK(testing::approx(
        h.renderer.frame.shadows.softness, ShadowSettings{}.softness));

    // Given as is (an edit being previewed), not loaded.
    const std::size_t asks = asked.size();
    VisualStyle edited = style;
    edited.grading.exposure = -1.0f;
    h.system.setVisualStyle("asset:real", edited);
    h.frame();
    CHECK(asked.size() == asks);
    CHECK(testing::approx(h.renderer.frame.grading.exposure, -1.0f));
    // Reloading reads it again (the saved one).
    h.system.reloadVisualStyle();
    h.frame();
    CHECK(testing::approx(h.renderer.frame.grading.exposure, 0.5f));
  }

  TEST("the rain and the global shader parameters should reach "
       "the frame, the clouds drifting on the wind while the clock runs")
  {
    Harness h;
    h.rain().intensity = 1.5f; // clamped
    h.clouds().darkness = 0.25f;
    ShaderGlobals& globals = h.scene.requireSceneData<ShaderGlobals>();
    setShaderGlobal(globals, "wetness", 0.5f);
    setShaderGlobal(globals, "puddles", 2.0f); // clamped
    setShaderGlobal(globals, "pulse", glm::vec4(1.0f, 2.0f, 3.0f, 4.0f));
    setShaderGlobal(globals, "unread", 5.0f);
    // A shader reads the pulse (as a graph's Global Parameter node would).
    const int pulse = shaderGlobalSlot("pulse");
    CHECK(pulse > static_cast<int>(kShaderGlobalPuddles));
    h.scene.requireSceneData<Wind>() = Wind{.direction = 0.0f, .speed = 10.0f};
    h.frame();
    CHECK(h.renderer.frame.rainfall == 1.0f);
    CHECK(h.renderer.frame.globals[kShaderGlobalWetness].x == 0.5f);
    CHECK(h.renderer.frame.globals[kShaderGlobalPuddles].x == 1.0f);
    CHECK(findShaderGlobalSlot("unread") == -1);
    CHECK(h.renderer.frame.globals[static_cast<std::size_t>(pulse)] ==
          glm::vec4(1.0f, 2.0f, 3.0f, 4.0f));
    CHECK(glm::distance(windVelocity(h.renderer.frame.wind),
                        glm::vec2(10.0f, 0.0f)) < 1e-5f);

    // 100 s at 10 m/s: a kilometre; not while it's stopped.
    const glm::vec2 before = h.renderer.frame.cloudDrift;
    h.scene.update(100.0);
    h.scene.render();
    CHECK(std::abs(h.renderer.frame.cloudDrift.x - before.x - 1.0f) < 1e-3f);
    h.system.setAnimating(false);
    h.scene.update(100.0);
    h.scene.render();
    CHECK(std::abs(h.renderer.frame.cloudDrift.x - before.x - 1.0f) < 1e-3f);

    // Under a physical sky, clouds have their light; and lamps stand out more
    // against an overcast day.
    h.light().direction = {0.5f, -0.2f, 0.8f};
    SkySettings physical;
    physical.model = SkyModel::Physical;
    h.system.setSkySettings(physical);
    h.frame();
    const FrameSky clear = h.renderer.frame.sky;
    CHECK(clear.cloudCover == 0.0f);
    h.clouds().cover = 1.0f;
    h.frame();
    h.system.finishSkyWork();
    h.frame();
    const FrameSky overcast = h.renderer.frame.sky;
    CHECK(overcast.cloudCover == 1.0f);
    CHECK(overcast.cloudDarkness == 0.25f);
    CHECK(overcast.cloudLight.r > 0.5f);
    CHECK(overcast.cloudBase.r > 0.0f);
    CHECK(overcast.cloudBase.r < overcast.cloudLight.r);
    CHECK(overcast.sunLight.r < clear.sunLight.r * 0.5f);
    // The sky's light greyer (a cloud deck can be as bright overhead as a
    // clear blue sky, but not as blue).
    const glm::vec3 overcastSky = overcast.irradiance.at({0, 0, 1});
    const glm::vec3 clearSky = clear.irradiance.at({0, 0, 1});
    CHECK(overcastSky.b / overcastSky.r < clearSky.b / clearSky.r);
    CHECK(overcast.lampContrast > clear.lampContrast);
  }

  TEST("rain should drift on the wind it's had, its slant eased toward "
       "a gust")
  {
    Harness h;
    Wind& wind = h.scene.requireSceneData<Wind>();
    wind = Wind{.direction = 0.0f, .speed = 5.0f};
    h.scene.update(10.0);
    h.scene.render();
    // 10 s at 0.8 x 5 m/s.
    CHECK(std::abs(h.renderer.frame.rainDrift.x - 40.0f) < 1e-2f);
    CHECK(glm::distance(h.renderer.frame.rainWind, glm::vec2(5.0f, 0.0f)) <
          1e-5f);
    // A sudden gust turns the drops over a second or so, not at once.
    wind.direction = glm::degrees(std::atan2(5.0f, -15.0f));
    wind.speed = glm::length(glm::vec2(-15.0f, 5.0f));
    h.scene.update(0.1);
    h.scene.render();
    CHECK(h.renderer.frame.rainWind.x > -2.0f);
    CHECK(h.renderer.frame.rainWind.x < 5.0f);
    CHECK(h.renderer.frame.rainDrift.x > 40.0f - 1.0f);
  }

  TEST("lightning should flash in the frame, cast a near strike's shadow, "
       "and be gone once it has faded")
  {
    Harness h;
    h.light().direction = {0.3f, 0.2f, -0.5f}; // night
    h.clouds().cover = 1.0f;
    SkySettings physical;
    physical.model = SkyModel::Physical;
    h.system.setSkySettings(physical);
    h.frame();
    CHECK(!h.renderer.frame.lightning.active);

    const std::size_t meshes = h.system.meshes().size();
    const glm::vec3 where(200.0f, 100.0f, 0.0f);
    const auto strikeAt = [&](bool inCloud, float hold)
    {
      Entity bolt = h.scene.createEntity();
      bolt.addComponent<TransformComponent>(TransformComponent{where});
      LightningComponent strike;
      strike.seed = 7;
      strike.inCloud = inCloud;
      strike.hold = hold;
      bolt.addComponent<LightningComponent>(strike);
      return bolt;
    };
    const Entity bolt = strikeAt(false, 0.0f); // the first stroke's peak
    h.frame();
    const FrameLightning& flash = h.renderer.frame.lightning;
    CHECK(flash.active);
    CHECK(flash.channel);
    CHECK(flash.low == where);
    CHECK(flash.high.z > 1000.0f);
    CHECK(flash.channelLight.b > 0.0f);
    CHECK(flash.cloudGlow.b > 0.0f);
    // Its shadow's light: the frame's last, casting a shadow.
    CHECK(flash.shadowLight >= 0);
    CHECK(static_cast<std::size_t>(flash.shadowLight) + 1 ==
          h.renderer.frame.pointLights.size());
    CHECK(h.renderer.frame.pointLights.back().castsShadow);

    // Held, it stays; let go, it fades and is finished, its meshes freed.
    h.scene.update(5.0);
    h.scene.render();
    LightningComponent& strike = *bolt.getComponent<LightningComponent>();
    CHECK(!strike.finished);
    CHECK(strike.channel.valid());
    CHECK(h.system.meshes().size() > meshes);
    strike.hold = -1.0f;
    h.scene.update(strike.duration + 0.1);
    h.scene.render();
    CHECK(strike.finished);
    CHECK(!strike.channel.valid());
    CHECK(h.system.meshes().size() == meshes);
    CHECK(!h.renderer.frame.lightning.active);
    CHECK(h.renderer.frame.lightning.shadowLight == -1);

    // An in-cloud strike only lights the clouds.
    const Entity inCloud = strikeAt(true, -1.0f);
    h.frame();
    CHECK(h.renderer.frame.lightning.active);
    CHECK(!h.renderer.frame.lightning.channel);
    CHECK(h.renderer.frame.lightning.shadowLight == -1);
    h.scene.destroyEntity(inCloud);

    // Destroyed while flashing, its meshes go with it; past four at once, the
    // oldest finish.
    const Entity gone = strikeAt(false, 0.0f);
    h.frame();
    CHECK(h.system.meshes().size() > meshes);
    h.scene.destroyEntity(gone);
    h.frame();
    CHECK(h.system.meshes().size() == meshes);
    std::vector<Entity> storm;

    for (int i = 0; i < 6; ++i)
    {
      storm.push_back(strikeAt(false, -1.0f));
      h.scene.update(0.01);
      h.scene.render();
    }

    int flashing = 0;

    for (const Entity& one : storm)
      flashing +=
          one.getComponent<const LightningComponent>()->finished ? 0 : 1;

    CHECK(flashing == 4);
    CHECK(storm[0].getComponent<LightningComponent>()->finished);
    CHECK(!storm[5].getComponent<const LightningComponent>()->finished);

    // One with nowhere to strike is finished at once.
    Entity nowhere = h.scene.createEntity();
    nowhere.addComponent<LightningComponent>();
    h.frame();
    CHECK(nowhere.getComponent<LightningComponent>()->finished);
  }

  TEST("a flat sky should light from its directional light as it is, "
       "whatever its celestial bodies")
  {
    Harness h;
    DirectionalLighting& light = h.light();
    light.direction = {0.3f, 0.2f, 0.9f};
    CelestialBodies& bodies = h.bodies();
    bodies.sunDirection = {0.0f, 0.0f, -1.0f};
    bodies.moonDirection = {0.2f, 0.1f, 0.9f};
    h.frame();
    CHECK(h.renderer.frame.lighting.sun.direction == light.direction);
    CHECK(h.renderer.frame.shadows.enabled);
  }

  TEST("a physical sky should light the frame from the sun's direction, "
       "working its diffuse light out again only when the sun has moved")
  {
    Harness h;
    CelestialBodies& sky = h.bodies();
    sky.sunDirection = {0.5f, -0.2f, 0.8f};

    // Flat (the default): no model.
    h.frame();
    CHECK(!h.renderer.frame.sky.physical);

    SkySettings physical;
    physical.model = SkyModel::Physical;
    h.system.setSkySettings(physical);
    h.frame();
    const FrameSky first = h.renderer.frame.sky;
    CHECK(first.physical != nullptr);
    CHECK(first.sunLight.r > 0.5f);
    CHECK(first.irradiance.at({0, 0, 1}).b > 0.05f);
    CHECK(glm::length(first.toSun - glm::normalize(sky.sunDirection)) < 1e-5f);

    // The same sun: nothing worked out again; the same model kept.
    h.frame();
    CHECK(h.renderer.frame.sky.revision == first.revision);
    CHECK(h.renderer.frame.sky.physical == first.physical);
    // A hair's move: still not; a degree: again.
    sky.sunDirection = {0.5f, -0.2001f, 0.8f};
    h.frame();
    CHECK(h.renderer.frame.sky.revision == first.revision);
    // (In the background: the frame keeps the old until it's ready.)
    sky.sunDirection = {0.5f, -0.2f, 0.75f};
    h.frame();
    h.system.finishSkyWork();
    h.frame();
    CHECK(h.renderer.frame.sky.revision != first.revision);
    CHECK(glm::length(h.renderer.frame.sky.toSun -
                      glm::normalize(sky.sunDirection)) < 1e-5f);

    // Set: no sun, no shadows.
    sky.sunDirection = {0.5f, -0.2f, -0.3f};
    h.frame();
    CHECK(h.renderer.frame.sky.sunLight == glm::vec3(0.0f));
    CHECK(!h.renderer.frame.shadows.enabled);

    // A full moon up: it lights the frame in the sun's place, casting
    // shadows, and the night sky glows brighter under it.
    sky.moonDirection = {-0.3f, -0.2f, 0.8f};
    sky.moonPhase = 1.0f;

    // (Twice: the setting sun's may still have been being worked out.)
    for (int i = 0; i < 2; ++i)
    {
      h.frame();
      h.system.finishSkyWork();
    }

    h.frame();
    const FrameSky moonlit = h.renderer.frame.sky;
    CHECK(moonlit.moonLit);
    CHECK(moonlit.sunLight.b > 0.002f);
    CHECK(moonlit.night > 1.05f);
    CHECK(h.renderer.frame.shadows.enabled);
    CHECK(glm::length(h.renderer.frame.lighting.sun.direction -
                      glm::normalize(sky.moonDirection)) < 1e-5f);
    CHECK(glm::length(moonlit.toSun -
                      glm::normalize(glm::vec3(0.5f, -0.2f, -0.3f))) < 1e-5f);
    // A half moon gives less; clouds less again.
    sky.moonPhase = 0.5f;
    h.frame();
    CHECK(h.renderer.frame.sky.sunLight.b < moonlit.sunLight.b * 0.5f);
    sky.moonPhase = 1.0f;
    h.clouds().cover = 1.0f;
    h.frame();
    CHECK(h.renderer.frame.sky.sunLight.b < moonlit.sunLight.b * 0.5f);
    CHECK(h.renderer.frame.sky.cloudCover == 1.0f);
    // Set too: nothing shines.
    h.clouds().cover = 0.0f;
    sky.moonDirection = {-0.3f, -0.2f, -0.5f};
    h.frame();
    CHECK(!h.renderer.frame.sky.moonLit);
    CHECK(!h.renderer.frame.shadows.enabled);

    // A style's sky replaces the scene's; its sky balance scales it.
    VisualStyle style;
    style.sky = SkySettings{};
    h.system.setVisualStyle("asset:flat", style);
    h.frame();
    CHECK(!h.renderer.frame.sky.physical);
    style.sky = physical;
    style.skyIntensity = 0.5f;
    h.system.setVisualStyle("asset:physical", style);
    h.system.setSkySettings({});
    h.frame();
    CHECK(h.renderer.frame.sky.physical != nullptr);
    CHECK(h.renderer.frame.sky.scale == glm::vec3(0.5f));

    // A 2D game's sky is always flat.
    h.system.setSpace2D(Space2D{});
    h.frame();
    CHECK(!h.renderer.frame.sky.physical);
  }

  TEST("shadow cascades should keep their sizes as the camera zooms (no "
       "popping)")
  {
    Harness h;
    ShadowSettings shadows;
    shadows.cascades = 4;
    shadows.cascadeDistance = 700.0f;
    h.system.setShadowSettings(shadows);
    h.system.camera().distance = 10.0f;
    h.frame();
    const SunCascades close = h.renderer.frame.cascades;
    CHECK(close.count > 1);

    for (const float distance : {11.0f, 40.0f, 150.0f})
    {
      h.system.camera().distance = distance;
      h.frame();

      for (uint32_t i = 0; i < close.count; ++i)
      {
        const SunCascade& cascade = h.renderer.frame.cascades.cascades[i];
        CHECK(cascade.radius == close.cascades[i].radius);
        CHECK(cascade.splitFar == close.cascades[i].splitFar);
      }
    }
  }

  TEST("shadow cascades should reach along the view when asked for, and the "
       "one map stay as ever otherwise")
  {
    Harness h;
    h.light().direction = {0.4f, -0.3f, 0.8f};

    h.frame();
    CHECK(h.renderer.frame.shadows.enabled);
    CHECK(h.renderer.frame.cascades.count == 0);
    const glm::mat4 single = h.renderer.frame.lightViewProjection;

    VisualStyle style;
    style.shadowCascades = 4;
    style.shadowCascadeDistance = 150.0f;
    h.system.setVisualStyle("asset:far", style);
    h.frame();
    const SunCascades& cascades = h.renderer.frame.cascades;
    CHECK(cascades.count == 4);
    CHECK(cascades.cascades[3].splitFar <= 150.0f + 1e-3f);
    CHECK(h.renderer.frame.shadows.cascades == 4u);

    // Off again: the one map, exactly as before.
    h.system.setVisualStyle("");
    h.frame();
    CHECK(h.renderer.frame.cascades.count == 0);
    CHECK(h.renderer.frame.lightViewProjection == single);

    // A 2D game: the one map.
    ShadowSettings shadows = h.system.shadowSettings();
    shadows.cascades = 3;
    h.system.setShadowSettings(shadows);
    h.frame();
    CHECK(h.renderer.frame.cascades.count == 3);
    h.system.setSpace2D(Space2D{});
    h.frame();
    CHECK(h.renderer.frame.cascades.count == 0);
  }

  TEST("contact shadows should be the scene's or its style's, a 3D scene's "
       "only")
  {
    Harness h;
    h.frame();
    CHECK(!h.renderer.frame.contactShadows.enabled); // off by default

    h.system.setContactShadowSettings({.enabled = true, .length = 0.4f});
    h.frame();
    CHECK(h.renderer.frame.contactShadows.enabled);
    CHECK(h.renderer.frame.contactShadows.length == 0.4f);

    // A style's stand in for the scene's while it's set.
    VisualStyle style;
    style.contactShadows = ContactShadowSettings{
        .enabled = true, .length = 0.9f, .thickness = 0.5f, .strength = 0.6f};
    h.system.setVisualStyle("asset:contact", style);
    h.frame();
    CHECK(h.renderer.frame.contactShadows == *style.contactShadows);
    h.system.setVisualStyle("");
    h.frame();
    CHECK(h.renderer.frame.contactShadows.length == 0.4f);

    // A 2D game has none.
    h.system.setSpace2D(Space2D{});
    h.frame();
    CHECK(!h.renderer.frame.contactShadows.enabled);
  }

  TEST("materials should draw as their variants for the visual style's tag, "
       "switching live, without loading anything more per frame")
  {
    Harness h;
    MeshLibrary& library = h.system.meshes();
    MeshLibrary::Provider provider;
    int loads = 0;
    provider.loadMaterial =
        [&loads](std::string_view name) -> std::shared_ptr<const MeshMaterial>
    {
      ++loads;
      auto material = std::make_shared<MeshMaterial>();

      if (name == "turf")
        material->variants = {
            {"realistic", "turf real"}, {"painted", "turf painted"}};

      if (name == "turf real" || name == "turf painted")
        material->roughness = 0.5f;

      if (name == "turf real") // not followed (a variant's own variant)
        material->variants = {{"realistic", "turf painted"}};

      return name == "nothing" ? nullptr : material;
    };
    library.setProvider(provider);

    const MeshHandle box = library.add(meshes::box({1, 1, 1}));
    h.spawn(box, {0.0f, 0.0f, 0.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"turf"};
    h.spawn(box, {0.0f, 2.0f, 0.0f})
        .getComponent<MeshRendererComponent>()
        ->materials = {"stone"};
    GrassModule& grassModule = h.system.withModule<GrassModule>(h.renderer);
    (void)grassModule;
    const MeshHandle plane = library.add(meshes::plane({4.0f, 4.0f}));
    Entity lawn = h.spawn(plane, {0.0f, 0.0f, 0.0f});
    lawn.addComponent<GrassComponent>(
        GrassComponent{.material = "turf", .density = 20.0f});

    const auto drawnMaterials = [&]
    {
      std::vector<MaterialHandle> out;

      for (const auto& batch : h.renderer.batches)
        out.insert(out.end(), batch.materials.begin(), batch.materials.end());

      return out;
    };
    const auto has =
        [](const std::vector<MaterialHandle>& list, MaterialHandle material)
    { return std::find(list.begin(), list.end(), material) != list.end(); };

    h.frame();
    const MaterialHandle turf = library.material("turf");
    const MaterialHandle stone = library.material("stone");
    CHECK(has(drawnMaterials(), turf) && has(drawnMaterials(), stone));
    CHECK(h.renderer.grassDrawn.size() == 1u &&
          h.renderer.grassDrawn[0].material == turf);
    CHECK(loads == 2); // no variant loaded while none is asked for

    // The style's tag: turf draws as its variant (grass too), stone as itself.
    VisualStyle realistic;
    realistic.materialVariant = "realistic";
    h.system.setVisualStyle("asset:realistic", realistic);
    CHECK(library.materialVariant() == "realistic");
    h.frame();
    const MaterialHandle real = library.material("turf");
    CHECK(real.valid() && real != turf);
    CHECK(library.materialData(real)->roughness == 0.5f);
    CHECK(has(drawnMaterials(), real) && !has(drawnMaterials(), turf));
    CHECK(has(drawnMaterials(), stone));
    CHECK(h.renderer.grassDrawn.size() == 1u &&
          h.renderer.grassDrawn[0].material == real);
    // The variant asked as itself doesn't follow its own variant.
    CHECK(library.material("turf real") == real);
    const int loaded = loads;

    for (int i = 0; i < 3; ++i)
      h.frame();

    CHECK(loads == loaded); // nothing more loads frame to frame

    // Another tag, then none: back to the material itself, live.
    VisualStyle painted;
    painted.materialVariant = "painted";
    h.system.setVisualStyle("asset:painted", painted);
    h.frame();
    const MaterialHandle paint = library.material("turf");
    CHECK(paint != real && paint != turf);
    CHECK(has(drawnMaterials(), paint));
    h.system.setVisualStyle("");
    h.frame();
    CHECK(library.material("turf") == turf);
    CHECK(has(drawnMaterials(), turf) && !has(drawnMaterials(), paint));

    // A tag none has, and a variant that can't load: themselves.
    library.setMaterialVariant("unknown");
    CHECK(library.material("turf") == turf);
    MeshMaterial broken;
    broken.variants = {{"realistic", "nothing"}};
    const MaterialHandle game = library.setMaterial("game:broken", broken);
    library.setMaterialVariant("realistic");
    CHECK(library.material("game:broken") == game);

    // Materials loaded after the tag is set resolve straight away.
    CHECK(library.material("turf") == real);

    // Every material (variants included) is freed with the library.
    const std::size_t live = h.renderer.liveMaterials.size();
    CHECK(live >= 5u);
  }

  TEST("a style's material overrides should draw a game's own material as "
       "another, and a terrain standing in for a painted one keep its paint")
  {
    Harness h;
    MeshLibrary& library = h.system.meshes();
    const auto image = [](uint8_t value)
    {
      auto texture = std::make_shared<TextureData>();
      texture->width = texture->height = 1;
      texture->rgba = {value, value, value, 255};
      return texture;
    };
    // A game paints its ground in code; a terrain to stand in for it.
    MeshMaterial painted;
    painted.baseTexture = image(200);
    const MaterialHandle ground = library.setMaterial("game:ground", painted);
    MeshMaterial plain;
    const MaterialHandle other = library.setMaterial("game:plain", plain);
    MeshMaterial terrain;
    auto layers = std::make_shared<TerrainMaterial>();
    layers->layers.push_back({.name = "Grass"});
    terrain.terrain = layers;
    const MaterialHandle field = library.setMaterial("terrain", terrain);
    CHECK(library.material("game:ground") == ground);
    const std::size_t live = h.renderer.liveMaterials.size();

    VisualStyle style;
    style.materials = {{"game:ground", "terrain"}, {"game:plain", "missing"}};
    h.system.setVisualStyle("asset:style", style);
    const MaterialHandle drawn = library.material("game:ground");
    CHECK(drawn.valid() && drawn != ground && drawn != field);
    const MeshMaterial* standIn = library.materialData(drawn);
    CHECK(standIn && standIn->terrain &&
          standIn->terrain->tint == painted.baseTexture);
    CHECK(standIn && standIn->terrain->layers.size() == 1u);
    // An override that can't load: itself.
    CHECK(library.material("game:plain") == other);

    // Painted again: the same stand-in, its tint the new paint.
    painted.baseTexture = image(90);
    library.setMaterial("game:ground", painted);
    CHECK(library.material("game:ground") == drawn);
    CHECK(library.materialData(drawn)->terrain->tint == painted.baseTexture);

    // No style: itself again, the stand-in let go.
    h.system.setVisualStyle("");
    CHECK(library.material("game:ground") == ground);
    CHECK(h.renderer.liveMaterials.size() == live);
  }

  TEST("a mesh's sections should be its material slots")
  {
    Harness h;
    MeshData model = meshes::box({1, 1, 1});
    MeshMaterial red;
    red.baseColor = {1, 0, 0, 1};
    model.sections = {{0, 18, MeshMaterial{}, "Wood"}, {18, 18, red, "Roof"}};
    const MeshHandle house = h.system.meshes().add(model);
    const std::vector<MeshSection> slots = h.system.meshes().sections(house);
    CHECK(slots.size() == 2u);

    if (slots.size() == 2u)
    {
      CHECK(slots[0].name == "Wood");
      CHECK(slots[1].material.baseColor.r == 1.0f);
    }

    // No sections: one slot, the default material.
    CHECK(h.system.meshes()
              .sections(h.system.meshes().add(meshes::box({1, 1, 1})))
              .size() == 1u);
    CHECK(h.system.meshes().sections(MeshHandle{999}).empty());
  }

  TEST("materials should be freed with the render system")
  {
    MockRenderer renderer;
    {
      AssetStore store;
      Scene scene{0, SceneBackends{.assetStore = store, .renderer = &renderer}};
      RenderSystem& system = scene.addSystem<RenderSystem>(renderer);
      MeshLibrary::Provider provider;
      provider.loadMaterial = [](std::string_view)
      { return std::make_shared<const MeshMaterial>(); };
      system.meshes().setProvider(provider);
      CHECK(system.meshes().material("wood").valid());
      CHECK(renderer.liveMaterials.size() == 1u);
    }
    CHECK(renderer.liveMaterials.empty());
  }

  return testing::report("renderSystemTests");
}
