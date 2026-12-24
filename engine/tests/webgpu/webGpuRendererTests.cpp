#include "../testHarness.h"
#include "engine/core/animation/animation.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/groundMarks.h"
#include "engine/core/rendering/materialGraphCompiler.h"
#include "engine/core/rendering/meshPrimitives.h"
#include "engine/core/rendering/sky.h"
#include "engine/core/rendering/sunShadow.h"
#include "engine/core/rendering/terrain.h"
#include "engine/core/rendering/terrainDeformation.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/webgpu/webGpuContext.h"
#include "engine/webgpu/webGpuRenderer.h"
#include "engine/webgpu/wgpuHandle.h"
#include "engine/webgpu/wgpuUtil.h"

#include <glm/glm/ext/matrix_clip_space.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/gtc/constants.hpp>
#include <glm/glm/trigonometric.hpp>
#include <webgpu/wgpu.h> // wgpuDevicePoll

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace sfs;
namespace graph = sfs::materialGraph;

namespace
{

constexpr glm::ivec2 SIZE{64, 64};

// Draws frames into an offscreen target, catching every error WebGPU (or the
// renderer) logs.
struct Harness
{
  WebGpuContext& context;
  WebGpuRenderer renderer;
  wgpu::Texture target;
  wgpu::TextureView view;
  MeshHandle mesh;

  explicit Harness(WebGpuContext& context)
      : context(context), renderer(context, 256)
  {
  }

  bool initialize()
  {
    if (!renderer.initialize())
      return false;

    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {
        static_cast<uint32_t>(SIZE.x), static_cast<uint32_t>(SIZE.y), 1};
    desc.format = context.format();
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    target.reset(wgpuDeviceCreateTexture(context.device(), &desc));
    view.reset(wgpuTextureCreateView(target.get(), nullptr));
    mesh = renderer.createMesh(meshes::sphere(1.0f, 12, 8));
    return target && view && mesh.valid();
  }

  // One frame of the sphere with `material`: a solid copy and a faded one
  // (the see-through pipeline), casting shadows.
  void draw(MaterialHandle material)
  {
    const WGPUCommandEncoder encoder =
        wgpuDeviceCreateCommandEncoder(context.device(), nullptr);
    renderer.setTarget(encoder, view.get(), SIZE);

    FrameParams frame;
    frame.cameraPosition = {4.0f, 0.0f, 1.0f};
    frame.view = glm::lookAt(
        frame.cameraPosition, glm::vec3(0.0f), glm::vec3(0.0f, 0.0f, 1.0f));
    frame.projection =
        glm::perspectiveRH_ZO(1.0f, 1.0f, 0.1f, 100.0f); // WebGPU's 0..1 depth
    frame.viewProjection = frame.projection * frame.view;
    frame.shadows.enabled = true;
    frame.lightViewProjection =
        glm::orthoRH_ZO(-5.0f, 5.0f, -5.0f, 5.0f, 0.1f, 50.0f) *
        glm::lookAt(glm::vec3(0.0f, 0.0f, 20.0f),
                    glm::vec3(0.0f),
                    glm::vec3(0.0f, 1.0f, 0.0f));
    frame.time = 1.5f;
    renderer.beginFrame(frame);

    MeshInstance solid;
    MeshInstance faded;
    faded.model = glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 2.0f, 0.0f));
    faded.tint.a = 0.5f;
    const MeshInstance instances[] = {solid, faded};
    const MaterialHandle materials[] = {material};
    MeshBatch batch;
    batch.mesh = mesh;
    batch.materials = materials;
    batch.instances = instances;
    batch.shadowInstances = instances;
    renderer.drawMesh(batch);
    renderer.endFrame();

    const WGPUCommandBuffer commands =
        wgpuCommandEncoderFinish(encoder, nullptr);
    wgpuQueueSubmit(context.queue(), 1, &commands);
    wgpuCommandBufferRelease(commands);
    wgpuCommandEncoderRelease(encoder);
    wgpuDevicePoll(context.device(), true, nullptr);
  }
};

// The plane the parity test draws: 2 x 2 at Z = 0, filling an orthographic
// view from straight above, so pixel (x, y) shows UV ((x + 0.5) / size,
// (y + 0.5) / size).
constexpr glm::vec3 PARITY_CAMERA{0.0f, 0.0f, 5.0f};

// Draw `material` on the plane and read the pixels back (RGBA8, top row
// first).
std::vector<uint8_t>
drawPlane(Harness& harness,
          MeshHandle plane,
          MaterialHandle material,
          float time,
          const std::function<void(FrameParams&)>& changeFrame = {},
          const MeshInstance& instance = {},
          std::span<const MeshBatch> more = {},
          std::span<const GrassBatch> grass = {},
          std::span<const UiQuad> ui = {})
{
  WebGpuContext& context = harness.context;
  const WGPUCommandEncoder encoder =
      wgpuDeviceCreateCommandEncoder(context.device(), nullptr);
  harness.renderer.setTarget(encoder, harness.view.get(), SIZE);

  FrameParams frame;
  frame.cameraPosition = PARITY_CAMERA;
  frame.view =
      glm::lookAt(PARITY_CAMERA, glm::vec3(0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
  frame.projection = glm::orthoRH_ZO(-1.0f, 1.0f, -1.0f, 1.0f, 0.1f, 10.0f);
  frame.viewProjection = frame.projection * frame.view;
  frame.shadows.enabled = false;
  frame.time = time;
  frame.cameraForward = {0.0f, 0.0f, -1.0f};

  if (changeFrame)
    changeFrame(frame);

  harness.renderer.beginFrame(frame);
  const MaterialHandle materials[] = {material};
  MeshBatch batch;
  batch.mesh = plane;
  batch.materials = materials;
  batch.instances = {&instance, 1};
  harness.renderer.drawMesh(batch);

  for (const MeshBatch& other : more)
    harness.renderer.drawMesh(other);

  for (const GrassBatch& field : grass)
    harness.renderer.drawGrass(field);

  if (!ui.empty())
    harness.renderer.drawUi(
        UiDrawList{std::vector<UiQuad>(ui.begin(), ui.end())});

  harness.renderer.endFrame();

  // Rows padded to 256 bytes, as copies need.
  const uint32_t rowBytes = 256;
  wgpu::Buffer readback(
      wgpu::makeBuffer(context.device(),
                       uint64_t(rowBytes) * SIZE.y,
                       WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead));
  WGPUTexelCopyTextureInfo source = {};
  source.texture = harness.target.get();
  source.aspect = WGPUTextureAspect_All;
  WGPUTexelCopyBufferInfo destination = {};
  destination.buffer = readback.get();
  destination.layout.bytesPerRow = rowBytes;
  destination.layout.rowsPerImage = SIZE.y;
  const WGPUExtent3D extent = {uint32_t(SIZE.x), uint32_t(SIZE.y), 1};
  wgpuCommandEncoderCopyTextureToBuffer(
      encoder, &source, &destination, &extent);
  const WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
  wgpuQueueSubmit(context.queue(), 1, &commands);
  wgpuCommandBufferRelease(commands);
  wgpuCommandEncoderRelease(encoder);

  bool mapped = false;
  WGPUBufferMapCallbackInfo callback = {};
  callback.mode = WGPUCallbackMode_AllowProcessEvents;
  callback.callback =
      [](WGPUMapAsyncStatus status, WGPUStringView, void* done, void*)
  { *static_cast<bool*>(done) = status == WGPUMapAsyncStatus_Success; };
  callback.userdata1 = &mapped;
  wgpuBufferMapAsync(readback.get(),
                     WGPUMapMode_Read,
                     0,
                     uint64_t(rowBytes) * SIZE.y,
                     callback);

  for (int i = 0; i < 100 && !mapped; ++i)
    wgpuDevicePoll(context.device(), true, nullptr);

  std::vector<uint8_t> pixels;

  if (!mapped)
    return pixels;

  const auto* data = static_cast<const uint8_t*>(wgpuBufferGetConstMappedRange(
      readback.get(), 0, uint64_t(rowBytes) * SIZE.y));

  for (int y = 0; y < SIZE.y; ++y)
    pixels.insert(
        pixels.end(), data + y * rowBytes, data + y * rowBytes + SIZE.x * 4);

  wgpuBufferUnmap(readback.get());
  return pixels;
}

// Starts a harness's renderer with a debug switch set while it starts, as the
// renderer reads its switches then.
bool initializeWith(Harness& harness, const char* name, const char* value)
{
  const testing::ScopedEnvironment set(name, value);
  return harness.initialize();
}

MeshMaterial graphMaterial(const graph::Graph& g, AlphaMode mode)
{
  const graph::CompiledGraph compiled = graph::compile(g);
  MeshMaterial material;
  material.alphaMode = mode;
  material.shader = compiled.shader;
  material.shaderParameters = compiled.parameters;
  material.shaderTextures.resize(compiled.textures.size());
  return material;
}

} // namespace

int main()
{
  // The renderer's measuring switches are tested too, in any build that
  // compiles debug features in.
  debugFeatures::allow(true);
  std::vector<std::string> errors;
  Logger::addSink(
      [&errors](Logger::Level level, const std::string& message)
      {
        if (level == Logger::Level::Error)
          errors.push_back(message);
      });
  const auto reportErrors = [&errors]
  {
    for (const std::string& error : errors)
      std::fprintf(stderr, "  logged: %s\n", error.c_str());

    const bool none = errors.empty();
    errors.clear();
    return none;
  };

  WebGpuContext context;

  if (!context.initHeadless())
  {
    std::fputs(
        "webGpuRendererTests: no WebGPU adapter here, skipped\n", stderr);
    return 77;
  }

  // A software adapter (Windows' WARP on a machine without a GPU, Mesa's
  // llvmpipe) runs every shader on the CPU: building hundreds of pipelines
  // there takes far longer than the suite may run, so it's skipped like no
  // adapter at all.
  WGPUAdapterInfo adapterInfo = {};
  wgpuAdapterGetInfo(context.adapter(), &adapterInfo);
  const bool software = adapterInfo.adapterType == WGPUAdapterType_CPU;
  wgpuAdapterInfoFreeMembers(adapterInfo);

  if (software)
  {
    std::fputs("webGpuRendererTests: only a software WebGPU adapter here, "
               "skipped\n",
               stderr);
    return 77;
  }

  errors.clear();

  Harness harness(context);

  if (!harness.initialize())
  {
    // Nothing else can draw (logged why).
    reportErrors();
    CHECK(false);
    return testing::report("webGpuRendererTests");
  }

  // The OpenGL run (webGpuRendererTestsOnOpenGL) is only worth its name on
  // the backend it asks for.
  TEST("a context asked for OpenGL (SFS_WGPU_BACKEND=gl) should be on it")
  {
    const char* backend = std::getenv("SFS_WGPU_BACKEND");
    CHECK(context.onOpenGL() || !backend || std::string(backend) != "gl");
  }

  TEST("a shader that doesn't build should be caught by a validation scope, "
       "named by its label, and one that builds should not")
  {
    context.beginValidation();
    const wgpu::ShaderModule broken(wgpu::makeShader(
        context.device(), "fn missingBrace( {", "a broken shader"));
    const std::optional<std::string> error = context.endValidation();
    CHECK(error.has_value());
    CHECK(error && error->find("a broken shader") != std::string::npos);
    // A browser logs the compiler's messages for it too.
    errors.clear();

    context.beginValidation();
    const wgpu::ShaderModule fine(wgpu::makeShader(
        context.device(), "fn nothing() {}", "a working shader"));
    CHECK(!context.endValidation().has_value());
    CHECK(reportErrors());
  }

  TEST("the standard surface should build and draw")
  {
    MeshMaterial standard;
    standard.baseColor = {0.5f, 0.75f, 1.0f, 0.5f};
    auto bumps = std::make_shared<TextureData>();
    bumps->width = bumps->height = 1;
    bumps->rgba = {200, 128, 230, 255};
    bumps->linear = true;
    standard.normalTexture = bumps;

    for (const AlphaMode mode : {AlphaMode::Opaque,
                                 AlphaMode::Mask,
                                 AlphaMode::Blend,
                                 AlphaMode::Additive})
    {
      standard.alphaMode = mode;
      const MaterialHandle handle = harness.renderer.createMaterial(standard);
      CHECK(handle.valid());
      harness.draw(handle);
      harness.renderer.destroyMaterial(handle);
    }

    CHECK(reportErrors());
  }

  TEST("every node's shader should build and draw")
  {
    for (const graph::NodeType& type : graph::nodeTypes())
    {
      if (type.id == graph::kOutputType)
        continue;

      for (uint32_t output = 0; output < type.outputs.size(); ++output)
      {
        graph::Graph g;
        const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
        const graph::NodeId node = g.add(type.id, {});
        // A global parameter's read from the frame.
        g.find(node)->global = "wetness";
        g.connect(node, output, out, graph::kBaseColor);
        const MaterialHandle handle = harness.renderer.createMaterial(
            graphMaterial(g, AlphaMode::Opaque));
        CHECK(handle.valid());
        harness.draw(handle);
        harness.renderer.destroyMaterial(handle);

        if (!reportErrors())
        {
          std::fprintf(stderr,
                       "  ...from the %s node's output %u\n",
                       type.label.c_str(),
                       output);
          CHECK(false);
        }
      }
    }
  }

  TEST("graph materials should build and draw cut-out and see-through, with "
       "textures")
  {
    graph::Graph g = graph::Graph::makeDefault();
    const graph::NodeId texture = g.add("texture", {});
    const graph::NodeId noise = g.add("noise", {});
    g.connect(texture, 5, g.output(), graph::kAlpha);
    g.connect(noise, 0, g.output(), graph::kEmission);

    for (const AlphaMode mode : {AlphaMode::Opaque,
                                 AlphaMode::Mask,
                                 AlphaMode::Blend,
                                 AlphaMode::Additive})
    {
      MeshMaterial material = graphMaterial(g, mode);
      auto image = std::make_shared<TextureData>();
      image->width = image->height = 2;
      image->rgba.assign(16, 200);
      material.shaderTextures = {image};
      const MaterialHandle handle = harness.renderer.createMaterial(material);
      CHECK(handle.valid());
      harness.draw(handle);
      // Changing values keeps the shader, and pipelines.
      material.shaderParameters[0] = glm::vec4(0.25f);
      harness.renderer.updateMaterial(handle, material);
      harness.draw(handle);
      harness.renderer.destroyMaterial(handle);
    }

    CHECK(reportErrors());
  }

  TEST("draws in a row sharing a mesh or a material should each draw with "
       "their own")
  {
    // Two meshes alike but for their buffers, and two glowing materials:
    // drawn mesh A red, A green, B green, B red, one to a quarter of the
    // view, so each draw shares its mesh or its material with the last.
    const auto glowing = [&](glm::vec3 color)
    {
      graph::Graph g;
      const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
      g.find(out)->inputs[graph::kBaseColor] = glm::vec4(0.0f);
      g.find(out)->inputs[graph::kEmission] = glm::vec4(color, 1.0f);
      return harness.renderer.createMaterial(
          graphMaterial(g, AlphaMode::Opaque));
    };
    const MaterialHandle red = glowing({0.8f, 0.0f, 0.0f});
    const MaterialHandle green = glowing({0.0f, 0.8f, 0.0f});
    const MeshHandle a =
        harness.renderer.createMesh(meshes::plane({1.0f, 1.0f}));
    const MeshHandle b =
        harness.renderer.createMesh(meshes::plane({1.0f, 1.0f}));
    const auto at = [](float x, float y)
    {
      MeshInstance instance;
      instance.model = glm::translate(glm::mat4(1.0f), glm::vec3(x, y, 0.0f));
      return instance;
    };
    const MeshInstance topRight = at(0.5f, 0.5f);
    const MeshInstance bottomLeft = at(-0.5f, -0.5f);
    const MeshInstance bottomRight = at(0.5f, -0.5f);
    const MaterialHandle redOnly[] = {red};
    const MaterialHandle greenOnly[] = {green};
    MeshBatch more[3];
    more[0].mesh = a;
    more[0].materials = greenOnly;
    more[0].instances = {&topRight, 1};
    more[1].mesh = b;
    more[1].materials = greenOnly;
    more[1].instances = {&bottomLeft, 1};
    more[2].mesh = b;
    more[2].materials = redOnly;
    more[2].instances = {&bottomRight, 1};
    const std::vector<uint8_t> pixels = drawPlane(
        harness,
        a,
        red,
        0.0f,
        [](FrameParams& frame) { frame.bloom.enabled = false; },
        at(-0.5f, 0.5f),
        more);
    // A pixel's red and green, the target RGBA or BGRA.
    const auto colorAt = [&](int x, int y)
    {
      const std::size_t i = (std::size_t(y) * SIZE.x + x) * 4;
      return glm::ivec2(std::max(pixels[i], pixels[i + 2]), pixels[i + 1]);
    };
    const auto isRed = [](glm::ivec2 c) { return c.x > c.y + 60; };
    const auto isGreen = [](glm::ivec2 c) { return c.y > c.x + 60; };
    CHECK(pixels.size() == std::size_t(SIZE.x) * SIZE.y * 4);

    if (pixels.size() == std::size_t(SIZE.x) * SIZE.y * 4)
    {
      CHECK(isRed(colorAt(16, 16)));
      CHECK(isGreen(colorAt(48, 16)));
      CHECK(isGreen(colorAt(16, 48)));
      CHECK(isRed(colorAt(48, 48)));
    }

    harness.renderer.destroyMesh(a);
    harness.renderer.destroyMesh(b);
    harness.renderer.destroyMaterial(red);
    harness.renderer.destroyMaterial(green);
    CHECK(reportErrors());
  }

  TEST("every node should draw on the GPU what it works out on the CPU")
  {
    // Each output as pure emission: base colour black, matte, not metal, so
    // the lit pass draws exactly the emission (clamped to 0..1).
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    // A smooth 4x4 gradient for the nodes that read an image.
    auto image = std::make_shared<TextureData>();
    image->width = image->height = 4;

    for (int y = 0; y < 4; ++y)
      for (int x = 0; x < 4; ++x)
        image->rgba.insert(
            image->rgba.end(),
            {uint8_t(x * 80), uint8_t(y * 80), uint8_t(200 - x * 40), 255});

    constexpr float TIME = 1.25f;

    for (const graph::NodeType& type : graph::nodeTypes())
    {
      if (type.id == graph::kOutputType)
        continue;

      for (uint32_t output = 0; output < type.outputs.size(); ++output)
      {
        graph::Graph g;
        const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
        g.find(out)->inputs[graph::kBaseColor] = glm::vec4(0.0f);
        const graph::NodeId node = g.add(type.id, {});
        g.find(node)->texture = "asset:image";
        g.connect(node, output, out, graph::kEmission);
        const graph::CompiledGraph compiled = graph::compile(g);
        MeshMaterial material = graphMaterial(g, AlphaMode::Opaque);
        std::vector<std::shared_ptr<const TextureData>> textures(
            compiled.textures.size(), image);
        material.shaderTextures = textures;

        const MaterialHandle handle = harness.renderer.createMaterial(material);
        const std::vector<uint8_t> pixels =
            drawPlane(harness, plane, handle, TIME);
        harness.renderer.destroyMaterial(handle);
        CHECK(pixels.size() == std::size_t(SIZE.x) * SIZE.y * 4);

        if (pixels.empty())
          continue;

        // The same points on the CPU. Cell edges (Voronoi, Checkerboard,
        // Floor) can land either side by a rounding: a few pixels may differ.
        int compared = 0, differing = 0;
        float worst = 0.0f;

        for (int y = 0; y < SIZE.y; ++y)
          for (int x = 0; x < SIZE.x; ++x)
          {
            graph::SurfacePoint point;
            point.uv = {(x + 0.5f) / SIZE.x, (y + 0.5f) / SIZE.y};
            point.position = {
                point.uv.x * 2.0f - 1.0f, 1.0f - point.uv.y * 2.0f, 0.0f};
            point.normal = {0.0f, 0.0f, 1.0f};
            point.tangent = {1.0f, 0.0f, 0.0f}; // +u along +x, up the image +y
            point.bitangent = {0.0f, 1.0f, 0.0f};
            point.toView = glm::normalize(PARITY_CAMERA - point.position);
            point.time = TIME;
            const glm::vec3 expected =
                compiled.shader->evaluate(point, compiled.parameters, textures)
                    .emission;

            if (!std::isfinite(expected.x) || !std::isfinite(expected.y) ||
                !std::isfinite(expected.z))
              continue; // NaN (a square root of a negative...): either way

            const uint8_t* pixel = &pixels[(std::size_t(y) * SIZE.x + x) * 4];
            float difference = 0.0f;

            for (int c = 0; c < 3; ++c)
              difference =
                  std::max(difference,
                           std::abs(pixel[c] / 255.0f -
                                    std::clamp(expected[c], 0.0f, 1.0f)));

            ++compared;
            worst = std::max(worst, difference);

            if (difference > 0.03f)
              ++differing;
          }

        if (differing * 50 > compared) // more than 2%
        {
          std::fprintf(stderr,
                       "  %s output %u: %d of %d pixels differ (worst %.3f)\n",
                       type.label.c_str(),
                       output,
                       differing,
                       compared,
                       worst);
          CHECK(false);
        }
      }
    }

    CHECK(reportErrors());
  }

  TEST("without UVs, the GPU's tangent frame should be the CPU's (a triplanar "
       "normal map's)")
  {
    // The plane with its texture coordinates gone: the frame comes from the
    // world's axes.
    MeshData bare = meshes::plane({2.0f, 2.0f});

    for (MeshVertex& vertex : bare.vertices)
      vertex.uv = glm::vec2(0.0f);

    const MeshHandle plane = harness.renderer.createMesh(bare);
    auto image = std::make_shared<TextureData>();
    image->width = image->height = 2;
    image->rgba = {230,
                   100,
                   128,
                   255,
                   60,
                   200,
                   220,
                   255,
                   128,
                   128,
                   255,
                   255,
                   180,
                   60,
                   200,
                   255};
    image->linear = true;

    graph::Graph g;
    const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
    g.find(out)->inputs[graph::kBaseColor] = glm::vec4(0.0f);
    const graph::NodeId bumps = g.add("triplanarNormalMap", {});
    g.connect(
        bumps, 0, out, graph::kEmission); // the tangent-space normal, as colour
    const graph::CompiledGraph compiled = graph::compile(g);
    MeshMaterial material = graphMaterial(g, AlphaMode::Opaque);
    const std::vector<std::shared_ptr<const TextureData>> textures = {image};
    material.shaderTextures = textures;
    const MaterialHandle handle = harness.renderer.createMaterial(material);
    const std::vector<uint8_t> pixels = drawPlane(harness, plane, handle, 0.0f);
    harness.renderer.destroyMaterial(handle);
    CHECK(!pixels.empty());

    int differing = 0;

    for (int y = 0; y < SIZE.y && !pixels.empty(); ++y)
      for (int x = 0; x < SIZE.x; ++x)
      {
        graph::SurfacePoint point;
        point.position = {(x + 0.5f) / SIZE.x * 2.0f - 1.0f,
                          1.0f - (y + 0.5f) / SIZE.y * 2.0f,
                          0.0f};
        point.normal = {0.0f, 0.0f, 1.0f};
        graph::tangentFrame(point.normal,
                            glm::vec3(0.0f),
                            glm::vec3(0.0f),
                            point.tangent,
                            point.bitangent);
        point.toView = glm::normalize(PARITY_CAMERA - point.position);
        const glm::vec3 expected =
            compiled.shader->evaluate(point, compiled.parameters, textures)
                .emission;
        const uint8_t* pixel = &pixels[(std::size_t(y) * SIZE.x + x) * 4];

        for (int c = 0; c < 3; ++c)
          if (std::abs(pixel[c] / 255.0f -
                       std::clamp(expected[c], 0.0f, 1.0f)) > 0.03f)
          {
            ++differing;
            break;
          }
      }

    CHECK(differing * 50 <= SIZE.x * SIZE.y);
    CHECK(reportErrors());
  }

  const auto pixelAt = [](const std::vector<uint8_t>& pixels, int x, int y)
  {
    if (pixels.empty())
      return glm::ivec3(-1);

    const std::size_t i = (std::size_t(y) * SIZE.x + x) * 4;
    return glm::ivec3(pixels[i], pixels[i + 1], pixels[i + 2]);
  };

  TEST("bloom should spread a little light around what's bright, and leave an "
       "even picture alone")
  {
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    // A small patch glowing at 4 x white, on a black sky.
    graph::Graph g;
    const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
    g.find(out)->inputs[graph::kBaseColor] = glm::vec4(0.0f);
    const graph::NodeId bright = g.add("number", {});
    g.find(bright)->value.x = 4.0f;
    g.connect(bright, 0, out, graph::kEmission);
    const MaterialHandle glowing =
        harness.renderer.createMaterial(graphMaterial(g, AlphaMode::Opaque));
    MeshInstance patch;
    patch.model = glm::scale(glm::mat4(1.0f), glm::vec3(0.15f));
    const auto drawGlow = [&](bool bloom)
    {
      return drawPlane(
          harness,
          plane,
          glowing,
          0.0f,
          [bloom](FrameParams& frame)
          {
            frame.lighting.skyColor = glm::vec3(0.0f);
            frame.bloom.enabled = bloom;
            frame.bloom.intensity = 0.3f; // a strong glow
          },
          patch);
    };
    const std::vector<uint8_t> withBloom = drawGlow(true),
                               without = drawGlow(false);
    CHECK(!withBloom.empty() && !without.empty());

    if (!withBloom.empty() && !without.empty())
    {
      // Just outside the patch (it spans the middle 15%): black without
      // bloom, glowing with it; the patch itself full white either way.
      const auto red = [](const std::vector<uint8_t>& pixels, int x, int y)
      { return int(pixels[(std::size_t(y) * SIZE.x + x) * 4]); };
      const int middle = SIZE.x / 2, outside = middle + SIZE.x * 15 / 100;
      CHECK(red(without, outside, middle) == 0);
      CHECK(red(withBloom, outside, middle) > 10);
      CHECK(red(withBloom, middle, middle) == 255);
      CHECK(red(without, middle, middle) == 255);
    }

    harness.renderer.destroyMaterial(glowing);

    // An evenly lit surface: as bright with bloom or not.
    MeshMaterial painted;
    painted.baseColor = {0.9f, 0.6f, 0.3f, 1.0f};
    painted.roughness = 0.4f;
    const MaterialHandle plain = harness.renderer.createMaterial(painted);
    const auto drawPlain = [&](bool bloom)
    {
      return drawPlane(harness,
                       plane,
                       plain,
                       0.0f,
                       [bloom](FrameParams& frame)
                       { frame.bloom.enabled = bloom; });
    };
    const glm::ivec3 spread = pixelAt(drawPlain(true), SIZE.x / 2, SIZE.y / 2);
    const glm::ivec3 still = pixelAt(drawPlain(false), SIZE.x / 2, SIZE.y / 2);
    CHECK(still.r > 50);
    CHECK(std::abs(spread.r - still.r) <= 6 &&
          std::abs(spread.g - still.g) <= 6 &&
          std::abs(spread.b - still.b) <= 6);
    harness.renderer.destroyMaterial(plain);
    CHECK(reportErrors());
  }

  // --- tone mapping and grading (the composite) -----------------------------

  // A plane glowing `light` x white all over (nothing lit: black base colour),
  // drawn without bloom through `grading`; the middle pixel's channels, and
  // a corner's red.
  struct Graded
  {
    int r = -1, g = -1, b = -1, corner = -1;
  };
  const MeshHandle gradePlane =
      harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
  const auto drawGraded =
      [&](float light,
          const ColorGrading& grading,
          const LightBalance& balance = {},
          const std::function<void(graph::Graph&, graph::NodeId)>& surface = {})
  {
    graph::Graph g;
    const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
    g.find(out)->inputs[graph::kBaseColor] = glm::vec4(0.0f);
    g.find(out)->inputs[graph::kEmission] = glm::vec4(glm::vec3(light), 1.0f);

    if (surface)
      surface(g, out);

    const MaterialHandle material =
        harness.renderer.createMaterial(graphMaterial(g, AlphaMode::Opaque));
    const std::vector<uint8_t> pixels = drawPlane(harness,
                                                  gradePlane,
                                                  material,
                                                  0.0f,
                                                  [&](FrameParams& frame)
                                                  {
                                                    frame.bloom.enabled = false;
                                                    frame.grading = grading;
                                                    frame.lightBalance =
                                                        balance;
                                                  });
    harness.renderer.destroyMaterial(material);
    Graded result;

    if (pixels.empty())
      return result;

    const std::size_t middle =
        (std::size_t(SIZE.y / 2) * SIZE.x + SIZE.x / 2) * 4;
    result.r = pixels[middle];
    result.g = pixels[middle + 1];
    result.b = pixels[middle + 2];
    result.corner = pixels[0];
    return result;
  };
  const auto grey = [](const Graded& p)
  { return p.r >= 0 && std::abs(p.r - p.g) <= 1 && std::abs(p.r - p.b) <= 1; };

  TEST("with no tone mapping the picture should be as it always was: clamped "
       "at white")
  {
    ColorGrading none;
    const Graded dim = drawGraded(0.18f, none);
    const Graded white = drawGraded(1.0f, none);
    const Graded bright = drawGraded(8.0f, none);
    CHECK(grey(dim) && grey(white) && grey(bright));
    CHECK(white.r == 255 && bright.r == 255);
    // 0.18 x 255 (the test's target is plain, not sRGB).
    CHECK(dim.r >= 40 && dim.r <= 52);
    // Graded but still not tone mapped: exposure brightens, still clamped.
    ColorGrading brighter;
    brighter.exposure = 1.0f;
    CHECK(drawGraded(0.18f, brighter).r > dim.r + 20);
    CHECK(drawGraded(8.0f, brighter).r == 255);
    CHECK(reportErrors());
  }

  TEST("auto exposure should bring a bright or a dim view toward mid-grey, a "
       "dim one only as far as it adapts, within its limits")
  {
    ColorGrading grading;
    grading.toneMapper = ToneMapper::Neutral;
    const auto shown = [&](float light, bool on, float adaptation = 1.0f)
    {
      grading.autoExposure = on;
      grading.exposureAdaptation = adaptation;
      grading.exposureDarken = 4.0f;
      grading.exposureBrighten = 3.0f;
      grading.exposureSpeed = 1.0e6f; // at once
      return drawGraded(light, grading).r;
    };
    const int grey18 = shown(0.18f, false);
    CHECK(std::abs(shown(0.18f, true) - grey18) < 8);
    CHECK(std::abs(shown(1.44f, true) - grey18) < 8);
    CHECK(std::abs(shown(0.045f, true) - grey18) < 8);
    CHECK(shown(0.045f, true, 0.5f) < grey18 - 8);
    CHECK(shown(0.045f, true, 0.0f) < shown(0.045f, true, 0.5f));
    // Past its limit, still dark.
    CHECK(shown(0.002f, true) < grey18 / 2);

    // Each frame meters its own picture: nothing of the ones before is left in
    // its counts, however many there were.
    int strayed = 0;

    for (int frame = 0; frame < 20; ++frame)
      if (std::abs(shown(frame % 2 == 0 ? 1.44f : 0.045f, true) - grey18) >= 8)
        ++strayed;

    CHECK(strayed == 0);
    CHECK(reportErrors());
  }

  // Each tone mapper: grey stays grey, brighter light stays brighter (never
  // clipping as None does at 1), and mid-grey lands near where it was.
  const auto checkToneMapper =
      [&](ToneMapper mapper, int greyLow, int greyHigh, int whiteBelow)
  {
    ColorGrading grading;
    grading.toneMapper = mapper;
    const Graded dim = drawGraded(0.18f, grading);
    const Graded white = drawGraded(1.0f, grading);
    const Graded bright = drawGraded(8.0f, grading);
    const Graded blazing = drawGraded(64.0f, grading);
    CHECK(grey(dim) && grey(white) && grey(bright));
    CHECK(dim.r >= greyLow && dim.r <= greyHigh);
    CHECK(dim.r < white.r && white.r < bright.r && bright.r <= blazing.r);
    CHECK(white.r < whiteBelow); // rolled off, not clipped at white
    CHECK(bright.r > 200);

    if (dim.r < greyLow || dim.r > greyHigh || white.r >= whiteBelow)
      std::printf("    (tone mapper %d: 0.18 -> %d, 1 -> %d, 8 -> %d)\n",
                  static_cast<int>(mapper),
                  dim.r,
                  white.r,
                  bright.r);

    CHECK(reportErrors());
  };

  TEST("ACES should roll highlights off with filmic contrast")
  {
    checkToneMapper(ToneMapper::Aces, 48, 62, 230);
  }

  TEST("AgX should roll highlights off, keeping mid-grey")
  {
    checkToneMapper(ToneMapper::AgX, 48, 64, 200);
  }

  TEST("PBR Neutral should keep colours and only compress the brightest")
  {
    checkToneMapper(ToneMapper::Neutral, 30, 42, 240);
    // A saturated colour below the knee stays (nearly) as it was: its hue
    // kept, only the small offset taken off.
    ColorGrading neutral;
    neutral.toneMapper = ToneMapper::Neutral;
    const auto red = [](graph::Graph& g, graph::NodeId out)
    { g.find(out)->inputs[graph::kEmission] = glm::vec4(0.5f, 0.1f, 0.1f, 1); };
    const Graded mapped = drawGraded(0.0f, neutral, {}, red);
    const Graded plain = drawGraded(0.0f, ColorGrading{}, {}, red);
    CHECK(mapped.r > 0 && std::abs(mapped.r - plain.r) < 20);
    CHECK(mapped.r > mapped.g + 60);
    CHECK(reportErrors());
  }

  TEST("white balance, saturation and the vignette should grade the picture")
  {
    ColorGrading warm;
    warm.temperature = 0.6f;
    const Graded warmed = drawGraded(0.3f, warm);
    CHECK(warmed.r > warmed.b + 15);
    ColorGrading cool;
    cool.temperature = -0.6f;
    const Graded cooled = drawGraded(0.3f, cool);
    CHECK(cooled.b > cooled.r + 15);

    ColorGrading desaturated;
    desaturated.saturation = 0.0f;
    const auto red = [](graph::Graph& g, graph::NodeId out)
    { g.find(out)->inputs[graph::kEmission] = glm::vec4(0.6f, 0.1f, 0.1f, 1); };
    const Graded greyed = drawGraded(0.0f, desaturated, {}, red);
    CHECK(std::abs(greyed.r - greyed.g) <= 1 &&
          std::abs(greyed.r - greyed.b) <= 1);

    ColorGrading vignette;
    vignette.vignette = 1.0f;
    const Graded framed = drawGraded(0.5f, vignette);
    CHECK(framed.corner < framed.r - 60);
    CHECK(reportErrors());
  }

  TEST("a visual style's light balance should scale the sun's and ambient's "
       "shares of a lit surface")
  {
    // A white matte plane in sunlight, from straight above; no emission.
    const auto lit = [&](const LightBalance& balance)
    {
      return drawGraded(0.0f,
                        ColorGrading{},
                        balance,
                        [](graph::Graph& g, graph::NodeId out)
                        {
                          g.find(out)->inputs[graph::kBaseColor] =
                              glm::vec4(0.6f, 0.6f, 0.6f, 1.0f);
                          g.find(out)->inputs[graph::kEmission] =
                              glm::vec4(0.0f);
                        });
    };
    const Graded plain = lit({});
    const Graded noSun = lit({.sun = glm::vec3(0.0f)});
    const Graded blueAmbient = lit({.ambient = glm::vec3(0.2f, 0.2f, 1.0f)});
    CHECK(plain.r > 0);
    CHECK(noSun.r < plain.r - 10);
    CHECK(blueAmbient.b > blueAmbient.r + 10);
    // Neutral balance is exactly the unbalanced picture.
    CHECK(lit(LightBalance{}).r == plain.r);
    CHECK(reportErrors());
  }
  harness.renderer.destroyMesh(gradePlane);

  TEST("point lights' shadows should fall away from them, whichever way they "
       "point")
  {
    // A floor (or, looking up, a ceiling) lit at night by one light, with a
    // small box between the light and one spot of it. That spot should be in
    // shadow and the spot opposite it, as far from the light, not: so each
    // cube face the light's shadow map has must look the right way round.
    const MeshHandle floorMesh =
        harness.renderer.createMesh(meshes::plane({6.0f, 6.0f}));
    const MeshData boxData = meshes::box({0.4f, 0.4f, 0.4f});
    const glm::vec3 boxCenter = boxData.bounds().center();
    const MeshHandle box = harness.renderer.createMesh(boxData);
    MeshMaterial grey;
    grey.baseColor = {0.7f, 0.7f, 0.7f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(grey);

    struct Case
    {
      const char* name;
      glm::vec3 light;
      glm::vec3 spot; // where the box's shadow falls; its opposite is lit
      bool ceiling;   // the plane faces down, seen from below
    };
    const Case cases[] = {
        {"down, along x (-Z face)",
         {0.0f, 0.0f, 2.0f},
         {1.6f, 0.0f, 0.0f},
         false},
        {"down, along y (-Z face)",
         {0.0f, 0.0f, 2.0f},
         {0.0f, 1.6f, 0.0f},
         false},
        {"+X face", {0.0f, 0.0f, 0.5f}, {2.0f, 0.0f, 0.0f}, false},
        {"-X face", {0.0f, 0.0f, 0.5f}, {-2.0f, 0.0f, 0.0f}, false},
        {"+Y face", {0.0f, 0.0f, 0.5f}, {0.0f, 2.0f, 0.0f}, false},
        {"-Y face", {0.0f, 0.0f, 0.5f}, {0.0f, -2.0f, 0.0f}, false},
        {"up, along x (+Z face)",
         {0.0f, 0.0f, -2.0f},
         {1.6f, 0.0f, 0.0f},
         true},
        {"up, along y (+Z face)",
         {0.0f, 0.0f, -2.0f},
         {0.0f, 1.6f, 0.0f},
         true},
    };

    for (const Case& test : cases)
      for (const bool shadows : {true, false})
      {
        // A backend without them (wgpu's OpenGL fallback) lights unshadowed.
        if (shadows && !harness.renderer.capabilities().pointLightShadows)
          continue;

        PointLight light;
        light.position = test.light;
        light.radius = 6.0f;
        light.intensity = 2.0f;
        light.color = glm::vec3(1.0f);
        light.castsShadow = shadows;
        // The box halfway along the light's ray to the spot.
        MeshInstance caster;
        caster.model = glm::translate(
            glm::mat4(1.0f), (test.light + test.spot) * 0.5f - boxCenter);
        MeshBatch casters;
        casters.mesh = box;
        casters.lightShadowInstances = {&caster, 1};

        MeshInstance surface;

        if (test.ceiling)
          surface.model = glm::rotate(
              glm::mat4(1.0f), glm::pi<float>(), glm::vec3(1.0f, 0.0f, 0.0f));

        glm::mat4 viewProjection(1.0f);
        const std::vector<uint8_t> pixels =
            drawPlane(harness,
                      floorMesh,
                      material,
                      0.0f,
                      [&](FrameParams& frame)
                      {
                        const float side = test.ceiling ? -1.0f : 1.0f;
                        frame.cameraPosition = {0.0f, 0.0f, 5.0f * side};
                        frame.cameraForward = {0.0f, 0.0f, -side};
                        frame.view = glm::lookAt(frame.cameraPosition,
                                                 glm::vec3(0.0f),
                                                 glm::vec3(0.0f, 1.0f, 0.0f));
                        frame.projection = glm::orthoRH_ZO(
                            -3.0f, 3.0f, -3.0f, 3.0f, 0.1f, 10.0f);
                        frame.viewProjection = frame.projection * frame.view;
                        viewProjection = frame.viewProjection;
                        frame.lighting.ambient = 0.05f;
                        frame.lighting.sun.diffuseStrength = 0.0f;
                        frame.lighting.sun.direction = {0.0f, 0.0f, -1.0f};
                        frame.pointLights = {&light, 1};
                        frame.bloom.enabled = false;
                      },
                      surface,
                      {&casters, 1});
        CHECK(!pixels.empty());

        if (pixels.empty())
          continue;

        const auto brightness = [&](const glm::vec3& world)
        {
          const glm::vec4 clip = viewProjection * glm::vec4(world, 1.0f);
          const int x = std::clamp(
              int((clip.x / clip.w * 0.5f + 0.5f) * SIZE.x), 0, SIZE.x - 1);
          const int y = std::clamp(
              int((0.5f - clip.y / clip.w * 0.5f) * SIZE.y), 0, SIZE.y - 1);
          const uint8_t* p = &pixels[(std::size_t(y) * SIZE.x + x) * 4];
          return int(p[0]) + p[1] + p[2];
        };
        const glm::vec3 opposite(-test.spot.x, -test.spot.y, test.spot.z);
        const int shaded = brightness(test.spot), lit = brightness(opposite);
        const bool right =
            shadows ? lit - shaded > 60 : std::abs(lit - shaded) < 12;
        CHECK(right);

        if (!right)
          std::fprintf(stderr,
                       "  %s, shadows %s: spot %d, opposite %d\n",
                       test.name,
                       shadows ? "on" : "off",
                       shaded,
                       lit);
      }

    // Something nearer the light than its shadowNear (a glowing object's own
    // surface, for its light) doesn't block it.
    {
      PointLight light;
      light.position = {0.0f, 0.0f, 2.0f};
      light.radius = 6.0f;
      light.intensity = 2.0f;
      light.castsShadow = true;
      light.shadowNear = 0.6f;
      MeshInstance caster;
      caster.model = glm::translate(
          glm::mat4(1.0f),
          light.position + glm::vec3(0.2f, 0.0f, -0.4f) - boxCenter);
      MeshBatch casters;
      casters.mesh = box;
      casters.lightShadowInstances = {&caster, 1};
      const std::vector<uint8_t> pixels =
          drawPlane(harness,
                    floorMesh,
                    material,
                    0.0f,
                    [&](FrameParams& frame)
                    {
                      frame.projection = glm::orthoRH_ZO(
                          -3.0f, 3.0f, -3.0f, 3.0f, 0.1f, 10.0f);
                      frame.viewProjection = frame.projection * frame.view;
                      frame.lighting.ambient = 0.05f;
                      frame.lighting.sun.diffuseStrength = 0.0f;
                      frame.pointLights = {&light, 1};
                      frame.bloom.enabled = false;
                    },
                    {},
                    {&casters, 1});
      // Straight below the light, past the box: lit as brightly as beside it.
      CHECK(!pixels.empty());

      if (!pixels.empty())
      {
        const auto red = [&](int x, int y)
        { return int(pixels[(std::size_t(y) * SIZE.x + x) * 4]); };
        const int below = red(SIZE.x / 2 + 3, SIZE.y / 2),
                  beside = red(SIZE.x / 2 - 3, SIZE.y / 2);
        CHECK(std::abs(below - beside) < 6);
      }
    }
    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("metal should reflect point lights, where it has no diffuse colour to "
       "light")
  {
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial metal;
    metal.baseColor = {0.9f, 0.8f, 0.5f, 1.0f};
    metal.metallic = 1.0f;
    metal.roughness = 0.5f;
    const MaterialHandle material = harness.renderer.createMaterial(metal);
    PointLight light;
    light.position = {0.0f, 0.0f, 1.0f};
    light.radius = 4.0f;
    light.intensity = 2.0f;
    light.color = glm::vec3(1.0f);
    const auto draw = [&](bool lit)
    {
      return drawPlane(harness,
                       plane,
                       material,
                       0.0f,
                       [&](FrameParams& frame)
                       {
                         frame.lighting.ambient = 0.05f;
                         frame.lighting.sun.diffuseStrength = 0.0f;

                         if (lit)
                           frame.pointLights = {&light, 1};

                         frame.bloom.enabled = false;
                       });
    };
    const std::vector<uint8_t> dark = draw(false), shining = draw(true);
    CHECK(!dark.empty() && !shining.empty());

    if (!dark.empty() && !shining.empty())
    {
      // Under the light, where its highlight is: much brighter.
      const std::size_t middle =
          (std::size_t(SIZE.y / 2) * SIZE.x + SIZE.x / 2) * 4;
      CHECK(int(shining[middle]) > int(dark[middle]) + 80);
      // And in a dimmer light (the bright one's highlight is past white), the
      // metal's own colour: gold.
      light.intensity = 0.15f;
      const std::vector<uint8_t> dim = draw(true);
      CHECK(!dim.empty() && dim[middle] > dim[middle + 2] + 30);
    }

    // Mirror-smooth, a big light (a glowing panel's) shows a big highlight,
    // where a point shows a speck.
    metal.roughness = 0.05f;
    harness.renderer.updateMaterial(material, metal);
    light.intensity = 1.0f;
    const auto highlightPixels = [&](float sourceRadius)
    {
      light.sourceRadius = sourceRadius;
      const std::vector<uint8_t> pixels = draw(true);
      int bright = 0;

      for (std::size_t i = 0; i < pixels.size(); i += 4)
        bright += pixels[i] > 128;

      return bright;
    };
    const int speck = highlightPixels(0.0f), panel = highlightPixels(0.4f);
    CHECK(panel > speck * 4 && panel > 40);
    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("grass should stand up, sway in the wind, lie flat where trampled, and "
       "stop at its distance, one by one, in tufts and in patches")
  for (const auto& [perTuft, patches] :
       {std::pair(1, 0.0f), std::pair(8, 0.0f), std::pair(1, 0.3f)})
  {
    // A 2 x 2 lawn seen from the side, low down, against a black sky.
    const MeshData lawn = meshes::plane({2.0f, 2.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassGround ground =
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f));
    const GrassHandle grass = harness.renderer.createGrass(ground);
    CHECK(grass.valid());
    const MeshHandle plane = harness.renderer.createMesh(lawn);
    MeshMaterial green;
    green.baseColor = {0.3f, 0.7f, 0.2f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(green);

    glm::mat4 viewProjection(1.0f);
    float heightShading = 0.5f;
    // `box`: the view's left, right, bottom and top.
    const auto draw = [&](float wind,
                          float drawDistance,
                          MaterialHandle look,
                          glm::vec4 box = glm::vec4(-1.2f, 1.2f, -0.15f, 0.55f))
    {
      const GrassBatch batch{grass,
                             look,
                             plane,
                             glm::mat4(1.0f),
                             {.density = 300.0f,
                              .height = 0.3f,
                              .heightPatches = patches,
                              .heightShading = heightShading,
                              .bladesPerTuft = perTuft},
                             0.0f,
                             drawDistance};
      return drawPlane(harness,
                       plane,
                       material,
                       2.0f,
                       [&](FrameParams& frame)
                       {
                         frame.cameraPosition = {0.0f, -5.0f, 0.2f};
                         frame.cameraForward = {0.0f, 1.0f, 0.0f};
                         frame.view = glm::lookAt(frame.cameraPosition,
                                                  glm::vec3(0.0f, 0.0f, 0.2f),
                                                  glm::vec3(0.0f, 0.0f, 1.0f));
                         frame.projection = glm::orthoRH_ZO(
                             box.x, box.y, box.z, box.w, 0.1f, 10.0f);
                         frame.viewProjection = frame.projection * frame.view;
                         viewProjection = frame.viewProjection;
                         frame.lighting.skyColor = glm::vec3(0.0f);
                         frame.wind = {.direction = 0.0f, .gustiness = 0.0f};
                         frame.sway = wind;
                         frame.bloom.enabled = false;
                       },
                       {},
                       {},
                       {&batch, 1});
    };
    // Grass pixels standing above a height (by default, a blade's flattened
    // height), in the last view drawn.
    const auto standing =
        [&](const std::vector<uint8_t>& pixels, float above = 0.1f)
    {
      const glm::vec4 clip =
          viewProjection * glm::vec4(0.0f, 0.0f, above, 1.0f);
      const int rowAt = int((0.5f - clip.y / clip.w * 0.5f) * SIZE.y);
      int count = 0;

      for (int y = 0; y < rowAt; ++y)
        for (int x = 0; x < SIZE.x; ++x)
          count += pixels[(std::size_t(y) * SIZE.x + x) * 4 + 1] > 20;

      return count;
    };

    const std::vector<uint8_t> still = draw(0.0f, 40.0f, material);
    CHECK(!still.empty());

    if (still.empty())
      return testing::report("webGpuRendererTests");

    const int upright = standing(still);
    CHECK(upright > 200);

    // Blades are shaded by how far up the grass round them they are: the tips
    // standing over its average height are lighter for it.
    if (perTuft == 1)
    {
      const auto lightOver = [&](float shading)
      {
        heightShading = shading;
        const std::vector<uint8_t> pixels = draw(0.0f, 40.0f, material);
        const glm::vec4 clip =
            viewProjection * glm::vec4(0.0f, 0.0f, 0.3f, 1.0f);
        const int rowAt = int((0.5f - clip.y / clip.w * 0.5f) * SIZE.y);
        int64_t sum = 0;

        for (std::size_t i = 1; i < std::size_t(rowAt) * SIZE.x * 4; i += 4)
          sum += pixels[i];

        return sum;
      };
      CHECK(lightOver(1.0f) > lightOver(0.0f));
      heightShading = 0.5f;
    }

    // In a gale: blades lean over, a different picture.
    const std::vector<uint8_t> windy = draw(1.0f, 40.0f, material);
    int differing = 0;

    for (std::size_t i = 0; i < still.size(); i += 4)
      differing += std::abs(int(still[i + 1]) - int(windy[i + 1])) > 10;

    CHECK(differing > 100);

    // Trampled flat all over: hardly anything stands.
    const glm::ivec2 size(8, 8);
    std::vector<uint8_t> flat(std::size_t(size.x) * size.y * 4);

    for (std::size_t i = 0; i < flat.size(); i += 4)
    {
      flat[i] = 255; // pressed toward +x
      flat[i + 1] = 128;
      flat[i + 2] = 255; // all the way down
      flat[i + 3] = 255;
    }

    harness.renderer.updateGrassTrample(
        grass, GrassTrampleImage{{-1.5f, -1.5f}, {1.5f, 1.5f}, size, flat});
    const int trampled = standing(draw(0.0f, 40.0f, material));
    CHECK(trampled < upright / 5);

    // Beyond its draw distance (5 away, drawn to 2): none at all.
    CHECK(standing(draw(0.0f, 2.0f, material)) == 0);
    harness.renderer.updateGrassTrample(
        grass,
        GrassTrampleImage{{-1.5f, -1.5f},
                          {1.5f, 1.5f},
                          {1, 1},
                          std::vector<uint8_t>{128, 128, 0, 255}});
    CHECK(standing(draw(0.0f, 40.0f, material)) > upright * 4 / 5);

    // Its maps: mown short on the left half, bare on the right.
    GrassMaps maps(ground.grid());
    maps.stamp(GrassMaps::Length,
               {-1.0f, 0.0f},
               1.0f,
               0.2f,
               GrassMaps::Blend::Toward,
               1.0f,
               0.0f);
    std::vector<uint8_t> shape, data;
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});
    const int mown = standing(draw(0.0f, 40.0f, material));
    CHECK(mown < upright * 3 / 4 && mown > upright / 4);
    maps.fill(GrassMaps::Coverage, 0.0f);
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});
    CHECK(standing(draw(0.0f, 40.0f, material)) == 0);
    // Mown short all over: it hardly moves in the gale that bent it long.
    maps.fill(GrassMaps::Coverage, 1.0f);
    maps.fill(GrassMaps::Length, 0.35f);
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});
    // Seen close up (heights -0.02 to 0.18: the camera's 0.2 up), the wind
    // bends long grass well below its height, but short grass hardly at all.
    const glm::vec4 close(-0.3f, 0.3f, -0.22f, -0.02f);
    const int shortStill = standing(draw(0.0f, 40.0f, material, close), 0.08f);
    const int shortWindy = standing(draw(1.0f, 40.0f, material, close), 0.08f);
    CHECK(shortStill > 20);
    CHECK(shortWindy > shortStill * 4 / 5);

    // Unpainted again: all back.
    harness.renderer.updateGrassMaps(grass, GrassMapsImage{});
    CHECK(standing(draw(0.0f, 40.0f, material)) > upright * 4 / 5);

    // A node-graph material colours grass too (its pipeline builds).
    graph::Graph g;
    const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
    const graph::NodeId uv = g.add("uv", {});
    const graph::NodeId split = g.add("split", {});
    g.connect(uv, 0, split, 0);
    g.connect(split, 1, out, graph::kBaseColor); // darker up the blade
    const MaterialHandle graphLook =
        harness.renderer.createMaterial(graphMaterial(g, AlphaMode::Opaque));
    CHECK(!draw(0.0f, 40.0f, graphLook).empty());

    harness.renderer.destroyGrass(grass);
    harness.renderer.destroyMaterial(graphLook);
    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("tufts of grass should keep off ground their maps keep bare, to the "
       "blade")
  {
    // A 4 x 4 lawn from above, bare but for its left half, its blades wide
    // (so their tufts are over a unit across), against a black sky.
    const MeshData lawn = meshes::plane({4.0f, 4.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassHandle grass = harness.renderer.createGrass(
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f)));
    const MeshHandle plane = harness.renderer.createMesh(lawn);
    MeshMaterial black;
    black.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    MeshMaterial green;
    green.baseColor = {0.3f, 0.7f, 0.2f, 1.0f};
    const MaterialHandle blackLook = harness.renderer.createMaterial(black);
    const MaterialHandle greenLook = harness.renderer.createMaterial(green);
    GrassMaps maps(
        GrassGrid::over(glm::vec2(-2.0f), glm::vec2(2.0f), 0.05f, 1024));

    for (int y = 0; y < maps.grid().size.y; ++y)
      for (int x = maps.grid().size.x / 2; x < maps.grid().size.x; ++x)
        maps.set(GrassMaps::Bounds, x, y, 0.0f);

    std::vector<uint8_t> shape, data;
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});
    const GrassBatch batch{grass,
                           greenLook,
                           plane,
                           glm::mat4(1.0f),
                           {.density = 300.0f,
                            .height = 0.05f,
                            .width = 0.12f,
                            .bladesPerTuft = 8},
                           1.0f,
                           40.0f};
    const std::vector<uint8_t> pixels =
        drawPlane(harness,
                  plane,
                  blackLook,
                  0.0f,
                  [](FrameParams& frame) { frame.bloom.enabled = false; },
                  {},
                  {},
                  {&batch, 1});
    CHECK(!pixels.empty());

    if (!pixels.empty())
    {
      int grown = 0;
      int over = 0;

      for (int y = 0; y < SIZE.y; ++y)
        for (int x = 0; x < SIZE.x; ++x)
        {
          const glm::ivec3 pixel = pixelAt(pixels, x, y);
          const bool green = pixel.g > pixel.r + 15;
          grown += green && x < SIZE.x / 2;
          // (A blade is as wide as a few pixels, and leans.)
          over += green && x > SIZE.x * 5 / 8;
        }

      CHECK(grown > 200);
      CHECK(over == 0);
    }

    harness.renderer.destroyGrass(grass);
    harness.renderer.destroyMaterial(blackLook);
    harness.renderer.destroyMaterial(greenLook);
    harness.renderer.destroyMesh(plane);
    CHECK(reportErrors());
  }

  TEST("grass should tint the ground it covers in its own colour")
  {
    // A white 2 x 2 plane seen from above, grass too short to see on it:
    // green where it covers it (the left half), white where it's bare.
    const MeshData lawn = meshes::plane({2.0f, 2.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassGround ground =
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f));
    const GrassHandle grass = harness.renderer.createGrass(ground);
    const MeshHandle plane = harness.renderer.createMesh(lawn);
    MeshMaterial white;
    white.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
    MeshMaterial green;
    green.baseColor = {0.1f, 0.8f, 0.1f, 1.0f};
    const MaterialHandle whiteLook = harness.renderer.createMaterial(white);
    const MaterialHandle greenLook = harness.renderer.createMaterial(green);
    GrassMaps maps(ground.grid());

    for (int y = 0; y < maps.grid().size.y; ++y)
      for (int x = maps.grid().size.x / 2; x < maps.grid().size.x; ++x)
        maps.set(GrassMaps::Coverage, x, y, 0.0f);

    std::vector<uint8_t> shape, data;
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});

    const GrassBatch batch{grass,
                           greenLook,
                           plane,
                           glm::mat4(1.0f),
                           {.density = 50.0f, .height = 0.001f},
                           0.4f,
                           40.0f};
    const std::vector<uint8_t> pixels =
        drawPlane(harness,
                  plane,
                  whiteLook,
                  0.0f,
                  [](FrameParams& frame) { frame.bloom.enabled = false; },
                  {},
                  {},
                  {&batch, 1});
    CHECK(!pixels.empty());

    if (!pixels.empty())
    {
      const auto at = [&](int x, int y)
      { return &pixels[(std::size_t(y) * SIZE.x + x) * 4]; };
      const uint8_t* covered = at(SIZE.x / 4, SIZE.y / 2);
      const uint8_t* bare = at(SIZE.x * 3 / 4, SIZE.y / 2);
      CHECK(covered[1] > covered[0] + 40);               // green
      CHECK(std::abs(int(bare[0]) - int(bare[1])) < 12); // white (lit grey)
    }

    harness.renderer.destroyGrass(grass);
    harness.renderer.destroyMaterial(whiteLook);
    harness.renderer.destroyMaterial(greenLook);
    CHECK(reportErrors());
  }

  TEST("grass hidden behind what's drawn opaque should be left out, the "
       "picture just as it is with it all grown")
  {
    // A 20 x 20 lawn seen low down, all but its near end behind a wall, with
    // ambient occlusion (whose depth shows what's hidden); drawn as ever,
    // and by a renderer that grows hidden grass too (SFS_GRASS_UNCULLED).
    const MeshData lawn = meshes::plane({20.0f, 20.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassGround ground =
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f));
    MeshMaterial green;
    green.baseColor = {0.3f, 0.7f, 0.2f, 1.0f};
    MeshInstance wallAt;
    wallAt.model = glm::translate(glm::mat4(1.0f), {0.0f, -2.0f, 0.0f});
    const auto picture = [&](Harness& on)
    {
      const GrassHandle grass = on.renderer.createGrass(ground);
      const MeshHandle plane = on.renderer.createMesh(lawn);
      const MeshHandle wall =
          on.renderer.createMesh(meshes::box({20.0f, 0.5f, 4.0f}));
      const MaterialHandle look = on.renderer.createMaterial(green);
      const MaterialHandle looks[] = {look};
      MeshBatch wallBatch;
      wallBatch.mesh = wall;
      wallBatch.materials = looks;
      wallBatch.instances = {&wallAt, 1};
      const GrassBatch batch{grass,
                             look,
                             plane,
                             glm::mat4(1.0f),
                             {.density = 100.0f, .height = 0.3f},
                             0.0f,
                             40.0f};
      std::vector<uint8_t> pixels;

      // (A few frames, as a game would draw them.)
      for (int drawn = 0; drawn < 3; ++drawn)
        pixels = drawPlane(
            on,
            plane,
            look,
            1.0f,
            [&](FrameParams& frame)
            {
              frame.cameraPosition = {0.0f, -12.0f, 1.0f};
              frame.cameraForward =
                  glm::normalize(glm::vec3(0.0f, 10.0f, -0.6f));
              frame.view = glm::lookAt(frame.cameraPosition,
                                       glm::vec3(0.0f, -2.0f, 0.4f),
                                       glm::vec3(0.0f, 0.0f, 1.0f));
              frame.projection = glm::perspectiveRH_ZO(0.9f, 1.0f, 0.1f, 50.0f);
              frame.viewProjection = frame.projection * frame.view;
              frame.nearPlane = 0.1f;
              frame.farPlane = 50.0f;
              frame.bloom.enabled = false;
              frame.ambientOcclusion.enabled = true;
            },
            {},
            {&wallBatch, 1},
            {&batch, 1});

      on.renderer.destroyGrass(grass);
      on.renderer.destroyMaterial(look);
      return pixels;
    };
    const std::vector<uint8_t> culled = picture(harness);
    CHECK(!culled.empty());

    // Grass in front of the wall (low in the view, green).
    if (!culled.empty())
    {
      const uint8_t* front =
          &culled[(std::size_t(SIZE.y - 4) * SIZE.x + SIZE.x / 2) * 4];
      CHECK(front[1] > front[0] + 20);
    }

    // The same picture with hidden grass grown, but for the odd pixel where
    // blades level with each other were drawn in another order. Growing it is
    // a debug switch, so a build without debug features checks only the
    // culled picture.
    if (debugFeatures::compiled())
    {
      Harness all(context);
      const bool made = initializeWith(all, "SFS_GRASS_UNCULLED", "1");
      CHECK(made);
      const std::vector<uint8_t> grown = made ? picture(all) : culled;
      CHECK(culled.size() == grown.size());

      if (!culled.empty() && culled.size() == grown.size())
      {
        std::size_t differ = 0;

        for (std::size_t i = 0; i < culled.size(); i += 4)
          for (std::size_t c = 0; c < 3; ++c)
            if (std::abs(int(culled[i + c]) - int(grown[i + c])) > 8)
            {
              ++differ;
              break;
            }

        CHECK(differ * 200 < culled.size() / 4);
      }
    }

    CHECK(reportErrors());
  }

  TEST("a grass material should see its maps' data, on the blades and the "
       "ground")
  {
    // A grey 2 x 2 plane from above, under grass whose material is as bright
    // as its Data 0: painted 1 on the left half, 0 on the right.
    const MeshData lawn = meshes::plane({2.0f, 2.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassGround ground =
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f));
    const GrassHandle grass = harness.renderer.createGrass(ground);
    const MeshHandle plane = harness.renderer.createMesh(lawn);
    MeshMaterial grey;
    grey.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
    const MaterialHandle greyLook = harness.renderer.createMaterial(grey);
    graph::Graph g;
    const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
    const graph::NodeId node = g.add("grass", {});
    g.connect(node, 4, out, graph::kBaseColor); // data 0
    const MaterialHandle dataLook =
        harness.renderer.createMaterial(graphMaterial(g, AlphaMode::Opaque));
    GrassMaps maps(ground.grid());

    for (int y = 0; y < maps.grid().size.y; ++y)
      for (int x = 0; x < maps.grid().size.x / 2; ++x)
        maps.set(GrassMaps::Data0, x, y, 1.0f);

    std::vector<uint8_t> shape, data;
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});

    const auto draw = [&](float height)
    {
      const GrassBatch batch{grass,
                             dataLook,
                             plane,
                             glm::mat4(1.0f),
                             {.density = 200.0f, .height = height},
                             0.4f,
                             40.0f};
      return drawPlane(harness,
                       plane,
                       greyLook,
                       0.0f,
                       [](FrameParams& frame) { frame.bloom.enabled = false; },
                       {},
                       {},
                       {&batch, 1});
    };

    // The ground alone (blades too short to see), then blades over it.
    for (const float height : {0.001f, 0.3f})
    {
      const std::vector<uint8_t> pixels = draw(height);
      CHECK(!pixels.empty());

      if (pixels.empty())
        break;

      const auto brightness = [&](int x0, int x1)
      {
        int sum = 0;

        for (int y = SIZE.y / 4; y < SIZE.y * 3 / 4; ++y)
          for (int x = x0; x < x1; ++x)
            sum += pixels[(std::size_t(y) * SIZE.x + x) * 4 + 1];

        return sum / ((x1 - x0) * SIZE.y / 2);
      };
      const int wet = brightness(SIZE.x / 8, SIZE.x * 3 / 8);
      const int dry = brightness(SIZE.x * 5 / 8, SIZE.x * 7 / 8);
      CHECK(wet > dry + 60);
    }

    harness.renderer.destroyGrass(grass);
    harness.renderer.destroyMaterial(greyLook);
    harness.renderer.destroyMaterial(dataLook);
    CHECK(reportErrors());
  }

  TEST("grass lit at its blades' vertices should be as bright as lit at each "
       "point")
  {
    // Short grass (so none of it's in the nearest list) over a plane, in the
    // same colour: opaque, lit at its vertices; masked, at each point.
    const MeshData lawn = meshes::plane({2.0f, 2.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassHandle grass = harness.renderer.createGrass(
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f)));
    const MeshHandle plane = harness.renderer.createMesh(lawn);
    MeshMaterial grey;
    grey.baseColor = {0.5f, 0.5f, 0.5f, 1.0f};
    const MaterialHandle greyLook = harness.renderer.createMaterial(grey);
    graph::Graph g;
    const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
    const graph::NodeId color = g.add("vertexColor", {});
    g.connect(color, 0, out, graph::kBaseColor);

    const auto brightness = [&](AlphaMode mode)
    {
      const MaterialHandle look =
          harness.renderer.createMaterial(graphMaterial(g, mode));
      const GrassBatch batch{grass,
                             look,
                             plane,
                             glm::mat4(1.0f),
                             {.density = 400.0f, .height = 0.15f},
                             0.4f,
                             40.0f};
      const std::vector<uint8_t> pixels =
          drawPlane(harness,
                    plane,
                    greyLook,
                    0.0f,
                    [](FrameParams& frame) { frame.bloom.enabled = false; },
                    {},
                    {},
                    {&batch, 1});
      double sum = 0.0;

      for (std::size_t i = 1; i < pixels.size(); i += 4)
        sum += pixels[i];

      harness.renderer.destroyMaterial(look);
      return sum / glm::max(double(pixels.size() / 4), 1.0);
    };

    const double atVertices = brightness(AlphaMode::Opaque);
    const double atPoints = brightness(AlphaMode::Mask);
    CHECK(atPoints > 5.0);
    CHECK(std::abs(atVertices - atPoints) < 0.03 * atPoints);
    harness.renderer.destroyGrass(grass);
    harness.renderer.destroyMaterial(greyLook);
    CHECK(reportErrors());
  }

  TEST("edges should be anti-aliased: blended where a pixel is partly "
       "covered")
  if (harness.renderer.capabilities().antiAliasing)
  {
    // A white square turned 30 degrees, small enough to sit inside the view,
    // against a black sky: its slanted edges cross pixels part way.
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial white;
    white.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(white);
    MeshInstance turned;
    turned.model =
        glm::rotate(
            glm::mat4(1.0f), glm::radians(30.0f), glm::vec3(0.0f, 0.0f, 1.0f)) *
        glm::scale(glm::mat4(1.0f), glm::vec3(0.6f));
    const std::vector<uint8_t> pixels = drawPlane(
        harness,
        plane,
        material,
        0.0f,
        [](FrameParams& frame)
        {
          frame.lighting.skyColor = glm::vec3(0.0f);
          frame.bloom.enabled = false;
        },
        turned);
    CHECK(!pixels.empty());
    int inside = 0, between = 0;

    for (std::size_t i = 0; i < pixels.size(); i += 4)
    {
      inside += pixels[i] > 200;
      between += pixels[i] > 25 && pixels[i] < 175;
    }

    CHECK(inside > 300);
    // Without anti-aliasing every pixel is all square or all sky.
    CHECK(between > 40);
    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("UI should be drawn over the frame: boxes with smooth edges, and text "
       "from its texture")
  {
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial black;
    black.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(black);

    // A red box in the top left, rounded; a glyph (half covered) in white
    // from a texture, bottom right.
    UiTexture texture;
    texture.id = 7;
    texture.size = {2, 2};
    texture.pixels.assign(16, 255);

    for (int i = 0; i < 4; ++i)
      texture.pixels[i * 4 + 3] = 128; // half coverage

    UiQuad box;
    box.rect = {4.0f, 4.0f, 24.0f, 24.0f};
    box.color = {1.0f, 0.0f, 0.0f, 1.0f};
    box.radius = 8.0f;
    UiQuad glyph;
    glyph.kind = UiQuad::Glyph;
    glyph.texture = &texture;
    glyph.rect = {40.0f, 40.0f, 16.0f, 16.0f};
    glyph.uv = {0.0f, 0.0f, 1.0f, 1.0f};
    glyph.color = {1.0f, 1.0f, 1.0f, 1.0f};
    const UiQuad quads[] = {box, glyph};
    const std::vector<uint8_t> pixels = drawPlane(
        harness,
        plane,
        material,
        0.0f,
        [](FrameParams& frame)
        {
          frame.lighting.skyColor = glm::vec3(0.0f);
          frame.bloom.enabled = false;
        },
        {},
        {},
        {},
        quads);
    CHECK(!pixels.empty());

    if (!pixels.empty())
    {
      const auto at = [&](int x, int y)
      { return &pixels[(std::size_t(y) * SIZE.x + x) * 4]; };
      CHECK(at(16, 16)[0] > 240 && at(16, 16)[1] < 15); // inside: red
      CHECK(at(30, 16)[0] < 15);                        // beside: not
      CHECK(at(4, 4)[0] < 60); // a rounded corner: (nearly) not
      // Partly covered along its rounded corner.
      bool soft = false;

      for (int i = 4; i < 12; ++i)
        soft = soft || (at(i, i)[0] > 30 && at(i, i)[0] < 220);

      CHECK(soft);
      // The glyph: white at half its coverage (as the screen shows it).
      CHECK(at(48, 48)[0] > 90 && at(48, 48)[0] < 230 &&
            std::abs(int(at(48, 48)[0]) - int(at(48, 48)[2])) < 10);
    }

    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("a render scale should draw the scene smaller and fill the output "
       "with it, the UI still at the output's resolution, kept between 0.25 "
       "and 2")
  {
    harness.renderer.setRenderScale(10.0f);
    CHECK(harness.renderer.renderScale() == 2.0f);
    harness.renderer.setRenderScale(0.0f);
    CHECK(harness.renderer.renderScale() == 0.25f);

    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial white;
    white.baseColor = {0.9f, 0.9f, 0.9f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(white);
    UiQuad box;
    box.rect = {4.0f, 4.0f, 24.0f, 24.0f};
    box.color = {1.0f, 0.0f, 0.0f, 1.0f};
    const UiQuad quads[] = {box};
    const auto draw = [&](float scale)
    {
      harness.renderer.setRenderScale(scale);
      return drawPlane(
          harness,
          plane,
          material,
          0.0f,
          [](FrameParams& frame)
          {
            frame.lighting.skyColor = glm::vec3(0.2f, 0.4f, 0.8f);
            frame.bloom.enabled = false;
          },
          {},
          {},
          {},
          quads);
    };
    const std::vector<uint8_t> full = draw(1.0f);
    const std::vector<uint8_t> half = draw(0.5f);
    harness.renderer.setRenderScale(1.0f);
    CHECK(!full.empty() && full.size() == half.size());

    if (!full.empty() && full.size() == half.size())
    {
      const auto at = [&](const std::vector<uint8_t>& pixels, int x, int y)
      { return &pixels[(std::size_t(y) * SIZE.x + x) * 4]; };
      const auto near = [&](int x, int y)
      {
        for (int c = 0; c < 3; ++c)
          if (std::abs(int(at(full, x, y)[c]) - int(at(half, x, y)[c])) > 12)
            return false;

        return true;
      };
      // Drawn at half the size each way, it still fills the output: the
      // middle (the plane) and the far corner (the sky) as at full size.
      CHECK(near(SIZE.x / 2, SIZE.y / 2));
      CHECK(near(SIZE.x - 1, SIZE.y - 1));
      CHECK(near(SIZE.x - 1, 0));
      // The UI isn't scaled: its box's edge as sharp as ever.
      CHECK(at(half, 16, 16)[0] > 240 && at(half, 16, 16)[1] < 15);
      CHECK(at(half, 29, 16)[0] == at(full, 29, 16)[0]);
    }

    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("depth of field should blur what's out of focus, and leave what's in "
       "it sharp")
  if (harness.renderer.capabilities().depthOfField)
  {
    // A white plane with a black square on its right: a hard edge, 5 from
    // the camera.
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial white;
    white.baseColor = {1.0f, 1.0f, 1.0f, 1.0f};
    MeshMaterial black;
    black.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    const MaterialHandle whiteLook = harness.renderer.createMaterial(white);
    const MaterialHandle blackLook = harness.renderer.createMaterial(black);
    MeshInstance square;
    square.model = glm::translate(glm::mat4(1.0f), {0.5f, 0.0f, 0.01f}) *
                   glm::scale(glm::mat4(1.0f), {0.5f, 0.5f, 1.0f});
    const MaterialHandle blackMaterials[] = {blackLook};
    MeshBatch squareBatch;
    squareBatch.mesh = plane;
    squareBatch.materials = blackMaterials;
    squareBatch.instances = {&square, 1};

    const auto edge = [&](float focusDistance,
                          bool enabled,
                          float fStop = 0.1f,
                          float maxBlur = 0.25f)
    {
      const std::vector<uint8_t> pixels = drawPlane(
          harness,
          plane,
          whiteLook,
          0.0f,
          [&](FrameParams& frame)
          {
            frame.bloom.enabled = false;
            frame.depthOfField = {
                .enabled = enabled, .fStop = fStop, .maxBlur = maxBlur};
            frame.projection =
                glm::perspectiveRH_ZO(glm::radians(46.0f), 1.0f, 0.1f, 100.0f);
            frame.viewProjection = frame.projection * frame.view;
            frame.focusDistance = focusDistance;
          },
          {},
          {&squareBatch, 1});
      // The steepest step along the middle row.
      int steepest = 0;
      const std::size_t row = std::size_t(SIZE.y / 2) * SIZE.x;

      for (int x = 0; x + 1 < SIZE.x; ++x)
        steepest = std::max(steepest,
                            std::abs(int(pixels[(row + x) * 4]) -
                                     int(pixels[(row + x + 1) * 4])));

      return pixels.empty() ? -1 : steepest;
    };
    const int sharp = edge(5.0f, false);
    CHECK(sharp > 150);
    CHECK(edge(5.0f, true) > sharp * 9 / 10); // in focus: still sharp
    CHECK(edge(40.0f, true) < sharp * 2 / 3); // focused far beyond: blurred
    CHECK(edge(0.5f, true) < sharp * 2 / 3);  // and right up close
    // Through a real lens, at this distance and size: under a pixel, so as it
    // was drawn.
    CHECK(edge(40.0f, true, 2.8f) == sharp);
    // Nor however wide it opens, if nothing's to blur.
    CHECK(edge(40.0f, true, 0.1f, 0.0f) == sharp);
    harness.renderer.destroyMaterial(whiteLook);
    harness.renderer.destroyMaterial(blackLook);
    CHECK(reportErrors());
  }

  TEST("hundreds of point lights should each light their own spot")
  {
    // A 40 x 40 plane seen from above at night, a 20 x 20 grid of small lights
    // over it: far past the old 32.
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({40.0f, 40.0f}));
    MeshMaterial grey;
    grey.baseColor = {0.6f, 0.6f, 0.6f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(grey);
    std::vector<PointLight> lights;

    for (int y = 0; y < 20; ++y)
      for (int x = 0; x < 20; ++x)
      {
        PointLight light;
        light.position = {-19.0f + x * 2.0f, -19.0f + y * 2.0f, 0.4f};
        light.radius = 0.9f;
        light.intensity = 2.0f;
        light.color = {1.0f, 1.0f, 1.0f};
        lights.push_back(light);
      }

    const std::vector<uint8_t> pixels =
        drawPlane(harness,
                  plane,
                  material,
                  0.0f,
                  [&lights](FrameParams& frame)
                  {
                    frame.projection = glm::orthoRH_ZO(
                        -20.0f, 20.0f, -20.0f, 20.0f, 0.1f, 10.0f);
                    frame.viewProjection = frame.projection * frame.view;
                    frame.lighting.ambient = 0.05f;
                    frame.lighting.sun.diffuseStrength = 0.0f;
                    frame.lighting.sun.direction = {0.0f, 0.0f, -1.0f};
                    frame.pointLights = lights;
                    frame.bloom.enabled = false;
                  });
    CHECK(!pixels.empty());

    if (!pixels.empty())
    {
      // Each light's spot against the dark between it and the next.
      const auto brightness = [&](glm::vec2 world)
      {
        const int x =
            std::clamp(int((world.x + 20.0f) / 40.0f * SIZE.x), 0, SIZE.x - 1);
        const int y =
            std::clamp(int((20.0f - world.y) / 40.0f * SIZE.y), 0, SIZE.y - 1);
        const uint8_t* p = &pixels[(std::size_t(y) * SIZE.x + x) * 4];
        return int(p[0]) + p[1] + p[2];
      };
      int lit = 0;

      for (const PointLight& light : lights)
        if (brightness(glm::vec2(light.position)) >
            brightness(glm::vec2(light.position) + glm::vec2(1.0f)) + 30)
          ++lit;

      CHECK(lit == int(lights.size()));

      if (lit != int(lights.size()))
        std::fprintf(
            stderr, "  %d of %zu lights lit their spot\n", lit, lights.size());
    }

    harness.renderer.destroyMaterial(material);
    CHECK(reportErrors());
  }

  TEST("a surface's normal should lean the way its texture runs")
  {
    // On the plane, tangent space's +x is world +x and up the image is world
    // +y. The default sun is toward -x and -y, so leaning that way is brighter.
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    const auto brightness = [&](glm::vec3 normal)
    {
      graph::Graph g;
      const graph::NodeId out = g.add(std::string(graph::kOutputType), {});
      g.find(out)->inputs[graph::kNormal] = glm::vec4(normal, 0.0f);
      g.find(out)->inputs[graph::kBaseColor] =
          glm::vec4(0.3f); // not lit to white
      const MaterialHandle handle =
          harness.renderer.createMaterial(graphMaterial(g, AlphaMode::Opaque));
      const std::vector<uint8_t> pixels =
          drawPlane(harness, plane, handle, 0.0f);
      harness.renderer.destroyMaterial(handle);

      if (pixels.empty())
        return -1.0f;

      const std::size_t middle =
          (std::size_t(SIZE.y / 2) * SIZE.x + SIZE.x / 2) * 4;
      return float(pixels[middle]) + pixels[middle + 1] + pixels[middle + 2];
    };
    // Lighting tops out at full (so leaning toward the sun can't beat flat):
    // compare each lean with its opposite.
    CHECK(brightness({-0.6f, 0.0f, 0.8f}) > brightness({0.6f, 0.0f, 0.8f}));
    CHECK(brightness({0.0f, -0.6f, 0.8f}) > brightness({0.0f, 0.6f, 0.8f}));
    CHECK(brightness({0.6f, 0.0f, 0.8f}) < brightness({0.0f, 0.0f, 1.0f}));
    CHECK(reportErrors());
  }

  TEST("a mesh handle kept after its mesh is destroyed should find nothing, "
       "even once another mesh has its place")
  {
    const MeshHandle old =
        harness.renderer.createMesh(meshes::plane({1.0f, 1.0f}));
    CHECK(old.valid());
    harness.renderer.destroyMesh(old);
    const MeshHandle next =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    CHECK(next.valid());
    CHECK(next != old);
    CHECK(!harness.renderer.hasMesh(old));
    CHECK(harness.renderer.hasMesh(next));
    harness.renderer.destroyMesh(old); // stale: leaves `next` alone
    CHECK(harness.renderer.hasMesh(next));
    harness.renderer.destroyMesh(next);
    CHECK(reportErrors());
  }

  TEST("a texture bigger than the device allows should be drawn smaller, not "
       "fail")
  {
    auto wide = std::make_shared<TextureData>();
    wide->width = context.maxTextureSize() * 2;
    wide->height = 2;
    wide->rgba.assign(std::size_t(wide->width) * wide->height * 4, 200);
    MeshMaterial material;
    material.baseTexture = wide;
    const MaterialHandle handle = harness.renderer.createMaterial(material);
    CHECK(handle.valid());
    harness.draw(handle);
    harness.renderer.destroyMaterial(handle);
    CHECK(reportErrors());
  }

  // --- a physical sky and cascaded shadows ---------------------------------

  // A pixel's rgb (x across, y down).
  const auto sunAt = [](float degrees, float azimuth = 0.0f)
  {
    const float e = glm::radians(degrees);
    const float a = glm::radians(azimuth);
    return glm::vec3(
        std::cos(e) * std::cos(a), std::cos(e) * std::sin(a), std::sin(e));
  };
  // A frame's physical sky, its sun toward `toSun`.
  uint64_t skyRevision = 0;
  const auto physicalSky = [&](FrameParams& frame, const glm::vec3& toSun)
  {
    SkySettings settings;
    settings.model = SkyModel::Physical;
    static const auto model = std::make_shared<const PhysicalSky>(settings);
    frame.sky.physical = model;
    frame.sky.toSun = glm::normalize(toSun);
    frame.sky.sunLight = model->sunLight(toSun);
    frame.sky.irradiance = model->irradiance(toSun);
    frame.sky.groundLight = model->groundRadiance(toSun);
    frame.sky.revision = ++skyRevision;
    frame.lighting.sun.direction = frame.sky.toSun;
    // Exposed as a photo of a sunny day would be (the test's target isn't
    // sRGB, so mid-grey would be dark).
    frame.grading.toneMapper = ToneMapper::Aces;
    frame.grading.exposure = 1.5f;
    frame.bloom.enabled = false;
  };
  const MeshHandle skyPlane =
      harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
  MeshMaterial matte;
  matte.baseColor = {0.6f, 0.6f, 0.6f, 1.0f};
  matte.roughness = 1.0f;
  const MaterialHandle matteMaterial = harness.renderer.createMaterial(matte);

  TEST("a physical sky should be drawn behind everything: blue overhead by "
       "day, warm toward a setting sun, dark at night")
  {
    // Nothing drawn (the plane scaled away); a camera looking at the sky.
    MeshInstance nothing;
    nothing.model = glm::scale(glm::mat4(1.0f), glm::vec3(0.0f));
    const auto look = [&](const glm::vec3& toSun, const glm::vec3& at)
    {
      return drawPlane(
          harness,
          skyPlane,
          matteMaterial,
          0.0f,
          [&](FrameParams& frame)
          {
            physicalSky(frame, toSun);
            frame.cameraPosition = {0.0f, 0.0f, 1.7f};
            frame.view = glm::lookAt(frame.cameraPosition,
                                     frame.cameraPosition + at,
                                     glm::vec3(0.0f, 0.0f, 1.0f));
            frame.projection = glm::perspectiveRH_ZO(1.0f, 1.0f, 0.1f, 100.0f);
            frame.viewProjection = frame.projection * frame.view;
            frame.cameraForward = glm::normalize(at);
          },
          nothing);
    };
    const glm::vec3 upward = glm::normalize(glm::vec3(0.0f, 1.0f, 2.0f));
    const glm::ivec3 day = pixelAt(look(sunAt(50.0f, 180.0f), upward), 32, 32);
    CHECK(day.b > day.r + 30 && day.b > 60);

    // Toward a setting sun, along the horizon (just above it).
    const glm::vec3 west = sunAt(2.0f, 90.0f);
    const std::vector<uint8_t> dusk =
        look(west, glm::normalize(glm::vec3(0.0f, 1.0f, 0.12f)));
    const glm::ivec3 glow = pixelAt(dusk, 32, 40);
    CHECK(glow.r > glow.b + 30);

    const glm::ivec3 night = pixelAt(look(sunAt(-20.0f), upward), 32, 32);
    CHECK(night.r >= 0 && night.r + night.g + night.b < 40);
    CHECK(night.b >= night.r);

    if (day.b <= day.r + 30 || glow.r <= glow.b + 30 ||
        night.r + night.g + night.b >= 40)
      std::printf("    (sky: day %d %d %d, dusk %d %d %d, night %d %d %d)\n",
                  day.r,
                  day.g,
                  day.b,
                  glow.r,
                  glow.g,
                  glow.b,
                  night.r,
                  night.g,
                  night.b);

    CHECK(reportErrors());
  }

  TEST("a physical sky should light the scene: the sun by day, the sky's blue "
       "in its place at night, its reflections on metal")
  {
    const auto lit = [&](const glm::vec3& toSun, MaterialHandle material)
    {
      return pixelAt(
          drawPlane(harness,
                    skyPlane,
                    material,
                    0.0f,
                    [&](FrameParams& frame) { physicalSky(frame, toSun); }),
          32,
          32);
    };
    const glm::ivec3 noon = lit(sunAt(70.0f), matteMaterial);
    const glm::ivec3 dusk = lit(sunAt(3.0f), matteMaterial);
    const glm::ivec3 night = lit(sunAt(-20.0f), matteMaterial);
    CHECK(noon.g > 120);
    CHECK(dusk.g < noon.g - 40);
    CHECK(night.g < dusk.g && night.b >= night.r);

    // Smooth metal, seen from straight above, reflects the sky overhead.
    MeshMaterial chrome;
    chrome.baseColor = {0.95f, 0.95f, 0.95f, 1.0f};
    chrome.metallic = 1.0f;
    chrome.roughness = 0.05f;
    const MaterialHandle chromeMaterial =
        harness.renderer.createMaterial(chrome);
    const glm::ivec3 mirror = lit(sunAt(40.0f, 180.0f), chromeMaterial);
    CHECK(mirror.b > mirror.r + 20);
    harness.renderer.destroyMaterial(chromeMaterial);

    if (noon.g <= 120 || mirror.b <= mirror.r + 20)
      std::printf("    (lit: noon %d %d %d, dusk %d, night %d, mirror %d %d "
                  "%d)\n",
                  noon.r,
                  noon.g,
                  noon.b,
                  dusk.g,
                  night.g,
                  mirror.r,
                  mirror.g,
                  mirror.b);

    CHECK(reportErrors());
  }

  // A small sphere above the plane's right half, shadowing its left half
  // under a sun from +X, 45 degrees up.
  const MeshHandle blocker =
      harness.renderer.createMesh(meshes::sphere(0.25f, 12, 8));
  MeshInstance blockerAt;
  blockerAt.model =
      glm::translate(glm::mat4(1.0f), glm::vec3(0.4f, 0.0f, 0.8f));
  const MeshInstance blockers[] = {blockerAt};
  MeshBatch blockerBatch;
  blockerBatch.mesh = blocker;
  blockerBatch.instances = blockers;
  blockerBatch.shadowInstances = blockers;
  MeshInstance groundInstance;
  const MeshInstance grounds[] = {groundInstance};
  const glm::vec3 lowSun = glm::normalize(glm::vec3(1.0f, 0.0f, 1.0f));
  const auto shadowed = [&](uint32_t cascades, bool physical)
  {
    MeshBatch ground;
    ground.mesh = skyPlane;
    const MaterialHandle materials[] = {matteMaterial};
    ground.materials = materials;
    ground.instances = grounds;
    ground.shadowInstances = grounds;
    const MeshBatch batches[] = {blockerBatch, ground};
    MeshInstance nothing;
    nothing.model = glm::scale(glm::mat4(1.0f), glm::vec3(0.0f));
    return drawPlane(
        harness,
        skyPlane,
        matteMaterial,
        0.0f,
        [&](FrameParams& frame)
        {
          if (physical)
            physicalSky(frame, lowSun);

          frame.bloom.enabled = false;
          frame.lighting.sun.direction = lowSun;
          frame.shadows.enabled = true;
          frame.shadows.softness = 1.0f;
          frame.shadows.distance = 3.0f;
          frame.lightViewProjection =
              fitSunShadow(lowSun, glm::vec3(0.0f), 3.0f, 256);

          if (cascades > 1)
          {
            CascadeView view;
            view.position = frame.cameraPosition;
            view.forward = frame.cameraForward;
            view.perspective = false;
            view.halfExtent = {1.0f, 1.0f};
            view.nearPlane = 0.1f;
            view.farPlane = 10.0f;
            frame.cascades =
                fitSunCascades(lowSun, view, cascades, 10.0f, 0.5f, 256);
            frame.shadows.cascades = cascades;
          }
        },
        nothing,
        batches);
  };

  TEST("cascaded shadows should fall where the one map's do, and a frame "
       "without them should be exactly as before")
  {
    const std::vector<uint8_t> single = shadowed(1, false);
    const std::vector<uint8_t> cascaded = shadowed(4, false);
    // The sun from +X: the sphere at x = 0.4, 0.8 up, shadows x ~ -0.4.
    const glm::ivec3 inShadow = pixelAt(single, 19, 32);
    const glm::ivec3 inSun = pixelAt(single, 4, 10);
    CHECK(inShadow.g >= 0 && inShadow.g < inSun.g - 20);
    const glm::ivec3 cascadeShadow = pixelAt(cascaded, 19, 32);
    const glm::ivec3 cascadeSun = pixelAt(cascaded, 4, 10);
    CHECK(cascadeShadow.g < cascadeSun.g - 20);
    CHECK(std::abs(cascadeShadow.g - inShadow.g) < 12);
    CHECK(std::abs(cascadeSun.g - inSun.g) < 4);

    if (inShadow.g >= inSun.g - 20 || cascadeShadow.g >= cascadeSun.g - 20)
      std::printf("    (shadow %d sun %d; cascaded shadow %d sun %d)\n",
                  inShadow.g,
                  inSun.g,
                  cascadeShadow.g,
                  cascadeSun.g);

    // Under a physical sky, too.
    const std::vector<uint8_t> physical = shadowed(3, true);
    CHECK(pixelAt(physical, 19, 32).g < pixelAt(physical, 4, 10).g - 20);

    // Flat again, one map: every pixel as the first time (nothing of the
    // physical sky or the cascades left over).
    CHECK(shadowed(1, false) == single);
    CHECK(reportErrors());
  }
  // --- ambient occlusion, height fog and terrain ----------------------------

  // A 0.5 m box standing on the 2 x 2 plane, seen from above and to the side
  // in perspective; a grey, mostly ambient-lit scene (the sun low and weak,
  // no shadows), so what ambient occlusion takes shows.
  const MeshHandle crate =
      harness.renderer.createMesh(meshes::box({0.5f, 0.5f, 0.6f}));
  MeshInstance crateAt;
  const MeshInstance crates[] = {crateAt};
  MeshBatch crateBatch;
  crateBatch.mesh = crate;
  crateBatch.instances = crates;
  glm::mat4 cornerView(1.0f);
  const auto corner = [&](const AmbientOcclusionSettings& occlusion,
                          bool physical,
                          const ContactShadowSettings& contact = {},
                          float sunHeight = 10.0f)
  {
    const MeshBatch batches[] = {crateBatch};
    return drawPlane(
        harness,
        skyPlane,
        matteMaterial,
        0.0f,
        [&](FrameParams& frame)
        {
          if (physical)
            physicalSky(frame, sunAt(sunHeight, 200.0f));

          frame.bloom.enabled = false;
          frame.lighting.sun.direction = sunAt(sunHeight, 200.0f);
          frame.lighting.sun.diffuseStrength = 0.15f;
          frame.lighting.ambient = 0.8f;
          frame.cameraPosition = {2.2f, -2.2f, 2.0f};
          frame.view = glm::lookAt(frame.cameraPosition,
                                   glm::vec3(0.1f, -0.1f, 0.1f),
                                   glm::vec3(0.0f, 0.0f, 1.0f));
          frame.projection = glm::perspectiveRH_ZO(0.9f, 1.0f, 0.1f, 50.0f);
          frame.viewProjection = frame.projection * frame.view;
          frame.cameraForward = glm::normalize(glm::vec3(0.1f, -0.1f, 0.1f) -
                                               frame.cameraPosition);
          frame.nearPlane = 0.1f;
          frame.farPlane = 50.0f;
          frame.ambientOcclusion = occlusion;
          frame.contactShadows = contact;
          cornerView = frame.viewProjection;
        },
        {},
        batches);
  };
  // Where a world point is drawn, in the last corner view.
  const auto pixelOf = [&](const glm::vec3& world)
  {
    const glm::vec4 clip = cornerView * glm::vec4(world, 1.0f);
    return glm::ivec2(int((clip.x / clip.w * 0.5f + 0.5f) * SIZE.x),
                      int((0.5f - clip.y / clip.w * 0.5f) * SIZE.y));
  };

  TEST("ambient occlusion should darken the ground at the foot of a wall and "
       "not the open ground, on a flat sky and a physical one")
  {
    AmbientOcclusionSettings occlusion;
    occlusion.enabled = true;
    occlusion.radius = 0.5f;
    occlusion.intensity = 1.5f;
    occlusion.samples = 16;

    for (const bool physical : {false, true})
    {
      const std::vector<uint8_t> open = corner({}, physical);
      const std::vector<uint8_t> occluded = corner(occlusion, physical);
      // Just outside the box's +X face, on the ground; and far from it.
      const glm::ivec2 foot = pixelOf({0.29f, -0.05f, 0.0f});
      const glm::ivec2 away = pixelOf({0.85f, -0.85f, 0.0f});
      const glm::ivec3 footOpen = pixelAt(open, foot.x, foot.y);
      const glm::ivec3 footShaded = pixelAt(occluded, foot.x, foot.y);
      const glm::ivec3 awayOpen = pixelAt(open, away.x, away.y);
      const glm::ivec3 awayShaded = pixelAt(occluded, away.x, away.y);
      // (Under the physical sky, tone mapped, a little less.)
      const int darker = physical ? 3 : 10;
      CHECK(footOpen.g > 30);
      CHECK(footShaded.g < footOpen.g - darker);
      CHECK(std::abs(awayShaded.g - awayOpen.g) <= 3);

      if (footShaded.g >= footOpen.g - darker ||
          std::abs(awayShaded.g - awayOpen.g) > 3)
        std::printf("    (%s: foot %d -> %d, away %d -> %d)\n",
                    physical ? "physical" : "flat",
                    footOpen.g,
                    footShaded.g,
                    awayOpen.g,
                    awayShaded.g);
    }

    // Off again: exactly as before it was on.
    const std::vector<uint8_t> before = corner({}, false);
    corner(occlusion, false);
    CHECK(corner({}, false) == before);
    CHECK(reportErrors());
  }

  TEST("contact shadows should darken the ground at the foot of a box on its "
       "side away from the sun, under a physical sky only")
  {
    const ContactShadowSettings contact{
        .enabled = true, .length = 0.5f, .thickness = 0.5f, .strength = 1.0f};
    const std::vector<uint8_t> open = corner({}, true, {}, 35.0f);
    const std::vector<uint8_t> shaded = corner({}, true, contact, 35.0f);
    // Just outside the box's +X face (the sun's from -X), on the ground; and
    // far from it.
    const glm::ivec2 foot = pixelOf({0.29f, -0.05f, 0.0f});
    const glm::ivec2 away = pixelOf({0.85f, -0.85f, 0.0f});
    const glm::ivec3 footOpen = pixelAt(open, foot.x, foot.y);
    const glm::ivec3 footShaded = pixelAt(shaded, foot.x, foot.y);
    const glm::ivec3 awayOpen = pixelAt(open, away.x, away.y);
    const glm::ivec3 awayShaded = pixelAt(shaded, away.x, away.y);
    CHECK(footShaded.g < footOpen.g - 10);
    CHECK(std::abs(awayShaded.g - awayOpen.g) <= 3);

    if (footShaded.g >= footOpen.g - 10 ||
        std::abs(awayShaded.g - awayOpen.g) > 3)
      std::printf("    (foot %d -> %d, away %d -> %d)\n",
                  footOpen.g,
                  footShaded.g,
                  awayOpen.g,
                  awayShaded.g);

    // Under a flat sky they're not drawn: exactly as without them.
    CHECK(corner({}, false, contact, 35.0f) == corner({}, false, {}, 35.0f));
    CHECK(reportErrors());
  }
  harness.renderer.destroyMesh(crate);

  TEST("height fog should hide far things in the sky's colour, thin with "
       "height, and start where it starts")
  {
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial red;
    red.baseColor = {1.0f, 0.0f, 0.0f, 1.0f};
    const MaterialHandle material = harness.renderer.createMaterial(red);
    // The plane 5 below the camera (at 5 up); the sky blue.
    const auto draw = [&](const FogSettings& fog, float density = 1.0f)
    {
      const std::vector<uint8_t> pixels =
          drawPlane(harness,
                    plane,
                    material,
                    0.0f,
                    [&](FrameParams& frame)
                    {
                      frame.bloom.enabled = false;
                      frame.lighting.skyColor = {0.0f, 0.0f, 1.0f};
                      frame.fog = fog;
                      frame.fogDensity = density;
                    });
      return pixelAt(pixels, 32, 32);
    };
    const glm::ivec3 clear = draw({});
    FogSettings thick{.enabled = true, .heightFalloff = 0.0f};
    const glm::ivec3 fogged = draw(thick);
    CHECK(clear.r > 100 && clear.b < 30);
    CHECK(fogged.r < 20 && fogged.b > 220);
    // Thinner with height: based far below, little reaches up to the plane.
    FogSettings low = thick;
    low.heightFalloff = 2.0f;
    low.baseHeight = -3.0f;
    const glm::ivec3 thin = draw(low);
    CHECK(thin.r > fogged.r + 60 && thin.b < fogged.b - 60);
    // Starting past the plane: none.
    FogSettings far = thick;
    far.startDistance = 6.0f;
    CHECK(draw(far) == clear);
    // At most half.
    FogSettings half = thick;
    half.maxOpacity = 0.5f;
    const glm::ivec3 halfway = draw(half);
    CHECK(std::abs(halfway.b - 128) < 30 && halfway.r > 60);
    // On, but none in the air.
    CHECK(draw(thick, 0.0f) == clear);
    harness.renderer.destroyMaterial(material);
    harness.renderer.destroyMesh(plane);
    CHECK(reportErrors());
  }

  TEST("height fog under a physical sky should glow toward the sun, and fog "
       "the sky's horizon")
  {
    MeshInstance nothing;
    nothing.model = glm::scale(glm::mat4(1.0f), glm::vec3(0.0f));
    const glm::vec3 west = sunAt(4.0f, 90.0f);
    const auto look = [&](const FogSettings& fog, const glm::vec3& at)
    {
      return pixelAt(
          drawPlane(
              harness,
              skyPlane,
              matteMaterial,
              0.0f,
              [&](FrameParams& frame)
              {
                physicalSky(frame, west);
                frame.sky.physical = std::make_shared<const PhysicalSky>(
                    SkySettings{.model = SkyModel::Physical, .sunSize = 0.0f});
                frame.cameraPosition = {0.0f, 0.0f, 1.7f};
                frame.view = glm::lookAt(frame.cameraPosition,
                                         frame.cameraPosition + at,
                                         glm::vec3(0.0f, 0.0f, 1.0f));
                frame.projection =
                    glm::perspectiveRH_ZO(1.0f, 1.0f, 0.1f, 400.0f);
                frame.viewProjection = frame.projection * frame.view;
                frame.cameraForward = glm::normalize(at);
                frame.farPlane = 400.0f;
                frame.fog = fog;
                frame.fogDensity = 0.05f;
              },
              nothing),
          32,
          32);
    };
    FogSettings fog{.enabled = true, .heightFalloff = 0.05f};
    const glm::vec3 towardSun = glm::normalize(glm::vec3(0.0f, 1.0f, 0.05f));
    const glm::vec3 awayFromSun = glm::normalize(glm::vec3(0.0f, -1.0f, 0.05f));
    const glm::ivec3 sunward = look(fog, towardSun);
    const glm::ivec3 behind = look(fog, awayFromSun);
    const glm::ivec3 clearSunward = look({}, towardSun);
    CHECK(sunward.r > behind.r + 20);
    CHECK(sunward != clearSunward);

    if (sunward.r <= behind.r + 20)
      std::printf("    (toward the sun %d %d %d, away %d %d %d)\n",
                  sunward.r,
                  sunward.g,
                  sunward.b,
                  behind.r,
                  behind.g,
                  behind.b);

    CHECK(reportErrors());
  }

  TEST("a physical sky's clear air should turn far things blue, more the "
       "greater its scale")
  {
    // Dark ground 1.5 km straight below. (What's brighter than the sky, the air
    // yellows instead.)
    MeshMaterial dark = matte;
    dark.baseColor = {0.03f, 0.03f, 0.03f, 1.0f};
    const MaterialHandle darkMaterial = harness.renderer.createMaterial(dark);
    const auto look = [&](float airScale)
    {
      MeshInstance ground;
      ground.model = glm::scale(glm::mat4(1.0f), glm::vec3(4000.0f));
      return pixelAt(
          drawPlane(
              harness,
              skyPlane,
              darkMaterial,
              0.0f,
              [&](FrameParams& frame)
              {
                physicalSky(frame, sunAt(50.0f, 90.0f));
                frame.sky.physical =
                    std::make_shared<const PhysicalSky>(SkySettings{
                        .model = SkyModel::Physical, .airScale = airScale});
                frame.cameraPosition = {0.0f, 0.0f, 1500.0f};
                frame.view = glm::lookAt(frame.cameraPosition,
                                         glm::vec3(0.0f),
                                         glm::vec3(0.0f, 1.0f, 0.0f));
                frame.projection =
                    glm::perspectiveRH_ZO(1.0f, 1.0f, 1.0f, 3000.0f);
                frame.viewProjection = frame.projection * frame.view;
                frame.farPlane = 3000.0f;
              },
              ground),
          32,
          32);
    };
    const glm::ivec3 none = look(0.0f);
    const glm::ivec3 real = look(1.0f);
    const glm::ivec3 much = look(10.0f);
    CHECK(real.b - real.r > none.b - none.r);
    CHECK(much.b - much.r > real.b - real.r + 10);
    std::printf("    (red and blue: none %d %d, real %d %d, x 10 %d %d)\n",
                none.r,
                none.b,
                real.r,
                real.b,
                much.r,
                much.b);
    CHECK(reportErrors());
  }

  TEST("fog should be darker where something keeps the sun off it, and glow "
       "round a lamp by night, within its reach")
  {
    MeshInstance nothing;
    nothing.model = glm::scale(glm::mat4(1.0f), glm::vec3(0.0f));
    // A slab overhead, seen only by the sun: the view looks level under it.
    const MeshHandle slab =
        harness.renderer.createMesh(meshes::box({80.0f, 80.0f, 1.0f}));
    MeshInstance overhead;
    overhead.model =
        glm::translate(glm::mat4(1.0f), glm::vec3(0.0f, 20.0f, 20.0f));
    const MaterialHandle materials[] = {matteMaterial};
    MeshBatch roof;
    roof.mesh = slab;
    roof.materials = materials;
    roof.shadowInstances = {&overhead, 1};
    PointLight lamp;
    lamp.position = {0.0f, 10.0f, 1.7f};
    lamp.radius = 8.0f;
    lamp.intensity = 2.0f;
    lamp.color = glm::vec3(1.0f);
    lamp.castsShadow = false;
    const auto draw = [&](const FogSettings& fog, float sunUp, bool shaded)
    {
      return pixelAt(drawPlane(
                         harness,
                         skyPlane,
                         matteMaterial,
                         0.0f,
                         [&](FrameParams& frame)
                         {
                           const glm::vec3 toSun = sunAt(sunUp, 90.0f);
                           physicalSky(frame, toSun);
                           frame.grading.exposure = 0.0f;
                           frame.cameraPosition = {0.0f, 0.0f, 1.7f};
                           frame.cameraForward = {0.0f, 1.0f, 0.0f};
                           frame.view = glm::lookAt(
                               frame.cameraPosition,
                               frame.cameraPosition + frame.cameraForward,
                               glm::vec3(0.0f, 0.0f, 1.0f));
                           frame.projection =
                               glm::perspectiveRH_ZO(1.0f, 1.0f, 0.1f, 400.0f);
                           frame.viewProjection = frame.projection * frame.view;
                           frame.farPlane = 400.0f;
                           frame.shadows.enabled = true;
                           frame.lightViewProjection = fitSunShadow(
                               toSun, glm::vec3(0.0f, 20.0f, 0.0f), 50.0f, 256);
                           frame.fog = fog;
                           frame.fogDensity = 0.05f;

                           if (sunUp < 0.0f)
                             frame.pointLights = {&lamp, 1};
                         },
                         nothing,
                         shaded ? std::span<const MeshBatch>(&roof, 1)
                                : std::span<const MeshBatch>()),
                     32,
                     32);
    };
    // The air's light is averaged over frames: enough of them that none of the
    // look before is left.
    const auto look = [&](const FogSettings& fog, float sunUp, bool shaded)
    {
      constexpr int SETTLED = 50;

      for (int i = 1; i < SETTLED; ++i)
        draw(fog, sunUp, shaded);

      return draw(fog, sunUp, shaded);
    };
    const FogSettings fog{.enabled = true, .heightFalloff = 0.0f};
    FogSettings unlit = fog;
    unlit.litReach = 0.0f;
    FogSettings lampless = fog;
    lampless.lampGlow = 0.0f;
    const auto sum = [](const glm::ivec3& c) { return c.r + c.g + c.b; };
    const int open = sum(look(fog, 80.0f, false));
    const int shaded = sum(look(fog, 80.0f, true));
    const int lit = sum(look(fog, -30.0f, false));
    const int dark = sum(look(lampless, -30.0f, false));
    std::printf("    (open %d, shaded %d; lamp %d, none %d)\n",
                open,
                shaded,
                lit,
                dark);

    if (harness.renderer.capabilities().pointLightShadows)
    {
      CHECK(shaded < open - 20);
      CHECK(lit > dark + 20);
    }

    // The same air in the open whether the grid or the sum finds it, and
    // past the grid nothing keeps the sun off.
    CHECK(std::abs(sum(look(unlit, 80.0f, false)) - open) < 12);
    CHECK(sum(look(unlit, 80.0f, true)) == sum(look(unlit, 80.0f, false)));
    harness.renderer.destroyMesh(slab);
    CHECK(reportErrors());
  }

  TEST("rain should wet the open ground and not the ground under a roof (but "
       "for a roof SFS_RAIN_MAP_EXCLUDE names), and its overhead map, "
       "streaks, splashes and drips should build")
  {
    // A roof over the plane's left half, above the camera (out of view): on
    // rain's overhead map, but not in the picture.
    const MeshHandle roof =
        harness.renderer.createMesh(meshes::box({1.2f, 3.0f, 0.2f}));
    MeshInstance roofAt;
    roofAt.model =
        glm::translate(glm::mat4(1.0f), glm::vec3(-0.6f, 0.0f, 6.0f));
    const MeshInstance roofs[] = {roofAt};
    const MaterialHandle materials[] = {matteMaterial};
    MeshBatch roofBatch;
    roofBatch.mesh = roof;
    roofBatch.materials = materials;
    roofBatch.instances = roofs;
    roofBatch.shadowInstances = roofs;
    // The plane under `roofs` (on `on`, with its own meshes and material).
    const auto drawOn = [&](Harness& on,
                            MeshHandle plane,
                            MaterialHandle material,
                            const MeshBatch& over,
                            float rain,
                            float wetness)
    {
      return drawPlane(on,
                       plane,
                       material,
                       1.0f,
                       [&](FrameParams& frame)
                       {
                         frame.bloom.enabled = false;
                         frame.lighting.ambient = 1.0f;
                         // The sun straight down, its shadow map well below the
                         // roof.
                         frame.lighting.sun.direction = {0.0f, 0.0f, 1.0f};
                         frame.shadows.enabled = true;
                         frame.lightViewProjection =
                             glm::orthoRH_ZO(
                                 -5.0f, 5.0f, -5.0f, 5.0f, 0.1f, 4.0f) *
                             glm::lookAt(glm::vec3(0.0f, 0.0f, 2.0f),
                                         glm::vec3(0.0f),
                                         glm::vec3(0.0f, 1.0f, 0.0f));
                         frame.rainfall = rain;
                         frame.globals[kShaderGlobalWetness].x = wetness;
                       },
                       {},
                       {&over, 1});
    };
    const auto draw = [&](float rain, float wetness) {
      return drawOn(harness, skyPlane, matteMaterial, roofBatch, rain, wetness);
    };
    // A column's median green (drips may fall across a few of its pixels).
    const auto column = [&](const std::vector<uint8_t>& pixels, int x)
    {
      std::vector<int> greens;

      for (int y = 8; y < SIZE.y - 8; ++y)
        greens.push_back(pixelAt(pixels, x, y).g);

      std::nth_element(
          greens.begin(), greens.begin() + greens.size() / 2, greens.end());
      return greens[greens.size() / 2];
    };
    const std::vector<uint8_t> dry = draw(0.0f, 0.0f);
    const std::vector<uint8_t> wet = draw(0.0f, 1.0f);
    // Under the roof (x -0.5) and in the open (x 0.6).
    const int shelteredDry = column(dry, 16);
    const int shelteredWet = column(wet, 16);
    const int openDry = column(dry, 51);
    const int openWet = column(wet, 51);
    CHECK(openDry > 40);
    CHECK(std::abs(shelteredWet - shelteredDry) <= 3);
    CHECK(openWet < openDry - 10);

    if (!(std::abs(shelteredWet - shelteredDry) <= 3 && openWet < openDry - 10))
      std::printf("    (sheltered %d -> %d, open %d -> %d)\n",
                  shelteredDry,
                  shelteredWet,
                  openDry,
                  openWet);

    // A downpour: every part of the rain drawn.
    CHECK(!draw(1.0f, 1.0f).empty());
    harness.renderer.destroyMesh(roof);
    CHECK(reportErrors());

    // A renderer leaving the roof out of the overhead map, by its mesh's
    // name: the ground under it wets as the open ground does. Leaving it out
    // is a debug switch, checked only where debug features are compiled in.
    Harness leaving(context);
    const bool made =
        debugFeatures::compiled() &&
        initializeWith(leaving, "SFS_RAIN_MAP_EXCLUDE", "other, test:roof*");
    CHECK(made || !debugFeatures::compiled());

    if (made)
    {
      const MeshHandle plane =
          leaving.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
      const MeshHandle leftOut =
          leaving.renderer.createMesh(meshes::box({1.2f, 3.0f, 0.2f}));
      leaving.renderer.setMeshName(leftOut, "test:roof");
      const MaterialHandle look = leaving.renderer.createMaterial(matte);
      MeshBatch leftOutBatch = roofBatch;
      leftOutBatch.mesh = leftOut;
      leftOutBatch.materials = {&look, 1};
      const std::vector<uint8_t> wetUnder =
          drawOn(leaving, plane, look, leftOutBatch, 0.0f, 1.0f);
      CHECK(!wetUnder.empty());

      if (!wetUnder.empty())
        CHECK(column(wetUnder, 16) < shelteredDry - 10);

      leaving.renderer.destroyMaterial(look);
      leaving.renderer.destroyMesh(leftOut);
      leaving.renderer.destroyMesh(plane);
      CHECK(reportErrors());
    }
  }

  TEST("a terrain material should blend its layers by its splat map, and show "
       "the map painted")
  {
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    const auto solid = [](uint8_t r, uint8_t g, uint8_t b)
    {
      auto image = std::make_shared<TextureData>();
      image->width = image->height = 8;

      for (int i = 0; i < 64; ++i)
        image->rgba.insert(image->rgba.end(), {r, g, b, 255});

      return image;
    };
    // The left half the first layer (red), the right the second (green).
    auto splat = blankSplat(16);

    for (int y = 0; y < 16; ++y)
      for (int x = 8; x < 16; ++x)
        splat->rgba[(std::size_t(y) * 16 + x) * 4] = 255;

    for (const bool antiTiling : {false, true})
    {
      auto terrain = std::make_shared<TerrainMaterial>();
      terrain->splat = splat;
      terrain->antiTiling = antiTiling;
      terrain->variation = 0.0f;
      terrain->layers.push_back({.baseTexture = solid(255, 0, 0)});
      terrain->layers.push_back({.baseTexture = solid(0, 255, 0)});
      MeshMaterial look;
      look.terrain = terrain;
      const MaterialHandle material = harness.renderer.createMaterial(look);
      CHECK(material.valid());
      const auto draw = [&]
      {
        return drawPlane(harness,
                         plane,
                         material,
                         0.0f,
                         [](FrameParams& frame)
                         {
                           frame.bloom.enabled = false;
                           frame.lighting.ambient = 1.0f;
                         });
      };
      const std::vector<uint8_t> pixels = draw();
      const glm::ivec3 left = pixelAt(pixels, 8, 32);
      const glm::ivec3 right = pixelAt(pixels, 56, 32);
      CHECK(left.r > 120 && left.g < 30);
      CHECK(right.g > 120 && right.r < 30);

      if (!(left.r > 120 && left.g < 30 && right.g > 120 && right.r < 30))
        std::printf("    (anti-tiling %d: left %d %d %d, right %d %d %d)\n",
                    antiTiling,
                    left.r,
                    left.g,
                    left.b,
                    right.r,
                    right.g,
                    right.b);

      // Paint the left green too: shown once updated.
      if (antiTiling)
      {
        const auto changed =
            paintSplat(*splat, {0.25f, 0.5f}, {0.3f, 0.6f}, 1, 1.0f, 0.0f);
        CHECK(changed.second.x > changed.first.x);
        harness.renderer.updateTexture(splat, changed.first, changed.second);
        const glm::ivec3 painted = pixelAt(draw(), 8, 32);
        CHECK(painted.g > 120 && painted.r < 30);
      }

      harness.renderer.destroyMaterial(material);
    }

    harness.renderer.destroyMesh(plane);
    CHECK(reportErrors());
  }

  TEST("a deformed terrain should be cut out under its patch, and hidden by "
       "the grass that covers it")
  {
    // A red 2 x 2 terrain seen from above against black: grass too short to
    // see covers its left half (a little sparsely over part of it), and its
    // patch (not drawn) cuts a hole in its right.
    const MeshData lawn = meshes::plane({2.0f, 2.0f});
    std::vector<glm::vec3> positions;

    for (const MeshVertex& vertex : lawn.vertices)
      positions.push_back(vertex.position);

    const GrassGround ground =
        GrassGround::build(positions, lawn.indices, glm::mat4(1.0f));
    const GrassHandle grass = harness.renderer.createGrass(ground);
    const MeshHandle plane = harness.renderer.createMesh(lawn);
    auto red = std::make_shared<TextureData>();
    red->width = red->height = 8;

    for (int i = 0; i < 64; ++i)
      red->rgba.insert(red->rgba.end(), {255, 0, 0, 255});

    auto terrain = std::make_shared<TerrainMaterial>();
    terrain->splat = blankSplat(16);
    terrain->variation = 0.0f;
    terrain->deformable = true;
    terrain->layers.push_back({.baseTexture = red});
    MeshMaterial look;
    look.terrain = terrain;
    MeshMaterial green;
    green.baseColor = {0.1f, 0.8f, 0.1f, 1.0f};
    const MaterialHandle terrainLook = harness.renderer.createMaterial(look);
    const MaterialHandle greenLook = harness.renderer.createMaterial(green);
    GrassMaps maps(ground.grid());

    for (int y = 0; y < maps.grid().size.y; ++y)
      for (int x = maps.grid().size.x / 2; x < maps.grid().size.x; ++x)
        maps.set(GrassMaps::Coverage, x, y, 0.0f);

    for (int y = maps.grid().size.y / 2; y < maps.grid().size.y; ++y)
      for (int x = 0; x < maps.grid().size.x / 2; ++x)
        maps.set(GrassMaps::Coverage, x, y, 0.96f);

    std::vector<uint8_t> shape, data;
    maps.pixels({0, 0}, maps.grid().size, shape, data);
    harness.renderer.updateGrassMaps(
        grass,
        GrassMapsImage{maps.grid(), {0, 0}, maps.grid().size, shape, data});
    TerrainDeformation deformation;
    deformation.size = GroundMarks::WINDOW;
    deformation.patchCenter = {0.5f, 0.0f};
    deformation.patchHalf = 0.2f;
    harness.renderer.setTerrainDeformation(terrainLook, deformation);
    const GrassBatch batch{grass,
                           greenLook,
                           plane,
                           glm::mat4(1.0f),
                           {.density = 50.0f, .height = 0.001f},
                           0.4f,
                           40.0f};
    const std::vector<uint8_t> pixels =
        drawPlane(harness,
                  plane,
                  terrainLook,
                  0.0f,
                  [](FrameParams& frame)
                  {
                    frame.bloom.enabled = false;
                    frame.lighting.ambient = 1.0f;
                    frame.lighting.skyColor = glm::vec3(0.0f);
                  },
                  {},
                  {},
                  {&batch, 1});
    CHECK(!pixels.empty());

    if (!pixels.empty())
    {
      const glm::ivec3 covered = pixelAt(pixels, SIZE.x / 4, SIZE.y / 4);
      const glm::ivec3 across = pixelAt(pixels, SIZE.x / 4, SIZE.y * 3 / 4);
      const glm::ivec3 hole = pixelAt(pixels, SIZE.x * 3 / 4, SIZE.y / 2);
      const glm::ivec3 bare = pixelAt(pixels, SIZE.x * 15 / 16, SIZE.y / 2);
      CHECK(covered.g > covered.r + 40);
      // None of the terrain shows through the sparser grass either.
      CHECK(std::abs(across.r - covered.r) <= 2);
      CHECK(std::abs(across.g - covered.g) <= 2);
      CHECK(hole.r < 10 && hole.g < 10);
      CHECK(bare.r > bare.g + 40);
    }

    harness.renderer.destroyGrass(grass);
    harness.renderer.destroyMaterial(terrainLook);
    harness.renderer.destroyMaterial(greenLook);
    harness.renderer.destroyMesh(plane);
    CHECK(reportErrors());
  }

  TEST("a skinned mesh should draw deformed by its pose, its copy's own")
  {
    const MeshHandle plane =
        harness.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
    MeshMaterial black;
    black.baseColor = {0.0f, 0.0f, 0.0f, 1.0f};
    const MaterialHandle ground = harness.renderer.createMaterial(black);

    // A white square 0.5 across over the middle, every vertex on one joint
    // bound where the mesh is.
    MeshData square = meshes::plane({0.5f, 0.5f});

    for (MeshVertex& vertex : square.vertices)
      vertex.position.z = 0.1f;

    MeshMaterial white;
    white.unlit = true;
    square.sections = {
        {0, static_cast<uint32_t>(square.indices.size()), white, ""}};
    auto skin = std::make_shared<MeshSkin>();
    skin->joints = {"bone"};
    skin->inverseBind = {glm::mat4(1.0f)};
    square.skinWeights.resize(square.vertices.size());

    for (SkinWeights& weights : square.skinWeights)
      weights.weights = {1.0f, 0.0f, 0.0f, 0.0f};

    computeJointBounds(*skin, square.vertices, square.skinWeights);
    square.skin = skin;
    const MeshHandle base = harness.renderer.createMesh(square);
    const MeshHandle copy = harness.renderer.createSkinnedMesh(base);
    CHECK(base.valid());
    CHECK(copy.valid());
    // Only a skinned mesh has copies.
    CHECK(!harness.renderer.createSkinnedMesh(plane).valid());

    const auto draw = [&]
    {
      const MeshInstance instance;
      MeshBatch batch;
      batch.mesh = copy;
      batch.instances = {&instance, 1};
      return drawPlane(harness,
                       plane,
                       ground,
                       0.0f,
                       [](FrameParams& frame) { frame.bloom.enabled = false; },
                       {},
                       {&batch, 1});
    };
    const auto bright = [](const std::vector<uint8_t>& pixels, int x, int y)
    {
      const std::size_t i = (std::size_t(y) * SIZE.x + x) * 4;
      return pixels[i] + pixels[i + 1] + pixels[i + 2];
    };

    // As bound until posed: in the middle.
    const std::vector<uint8_t> bound = draw();
    CHECK(!bound.empty());
    // Posed: its joint half a unit along +x (a quarter of the view), the
    // square with it. (+x is to the right in this top-down view.)
    const glm::mat4 moved =
        glm::translate(glm::mat4(1.0f), glm::vec3(0.5f, 0.0f, 0.0f));
    Aabb posedBounds =
        skinnedBounds(*skin, std::span<const glm::mat4>(&moved, 1));
    harness.renderer.setSkinPose(copy, {&moved, 1}, posedBounds);
    const std::vector<uint8_t> posed = draw();
    CHECK(!posed.empty());

    if (!bound.empty() && !posed.empty())
    {
      const int middle = SIZE.x / 2;
      const int right = SIZE.x / 2 + SIZE.x / 4;
      CHECK(bright(bound, middle, SIZE.y / 2) > 300);
      CHECK(bright(bound, right + 4, SIZE.y / 2) < 100);
      CHECK(bright(posed, right, SIZE.y / 2) > 300);
      CHECK(bright(posed, middle - 6, SIZE.y / 2) < 100);

      if (bright(posed, right, SIZE.y / 2) <= 300)
        std::printf("    (posed: middle %d, right %d)\n",
                    bright(posed, middle, SIZE.y / 2),
                    bright(posed, right, SIZE.y / 2));
    }

    // The original is still as bound, and its copy goes with it.
    harness.renderer.destroyMesh(base);
    CHECK(!harness.renderer.hasMesh(copy));
    harness.renderer.destroyMesh(copy); // ignored: already gone
    harness.renderer.destroyMesh(plane);
    harness.renderer.destroyMaterial(ground);
    CHECK(reportErrors());
  }

  TEST("with SFS_SCENE_SAMPLES=1 the lit pass should draw a sample a pixel, "
       "temporal anti-aliasing on and depth of field reading its depth; with "
       "2, two where the adapter's formats allow it")
  if (debugFeatures::compiled() && !context.onOpenGL())
    for (const char* samples : {"1", "2"})
    {
      // The context reads it as it starts (2 needs a device feature).
      WebGpuContext asked;
      bool started = false;
      {
        const testing::ScopedEnvironment set("SFS_SCENE_SAMPLES", samples);
        started = asked.initHeadless();
      }
      CHECK(started);

      if (!started)
        continue;

      const auto count = static_cast<uint32_t>(samples[0] - '0');
      CHECK(asked.sceneSamples() == count ||
            (count == 2 && asked.sceneSamples() == 0));
      {
        Harness fewer(asked);
        const bool made = fewer.initialize();
        CHECK(made);

        if (made)
        {
          CHECK(fewer.renderer.capabilities().antiAliasing ==
                (asked.sceneSamples() != 1));
          const MeshHandle plane =
              fewer.renderer.createMesh(meshes::plane({2.0f, 2.0f}));
          const MaterialHandle look = fewer.renderer.createMaterial(matte);
          const std::vector<uint8_t> pixels =
              drawPlane(fewer,
                        plane,
                        look,
                        0.0f,
                        [](FrameParams& frame)
                        {
                          frame.depthOfField = {.enabled = true, .fStop = 0.1f};
                          frame.focusDistance = 40.0f;
                        });
          CHECK(!pixels.empty());
          fewer.renderer.destroyMaterial(look);
          fewer.renderer.destroyMesh(plane);
        }
      }
      asked.release();
      CHECK(reportErrors());
    }

  harness.renderer.destroyMesh(blocker);
  harness.renderer.destroyMaterial(matteMaterial);
  harness.renderer.destroyMesh(skyPlane);

  return testing::report("webGpuRendererTests");
}
