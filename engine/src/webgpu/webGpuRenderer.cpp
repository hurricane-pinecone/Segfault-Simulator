#include "engine/webgpu/webGpuRenderer.h"

#include "engine/core/logger/logger.h"
#include "engine/core/rendering/decalAtlas.h"
#include "engine/core/rendering/materialGraphCompiler.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/core/util/string.h"
#include "engine/webgpu/webGpuContext.h"
#include "engine/webgpu/wgpuUtil.h"
#ifndef __EMSCRIPTEN__
  #include <webgpu/wgpu.h>
#endif
#include "shaders/meshShaders.h"

#include <glm/glm/ext/matrix_clip_space.hpp>
#include <glm/glm/ext/scalar_constants.hpp>
#include <glm/glm/ext/vector_int4.hpp>
#include <glm/glm/ext/vector_uint4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/gtc/constants.hpp>
#include <glm/glm/gtc/packing.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

namespace sfs
{

namespace
{
// The least and most share of the output's resolution the scene is drawn at.
constexpr float LEAST_RENDER_SCALE = 0.25f;
constexpr float MOST_RENDER_SCALE = 2.0f;

constexpr WGPUTextureFormat DEPTH_FORMAT = WGPUTextureFormat_Depth32Float;
// The lit scene and bloom: HDR, so light above 1 survives to bloom.
constexpr WGPUTextureFormat SCENE_FORMAT = WGPUTextureFormat_RGBA16Float;
// Samples a pixel the lit pass draws with (multisampled anti-aliasing: smooth
// edges and thin grass), resolved into the scene's textures after it.
constexpr uint32_t SCENE_SAMPLES_MOST = 4;
// Bloom's levels: up to this many, each half the one before, while they're
// at least BLOOM_SMALLEST pixels.
constexpr int BLOOM_LEVELS = 6;
constexpr int BLOOM_SMALLEST = 8;

// Each point-shadow face's uniforms sit at a multiple of kFaceStride in one
// buffer (a dynamic offset's alignment); so do the sun's cascades'.
constexpr uint64_t kFaceStride = 256;
static_assert(sizeof(FaceUniforms) <= kFaceStride);

// A grass field's draws buffer: its four indirect draws, then where each of
// its three lists starts among its blades, each at a multiple of
// GRASS_LIST_START_BYTES (a uniform binding's offset alignment), for the lit
// pass (see meshGrassGrow.wgsl).
constexpr uint64_t GRASS_LIST_START_BYTES = 256;
constexpr uint64_t GRASS_DRAWS_BYTES = 4 * GRASS_LIST_START_BYTES;
// The most levels of the farthest depths over the screen's blocks that grass
// tiles are tested against (see ensureGrassCulling()).
constexpr uint32_t GRASS_CULLING_LEVELS = 6;
// Their format: the depths' bits (an R32Float isn't drawn into everywhere).
constexpr WGPUTextureFormat GRASS_CULLING_FORMAT = WGPUTextureFormat_R32Uint;

// A physical sky's textures: the sky (octahedral, the whole sphere), its
// reflections (mip 0 sharp, each next rougher, to roughness 1 at the last)
// and the BRDF table; all half floats.
constexpr WGPUTextureFormat SKY_FORMAT = WGPUTextureFormat_RGBA16Float;
constexpr uint32_t SKY_SIZE = 256;
constexpr uint32_t SKY_REFLECTION_SIZE = 128;
constexpr uint32_t SKY_REFLECTION_MIPS = 5;
constexpr int BRDF_TABLE_SIZE = 32;
// The grid of lit air near the camera (airVolume.wgsl): its cells across and
// down the picture and away from the camera, how many a workgroup finds, and
// how much of the last frame's light each keeps (they smooth over about ten).
constexpr WGPUExtent3D AIR_GRID = {160, 90, 64};
constexpr WGPUTextureFormat AIR_FORMAT = WGPUTextureFormat_RGBA16Float;
constexpr uint32_t AIR_LIGHT_WORKGROUP = 4;
constexpr uint32_t AIR_GATHER_WORKGROUP = 8;
constexpr float AIR_KEPT = 0.9f;
constexpr uint32_t AIR_JITTERS = 16;
// Samples each reflection mip's texels take of the sky (rougher: more).
constexpr std::array<float, SKY_REFLECTION_MIPS> SKY_REFLECTION_SAMPLES =
    {1.0f, 64.0f, 128.0f, 256.0f, 256.0f};

static_assert(sizeof(MeshVertex) == 44,
              "vertex layout below assumes 11 floats");
static_assert(sizeof(MeshInstance) == 112,
              "instance layout below assumes mat4 + vec4 + vec4 + vec4");
static_assert(sizeof(SkinWeights) == 24,
              "skinning.wgsl reads a vertex's weights as 6 words");

// Skinning's dispatches: each one's uniforms at a multiple of this (a dynamic
// offset's alignment), a vertex a thread, this many a workgroup.
constexpr uint64_t SKIN_UNIFORM_STRIDE = 256;
constexpr uint32_t SKIN_WORKGROUP = 64;

// `Skinning` in skinning.wgsl.
struct SkinningUniforms
{
  uint32_t vertexCount = 0;
  uint32_t paletteOffset = 0; // its first matrix among the palettes
  uint32_t joints = 0;
  uint32_t pad = 0;
};

// The i-th (from 1) number of Halton's sequence in `base`, 0..1: evenly spread,
// however many are taken.
float halton(uint32_t i, uint32_t base)
{
  float f = 1.0f;
  float r = 0.0f;

  for (; i > 0; i /= base)
  {
    f /= static_cast<float>(base);
    r += f * static_cast<float>(i % base);
  }

  return r;
}

// A grid of air's texture (see AIR_GRID), written by a compute pass and read by
// what's drawn after.
wgpu::TextureView
makeAirTexture(WGPUDevice device, WGPUExtent3D size, wgpu::Texture& texture)
{
  WGPUTextureDescriptor desc = {};
  desc.usage =
      WGPUTextureUsage_StorageBinding | WGPUTextureUsage_TextureBinding;
  desc.dimension = WGPUTextureDimension_3D;
  desc.size = size;
  desc.format = AIR_FORMAT;
  desc.mipLevelCount = 1;
  desc.sampleCount = 1;
  texture.reset(wgpuDeviceCreateTexture(device, &desc));
  return wgpu::TextureView(wgpuTextureCreateView(texture.get(), nullptr));
}

// The mesh names a switch lists, comma separated, each a glob (globMatch():
// "crate*" for every name it begins).
std::vector<std::string> meshPatterns(const char* list)
{
  std::vector<std::string> patterns;
  std::string_view rest = list ? list : "";

  while (!rest.empty())
  {
    const std::size_t comma = rest.find(',');
    std::string_view item = rest.substr(0, comma);
    rest = comma == std::string_view::npos ? std::string_view()
                                           : rest.substr(comma + 1);

    while (!item.empty() && item.front() == ' ')
      item.remove_prefix(1);

    while (!item.empty() && item.back() == ' ')
      item.remove_suffix(1);

    if (!item.empty())
      patterns.emplace_back(item);
  }

  return patterns;
}

// Whether a mesh's name matches one of meshPatterns()'s.
bool meshNamed(const std::vector<std::string>& patterns, std::string_view name)
{
  return std::any_of(patterns.begin(),
                     patterns.end(),
                     [&](const std::string& pattern)
                     { return globMatch(name, pattern); });
}

// A mesh's own GPU timing row in the lit pass: "lit: <name> (<triangles>)",
// the triangles in thousands from 1000 ("lit: crate (12k tris)").
const char* litLabel(const std::string& name, uint32_t triangles)
{
  const std::string count = triangles < 1000
                                ? std::to_string(triangles) + " tris"
                                : std::to_string(triangles / 1000) + "k tris";
  return profiling::label(
      "lit: ",
      (name.empty() ? std::string("unnamed") : name) + " (" + count + ")");
}

// Another reference to a buffer (released with it): a skinned copy shares its
// original's.
wgpu::Buffer sharedBuffer(const wgpu::Buffer& buffer)
{
  if (buffer)
    wgpuBufferAddRef(buffer.get());

  return wgpu::Buffer(buffer.get());
}

// Errors raised between a ValidationScope's construction and end(): how
// WebGPU reports a shader or pipeline that doesn't build. The answer is known
// at end() on every backend, so what doesn't build is never drawn with.
class ValidationScope
{
public:
  explicit ValidationScope(const WebGpuContext& context) : m_context(context)
  {
    context.beginValidation();
  }

  /** The first error's message; nothing if there was none. */
  std::optional<std::string> end() { return m_context.endValidation(); }

private:
  const WebGpuContext& m_context;
};

// A material graph's group 1: its parameters, then each texture and its
// sampler.
wgpu::BindGroupLayout graphMaterialLayout(WGPUDevice device,
                                          std::size_t textureCount)
{
  std::vector<WGPUBindGroupLayoutEntry> entries;
  entries.push_back(
      wgpu::storageEntry(0,
                         WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                         WGPUBufferBindingType_Uniform));

  for (std::size_t i = 0; i < textureCount; ++i)
  {
    WGPUBindGroupLayoutEntry texture = {};
    texture.binding = static_cast<uint32_t>(1 + 2 * i);
    texture.visibility = WGPUShaderStage_Fragment;
    texture.texture.sampleType = WGPUTextureSampleType_Float;
    texture.texture.viewDimension = WGPUTextureViewDimension_2D;
    entries.push_back(texture);
    WGPUBindGroupLayoutEntry sampler = {};
    sampler.binding = static_cast<uint32_t>(2 + 2 * i);
    sampler.visibility = WGPUShaderStage_Fragment;
    sampler.sampler.type = WGPUSamplerBindingType_Filtering;
    entries.push_back(sampler);
  }

  WGPUBindGroupLayoutDescriptor desc = {};
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  return wgpu::BindGroupLayout(wgpuDeviceCreateBindGroupLayout(device, &desc));
}

wgpu::Buffer makeBuffer(WGPUDevice device, uint64_t size, WGPUBufferUsage usage)
{
  return wgpu::Buffer(wgpu::makeBuffer(device, size, usage));
}

// A vertex attribute, by field name: newer webgpu.h (the browser's) puts a
// nextInChain first, so a braced list wouldn't line up.
WGPUVertexAttribute
attribute(WGPUVertexFormat format, uint64_t offset, uint32_t location)
{
  WGPUVertexAttribute a = {};
  a.format = format;
  a.offset = offset;
  a.shaderLocation = location;
  return a;
}

// `Puddles` in puddles.wgsl: a terrain's puddle pass's settings.
// window: its corner (world XY), texel and texels across; ground: the
// mesh's under it, the same; shape: the most a hollow holds, the radius
// (texels), the micro relief and its size; deform: pressed in (0/1), its
// texel and its windows' texels, then kPuddleDepthRange; its windows' first
// texels; and rate: what the fill rate covers (its corner, 1 / its size).
struct PuddleUniforms
{
  glm::vec4 window;
  glm::vec4 ground;
  glm::vec4 shape;
  glm::vec4 deform;
  std::array<glm::ivec4, GroundMarks::LEVELS> deformFrom;
  glm::vec4 rate;
};
static_assert(sizeof(PuddleUniforms) == 80 + 16 * GroundMarks::LEVELS,
              "PuddleUniforms must match puddles.wgsl");

// The two vertex buffers every mesh pipeline reads: per-vertex mesh data and
// per-instance model matrix, tint, UV rectangle and emission.
struct MeshVertexLayouts
{
  std::array<WGPUVertexAttribute, 4> vertexAttributes{
      attribute(WGPUVertexFormat_Float32x3, offsetof(MeshVertex, position), 0),
      attribute(WGPUVertexFormat_Float32x3, offsetof(MeshVertex, normal), 1),
      attribute(WGPUVertexFormat_Float32x3, offsetof(MeshVertex, color), 2),
      attribute(WGPUVertexFormat_Float32x2, offsetof(MeshVertex, uv), 8),
  };
  std::array<WGPUVertexAttribute, 7> instanceAttributes{
      attribute(WGPUVertexFormat_Float32x4,
                offsetof(MeshInstance, model) + 0,
                3),
      attribute(WGPUVertexFormat_Float32x4,
                offsetof(MeshInstance, model) + 16,
                4),
      attribute(WGPUVertexFormat_Float32x4,
                offsetof(MeshInstance, model) + 32,
                5),
      attribute(WGPUVertexFormat_Float32x4,
                offsetof(MeshInstance, model) + 48,
                6),
      attribute(WGPUVertexFormat_Float32x4, offsetof(MeshInstance, tint), 7),
      attribute(WGPUVertexFormat_Float32x4, offsetof(MeshInstance, uvRect), 9),
      attribute(WGPUVertexFormat_Float32x4,
                offsetof(MeshInstance, emission),
                10),
  };
  std::array<WGPUVertexBufferLayout, 2> buffers{};

  MeshVertexLayouts()
  {
    buffers[0].stepMode = WGPUVertexStepMode_Vertex;
    buffers[0].arrayStride = sizeof(MeshVertex);
    buffers[0].attributeCount = vertexAttributes.size();
    buffers[0].attributes = vertexAttributes.data();

    buffers[1].stepMode = WGPUVertexStepMode_Instance;
    buffers[1].arrayStride = sizeof(MeshInstance);
    buffers[1].attributeCount = instanceAttributes.size();
    buffers[1].attributes = instanceAttributes.data();
  }

  MeshVertexLayouts(const MeshVertexLayouts&) = delete;
  MeshVertexLayouts& operator=(const MeshVertexLayouts&) = delete;
};

WGPUDepthStencilState depthState(bool write, WGPUCompareFunction compare)
{
  WGPUDepthStencilState depth = {};
  depth.format = DEPTH_FORMAT;
  depth.depthWriteEnabled =
      write ? WGPUOptionalBool_True : WGPUOptionalBool_False;
  depth.depthCompare = compare;
  depth.stencilFront.compare = WGPUCompareFunction_Always;
  depth.stencilFront.failOp = WGPUStencilOperation_Keep;
  depth.stencilFront.depthFailOp = WGPUStencilOperation_Keep;
  depth.stencilFront.passOp = WGPUStencilOperation_Keep;
  depth.stencilBack = depth.stencilFront;
  return depth;
}

wgpu::TextureView makeDepthTexture(WGPUDevice device,
                                   glm::ivec2 size,
                                   WGPUTextureUsage usage,
                                   wgpu::Texture& outTexture,
                                   uint32_t samples = 1)
{
  WGPUTextureDescriptor desc = {};
  desc.usage = usage;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
  desc.format = DEPTH_FORMAT;
  desc.mipLevelCount = 1;
  desc.sampleCount = samples;
  outTexture.reset(wgpuDeviceCreateTexture(device, &desc));
  return wgpu::TextureView(wgpuTextureCreateView(outTexture.get(), nullptr));
}

// Rain's overhead map's heights (see m_rainHeights): drawn to, and read
// texel by texel. Each a float's bits (0: nothing drawn there), as OpenGL
// can't draw to a 32-bit float target and half floats are too coarse that
// far from 0.
wgpu::TextureView
makeRainHeights(WGPUDevice device, glm::ivec2 size, wgpu::Texture& outTexture)
{
  WGPUTextureDescriptor desc = {};
  desc.usage =
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
  desc.format = WGPUTextureFormat_R32Uint;
  desc.mipLevelCount = 1;
  desc.sampleCount = 1;
  outTexture.reset(wgpuDeviceCreateTexture(device, &desc));
  return wgpu::TextureView(wgpuTextureCreateView(outTexture.get(), nullptr));
}

void endPass(WGPURenderPassEncoder pass)
{
  wgpuRenderPassEncoderEnd(pass);
  wgpuRenderPassEncoderRelease(pass);
}

uint32_t mipLevels(uint32_t width, uint32_t height)
{
  uint32_t levels = 1;

  for (uint32_t size = std::max(width, height); size > 1; size /= 2)
    ++levels;

  return levels;
}

// The next mip level down: each texel the average of (up to) four. Averaged in
// sRGB rather than linear light; close enough for albedo.
std::vector<uint8_t> halve(const std::vector<uint8_t>& rgba,
                           uint32_t width,
                           uint32_t height,
                           uint32_t& outWidth,
                           uint32_t& outHeight)
{
  outWidth = std::max(width / 2, 1u);
  outHeight = std::max(height / 2, 1u);
  std::vector<uint8_t> out(std::size_t(outWidth) * outHeight * 4);

  for (uint32_t y = 0; y < outHeight; ++y)
    for (uint32_t x = 0; x < outWidth; ++x)
      for (uint32_t c = 0; c < 4; ++c)
      {
        const uint32_t x0 = std::min(x * 2, width - 1),
                       x1 = std::min(x * 2 + 1, width - 1);
        const uint32_t y0 = std::min(y * 2, height - 1),
                       y1 = std::min(y * 2 + 1, height - 1);
        const auto at = [&](uint32_t px, uint32_t py)
        { return rgba[(std::size_t(py) * width + px) * 4 + c]; };
        out[(std::size_t(y) * outWidth + x) * 4 + c] = static_cast<uint8_t>(
            (at(x0, y0) + at(x1, y0) + at(x0, y1) + at(x1, y1) + 2) / 4);
      }

  return out;
}

void writeLevel(WGPUQueue queue,
                WGPUTexture texture,
                uint32_t level,
                const std::vector<uint8_t>& rgba,
                uint32_t width,
                uint32_t height)
{
  WGPUTexelCopyTextureInfo destination = {};
  destination.texture = texture;
  destination.mipLevel = level;
  destination.aspect = WGPUTextureAspect_All;
  WGPUTexelCopyBufferLayout layout = {};
  layout.bytesPerRow = width * 4;
  layout.rowsPerImage = height;
  const WGPUExtent3D size = {width, height, 1};
  wgpuQueueWriteTexture(
      queue, &destination, rgba.data(), rgba.size(), &layout, &size);
}

} // namespace

WebGpuRenderer::WebGpuRenderer(WebGpuContext& context,
                               uint32_t shadowMapResolution)
    : m_context(context), m_shadowResolution(std::max(shadowMapResolution, 1u))
{
}

WebGpuRenderer::~WebGpuRenderer()
{
  // A readback still mapping calls back into its timing later: left be.
  if (m_timing)
    for (const GpuTiming::Slot& slot : m_timing->slots)
      if (slot.state == GpuTiming::Readback::Mapping)
      {
        static_cast<void>(m_timing.release());
        break;
      }
}

bool WebGpuRenderer::initialize()
{
  // wgpu's OpenGL fallback (for machines without Vulkan, D3D12 or Metal)
  // can't resolve multisampled HDR targets or compare against cube shadow
  // maps: there, edges aren't smoothed and point lights cast no shadows.
  // Elsewhere, for measuring, SFS_SCENE_SAMPLES may ask for fewer samples:
  // at 1, temporal anti-aliasing smooths the edges instead.
  const uint32_t asked = m_context.sceneSamples();
  m_sampleCount = m_context.onOpenGL() ? 1 : SCENE_SAMPLES_MOST;

  if (asked > 0 && m_context.onOpenGL())
    LOG_WARN("SFS_SCENE_SAMPLES ignored: on OpenGL the lit pass draws one "
             "sample a pixel");
  else if (asked > 0 && !sampleCountWorks(asked))
    LOG_WARN("SFS_SCENE_SAMPLES=" + std::to_string(asked) +
             " ignored: this device can't draw the scene's formats with that "
             "many samples");
  else if (asked > 0)
  {
    m_sampleCount = asked;
    m_taaForced = asked == 1;
    LOG_INFO("Drawing the lit pass with " + std::to_string(asked) +
             " sample(s) a pixel" +
             (m_taaForced ? ", temporal anti-aliasing on" : "") +
             " (SFS_SCENE_SAMPLES)");
  }

  m_capabilities.antiAliasing = m_sampleCount > 1;
  m_rainMapExcluded =
      meshPatterns(debugFeatures::environment("SFS_RAIN_MAP_EXCLUDE"));
  m_farCascadesExcluded =
      meshPatterns(debugFeatures::environment("SFS_FAR_CASCADES_EXCLUDE"));

  if (!m_rainMapExcluded.empty())
    LOG_INFO("Leaving meshes out of the rain map (SFS_RAIN_MAP_EXCLUDE)");

  if (!m_farCascadesExcluded.empty())
    LOG_INFO("Leaving meshes out of the far sun cascades "
             "(SFS_FAR_CASCADES_EXCLUDE)");

  m_capabilities.pointLightShadows = !m_context.onOpenGL();
  // Cascades share one atlas, twice the map's size across: only where the
  // device can make one that big (else the one map, as ever).
  m_capabilities.sunShadowCascades =
      m_shadowResolution * 2 <= m_context.maxTextureSize() ? kMaxShadowCascades
                                                           : 1;
  m_frameUniforms =
      makeBuffer(m_context.device(),
                 sizeof(FrameUniforms),
                 WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  m_cascadeUniforms =
      makeBuffer(m_context.device(),
                 kFaceStride * (kMaxShadowCascades + 1),
                 WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  createShadowMap();
  // Counting grass's work, if asked to (natively: it counts from the
  // blades' fragments).
#ifndef __EMSCRIPTEN__
  if (debugFeatures::flag("SFS_GRASS_STATS"))
  {
    m_grassStats = std::make_unique<GrassStats>();
    // (A pixel's worth until the first frame says how many.)
    m_grassStats->fragments =
        makeBuffer(m_context.device(),
                   sizeof(uint32_t),
                   WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc |
                       WGPUBufferUsage_CopyDst);
    m_grassStats->size = glm::ivec2(1);
    m_grassStats->pixels =
        std::atoi(debugFeatures::environment("SFS_GRASS_STATS")) >= 2;
    // The device's own counts of what the blades' draws shade.
    const auto statistics =
        static_cast<WGPUFeatureName>(WGPUNativeFeature_PipelineStatisticsQuery);

    if (wgpuDeviceHasFeature(m_context.device(), statistics))
    {
      static constexpr std::array<WGPUPipelineStatisticName, kGrassStatistics>
          COUNTED = {WGPUPipelineStatisticName_VertexShaderInvocations,
                     WGPUPipelineStatisticName_ClipperPrimitivesOut,
                     WGPUPipelineStatisticName_FragmentShaderInvocations};
      WGPUQuerySetDescriptorExtras extras = {};
      extras.chain.sType =
          static_cast<WGPUSType>(WGPUSType_QuerySetDescriptorExtras);
      extras.pipelineStatistics = COUNTED.data();
      extras.pipelineStatisticCount = COUNTED.size();
      WGPUQuerySetDescriptor queries = {};
      queries.nextInChain = &extras.chain;
      queries.type =
          static_cast<WGPUQueryType>(WGPUNativeQueryType_PipelineStatistics);
      queries.count = kGrassQueries;
      m_grassStats->queries.reset(
          wgpuDeviceCreateQuerySet(m_context.device(), &queries));
      m_grassStats->resolved =
          makeBuffer(m_context.device(),
                     kGrassQueries * kGrassStatistics * sizeof(uint64_t),
                     WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
    }

    LOG_INFO(std::string("Counting grass's blades (SFS_GRASS_STATS)") +
             (m_grassStats->queries ? ", the work they cost" : "") +
             (m_grassStats->pixels ? ", each pixel's fragments" : ""));
  }
#endif
  m_grassCounters =
      makeBuffer(m_context.device(),
                 kGrassCounters * sizeof(uint32_t),
                 WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc |
                     WGPUBufferUsage_CopyDst);
  m_grassUncached = debugFeatures::flag("SFS_GRASS_UNCACHED");
  m_grassUnculled = debugFeatures::flag("SFS_GRASS_UNCULLED");

  if (m_grassUnculled)
    LOG_INFO("Growing grass hidden behind what's drawn opaque too "
             "(SFS_GRASS_UNCULLED)");

  m_grassTilesShown = debugFeatures::flag("SFS_GRASS_TILES");
  m_grassGroundOnly = debugFeatures::flag("SFS_GRASS_GROUND_ONLY");

  if (m_grassGroundOnly)
    LOG_INFO("Drawing grass's ground but not its blades "
             "(SFS_GRASS_GROUND_ONLY)");

  // Grass blades' depth pre-pass, off unless asked for: measured it costs
  // more (placing the blades again) than it saves in shading them
  // (SFS_GRASS_PREPASS=<lists 1-3>, or "alternate": on and off two frames
  // each, for comparing screenshots).
  m_grassPrepass = 0;

  if (const char* prepass = debugFeatures::environment("SFS_GRASS_PREPASS"))
  {
    const bool alternate = std::string(prepass) == "alternate";
    m_grassPrepass = alternate ? -1 : 1;

    if (!alternate)
      m_grassPrepassLists = std::clamp(std::atoi(prepass), 1, 3);

    LOG_INFO("Drawing grass blades' depth first, over their nearest " +
             std::to_string(m_grassPrepassLists) + " list(s)" +
             (alternate ? ", two frames on and two off" : "") +
             " (SFS_GRASS_PREPASS)");
  }

  if (m_grassUncached || m_grassTilesShown)
    LOG_INFO(m_grassUncached
                 ? "Growing all grass every frame (SFS_GRASS_UNCACHED)"
                 : "Tinting grass tiles as they're built (SFS_GRASS_TILES): "
                   "blue as they're needed, magenta for an edit");

  if (!createTextureResources() || !createPipelines())
  {
    LOG_ERROR("WebGpuRenderer: failed to build render pipelines");
    return false;
  }

  createSkinningPipeline();

  // A development override of the render scale (SFS_RENDER_SCALE=0.5).
  if (const char* scale = debugFeatures::environment("SFS_RENDER_SCALE"))
  {
    m_forcedRenderScale = std::clamp(static_cast<float>(std::atof(scale)),
                                     LEAST_RENDER_SCALE,
                                     MOST_RENDER_SCALE);
    LOG_INFO("Drawing the scene at " + std::to_string(*m_forcedRenderScale) +
             " of the output's resolution (SFS_RENDER_SCALE)");
  }

  // Timing the passes, if asked to (and the device can); once the profiler's
  // on, too (readTiming()).
  if (debugFeatures::flag("SFS_GPU_TIMING"))
    startTiming(true);

  return true;
}

bool WebGpuRenderer::nextTimedPass()
{
  if (!m_timing || m_timing->used >= kTimedPasses)
    return false;

  m_timing->nested[m_timing->used] = false;
  m_timing->labels[m_timing->used++] = m_passLabel;
  return true;
}

void WebGpuRenderer::beginTimedSpan(WGPURenderPassEncoder pass,
                                    const char* label)
{
  endTimedSpan(pass);
#ifndef __EMSCRIPTEN__
  if (!m_timing || !m_context.hasPassTimestamps())
    return;
  const char* passLabel = m_passLabel;
  m_passLabel = label;
  const bool timed = nextTimedPass();
  m_passLabel = passLabel;
  if (!timed)
    return;
  const uint32_t span = m_timing->used - 1;
  m_timing->nested[span] = true;
  m_timing->openSpan = static_cast<int>(span);
  wgpuRenderPassEncoderWriteTimestamp(pass, m_timing->queries.get(), 2 * span);
#else
  static_cast<void>(label);
#endif
}

void WebGpuRenderer::endTimedSpan(WGPURenderPassEncoder pass)
{
#ifndef __EMSCRIPTEN__
  if (!m_timing || m_timing->openSpan < 0)
    return;
  wgpuRenderPassEncoderWriteTimestamp(
      pass, m_timing->queries.get(), 2 * uint32_t(m_timing->openSpan) + 1);
  m_timing->openSpan = -1;
#else
  static_cast<void>(pass);
#endif
}

const WGPUPassTimestampWrites* WebGpuRenderer::timedRenderPass()
{
  if (!nextTimedPass())
    return nullptr;

  const uint32_t pass = m_timing->used - 1;
  // (By name: the type has a field before them.)
  m_timing->renderWrites = {};
  m_timing->renderWrites.querySet = m_timing->queries.get();
  m_timing->renderWrites.beginningOfPassWriteIndex = 2 * pass;
  m_timing->renderWrites.endOfPassWriteIndex = 2 * pass + 1;
  return &m_timing->renderWrites;
}

const WGPUPassTimestampWrites* WebGpuRenderer::timedComputePass()
{
  if (!nextTimedPass())
    return nullptr;

  const uint32_t pass = m_timing->used - 1;
  // (By name: the type has a field before them.)
  m_timing->computeWrites = {};
  m_timing->computeWrites.querySet = m_timing->queries.get();
  m_timing->computeWrites.beginningOfPassWriteIndex = 2 * pass;
  m_timing->computeWrites.endOfPassWriteIndex = 2 * pass + 1;
  return &m_timing->computeWrites;
}

void WebGpuRenderer::readTiming()
{
  // The profiler switched on since: the GPU timed for it from now on.
  if (!m_timing)
  {
    if (!m_timingTried && profiling::active())
      startTiming(false);

    return;
  }

  GpuTiming& timing = *m_timing;
  timing.used = 0;
  using Readback = GpuTiming::Readback;

  for (GpuTiming::Slot& slot : timing.slots)
  {
    if (slot.state == Readback::Mapped)
    {
      readTimingSlot(slot);
      continue;
    }

    if (slot.state != Readback::Copied)
      continue;

    // Submitted with an earlier frame by now: read it back when it's done.
    slot.state = Readback::Mapping;
    WGPUBufferMapCallbackInfo callback = {};
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.callback =
        [](WGPUMapAsyncStatus status, WGPUStringView, void* state, void*)
    {
      *static_cast<Readback*>(state) = status == WGPUMapAsyncStatus_Success
                                           ? Readback::Mapped
                                           : Readback::Idle;
    };
    callback.userdata1 = &slot.state;
    wgpuBufferMapAsync(slot.readback.get(),
                       WGPUMapMode_Read,
                       0,
                       2 * kTimedPasses * sizeof(uint64_t),
                       callback);
  }
}

void WebGpuRenderer::readTimingSlot(GpuTiming::Slot& slot)
{
  GpuTiming& timing = *m_timing;
  const auto* stamps =
      static_cast<const uint64_t*>(wgpuBufferGetConstMappedRange(
          slot.readback.get(), 0, 2 * kTimedPasses * sizeof(uint64_t)));
  uint64_t first = UINT64_MAX, last = 0;
  // Each label's passes add up; each label counts once a frame.
  std::vector<bool> seen(timing.rows.size() + slot.count, false);

  for (uint32_t pass = 0; stamps && pass < slot.count; ++pass)
  {
    const uint64_t begin = stamps[2 * pass], end = stamps[2 * pass + 1];

    if (end < begin || begin == 0)
      continue;

    first = std::min(first, begin);
    last = std::max(last, end);
    const char* label = slot.labels[pass];

    // Its profiler name: "gpu time/<label>", made the first time.
    auto name = std::find_if(timing.names.begin(),
                             timing.names.end(),
                             [&](const GpuTiming::Name& n)
                             { return n.label == label; });

    if (name == timing.names.end())
    {
      timing.names.push_back(
          {label, profiling::marker(profiling::label("gpu time/", label)), 0});
      name = timing.names.end() - 1;
    }

    name->nanos += static_cast<int64_t>(end - begin);

    if (!timing.logs)
      continue;

    auto row =
        std::find_if(timing.rows.begin(),
                     timing.rows.end(),
                     [&](const GpuTiming::Row& r) { return r.label == label; });

    if (row == timing.rows.end())
    {
      timing.rows.push_back({label, 0.0, 0, slot.nested[pass]});
      row = timing.rows.end() - 1;
    }

    row->total += double(end - begin) * 1e-6;
    const std::size_t index = std::size_t(row - timing.rows.begin());

    if (index >= seen.size())
      seen.resize(index + 1, false);

    if (!seen[index])
    {
      seen[index] = true;
      row->frames += 1;
    }
  }

  wgpuBufferUnmap(slot.readback.get());
  slot.state = GpuTiming::Readback::Idle;

  // The frame's into the profiler: each label's passes, and its span.
  for (GpuTiming::Name& name : timing.names)
  {
    if (name.nanos > 0)
      profiling::addTime(name.marker, name.nanos);

    name.nanos = 0;
  }

  if (last > first)
  {
    if (!timing.frameMarker)
      timing.frameMarker = profiling::marker("gpu time/frame");

    profiling::addTime(timing.frameMarker, static_cast<int64_t>(last - first));
    timing.span += double(last - first) * 1e-6;
  }

  if (!timing.logs)
    return;

  // Every so often, the averages (milliseconds a frame read back, over all
  // of them: a pass that runs now and then counts as its share), and in how
  // many of those frames each ran when not all.
  if (++timing.readbacks >= 100)
  {
    const double frames = timing.readbacks;
    double sum = 0.0;

    for (const GpuTiming::Row& row : timing.rows)
      if (!row.nested)
        sum += row.total;

    char part[96];
    std::snprintf(part,
                  sizeof(part),
                  "GPU ms/frame: span %.3f, passes %.3f |",
                  timing.span / frames,
                  sum / frames);
    std::string line = part;

    for (const GpuTiming::Row& row : timing.rows)
    {
      if (row.frames == timing.readbacks)
        std::snprintf(part,
                      sizeof(part),
                      " %s %.3f;",
                      row.label.c_str(),
                      row.total / frames);
      else
        std::snprintf(part,
                      sizeof(part),
                      " %s %.3f (%u/%u);",
                      row.label.c_str(),
                      row.total / frames,
                      row.frames,
                      timing.readbacks);

      line += part;
    }

    LOG_INFO(line);
    timing.rows.clear();
    timing.span = 0.0;
    timing.readbacks = 0;
  }
}

void WebGpuRenderer::copyTiming()
{
  if (!m_timing || !m_encoder)
    return;

  GpuTiming& timing = *m_timing;
  GpuTiming::Slot& slot = timing.slots[timing.nextSlot];

  // (Every slot still on its way back: this frame goes unmeasured.)
  if (slot.state != GpuTiming::Readback::Idle || timing.used == 0)
    return;

  // Only the passes that ran this frame (each wrote both its timestamps):
  // resolving one that wasn't written can stall the GPU (Vulkan waits for
  // it).
  const uint64_t bytes = 2 * uint64_t(timing.used) * sizeof(uint64_t);
  wgpuCommandEncoderResolveQuerySet(m_encoder,
                                    timing.queries.get(),
                                    0,
                                    2 * timing.used,
                                    timing.resolved.get(),
                                    0);
  wgpuCommandEncoderCopyBufferToBuffer(
      m_encoder, timing.resolved.get(), 0, slot.readback.get(), 0, bytes);
  slot.labels = timing.labels;
  slot.nested = timing.nested;
  slot.count = timing.used;
  slot.state = GpuTiming::Readback::Copied;
  timing.nextSlot = (timing.nextSlot + 1) % kTimingSlots;
}

void WebGpuRenderer::startTiming(bool logs)
{
  m_timingTried = true;

  if (!m_context.hasTimestamps())
    return;

  auto timing = std::make_unique<GpuTiming>();
  timing->logs = logs;
  WGPUQuerySetDescriptor queries = {};
  queries.type = WGPUQueryType_Timestamp;
  queries.count = 2 * kTimedPasses;
  timing->queries.reset(wgpuDeviceCreateQuerySet(m_context.device(), &queries));
  const uint64_t bytes = 2 * kTimedPasses * sizeof(uint64_t);
  timing->resolved =
      makeBuffer(m_context.device(),
                 bytes,
                 WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc);
  bool made = timing->queries && timing->resolved;

  for (GpuTiming::Slot& slot : timing->slots)
  {
    slot.readback =
        makeBuffer(m_context.device(),
                   bytes,
                   WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    made = made && slot.readback;
  }

  if (!made)
    return;

  m_timing = std::move(timing);
  LOG_INFO(logs ? "Timing the GPU's passes (SFS_GPU_TIMING)"
                : "Timing the GPU's passes for the profiler");
}

void WebGpuRenderer::beginGrassStats()
{
  if (!m_grassStats || !m_encoder)
    return;

  GrassStats& stats = *m_grassStats;

  // A count for each of the lit pass's pixels (its draws' bindings made
  // again when it's resized), all from nothing this frame.
  if (stats.size != m_sceneSize && stats.pixels)
  {
    stats.size = m_sceneSize;
    stats.fragments =
        makeBuffer(m_context.device(),
                   uint64_t(std::max(m_sceneSize.x, 1)) *
                       uint64_t(std::max(m_sceneSize.y, 1)) * sizeof(uint32_t),
                   WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc |
                       WGPUBufferUsage_CopyDst);

    for (std::optional<GpuGrass>& grass : m_grass)
      if (grass)
        rebuildGrassBindings(*grass);
  }

  wgpuCommandEncoderClearBuffer(
      m_encoder, m_grassCounters.get(), 0, WGPU_WHOLE_SIZE);

  if (stats.pixels)
    wgpuCommandEncoderClearBuffer(
        m_encoder, stats.fragments.get(), 0, WGPU_WHOLE_SIZE);

  stats.queried = 0;
}

void WebGpuRenderer::copyGrassStats()
{
  if (!m_grassStats || !m_encoder || !m_grassStats->fragments)
    return;

  GrassStats& stats = *m_grassStats;

  if (stats.state != GrassStats::Readback::Idle)
    return;

  // The counters, the device's counts (each field's), each pixel's.
  const uint64_t counters = kGrassCounters * sizeof(uint32_t);
  const uint64_t statistics =
      kGrassQueries * kGrassStatistics * sizeof(uint64_t);
  const uint64_t pixels =
      stats.pixels
          ? uint64_t(stats.size.x) * uint64_t(stats.size.y) * sizeof(uint32_t)
          : 0;

  if (stats.copiedSize != stats.size || !stats.readback)
  {
    stats.readback =
        makeBuffer(m_context.device(),
                   counters + statistics + pixels,
                   WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst);
    stats.copiedSize = stats.size;
  }

  wgpuCommandEncoderCopyBufferToBuffer(
      m_encoder, m_grassCounters.get(), 0, stats.readback.get(), 0, counters);
  stats.copiedQueries = stats.queries ? stats.queried : 0;

  if (stats.copiedQueries > 0)
  {
    wgpuCommandEncoderResolveQuerySet(m_encoder,
                                      stats.queries.get(),
                                      0,
                                      stats.copiedQueries,
                                      stats.resolved.get(),
                                      0);
    wgpuCommandEncoderCopyBufferToBuffer(
        m_encoder,
        stats.resolved.get(),
        0,
        stats.readback.get(),
        counters,
        stats.copiedQueries * kGrassStatistics * sizeof(uint64_t));
  }

  if (pixels > 0)
    wgpuCommandEncoderCopyBufferToBuffer(m_encoder,
                                         stats.fragments.get(),
                                         0,
                                         stats.readback.get(),
                                         counters + statistics,
                                         pixels);

  stats.state = GrassStats::Readback::Copied;
}

void WebGpuRenderer::readGrassStats()
{
  if (!m_grassStats)
    return;

  GrassStats& stats = *m_grassStats;
  using Readback = GrassStats::Readback;
  const uint64_t pixels =
      stats.pixels ? uint64_t(stats.copiedSize.x) * uint64_t(stats.copiedSize.y)
                   : 0;
  const uint64_t statistics =
      kGrassQueries * kGrassStatistics * sizeof(uint64_t);
  const uint64_t bytes =
      (kGrassCounters + pixels) * sizeof(uint32_t) + statistics;

  if (stats.state == Readback::Copied)
  {
    // Submitted with the last frame by now: read it back when it's done.
    stats.state = Readback::Mapping;
    WGPUBufferMapCallbackInfo callback = {};
    callback.mode = WGPUCallbackMode_AllowProcessEvents;
    callback.callback =
        [](WGPUMapAsyncStatus status, WGPUStringView, void* state, void*)
    {
      *static_cast<Readback*>(state) = status == WGPUMapAsyncStatus_Success
                                           ? Readback::Mapped
                                           : Readback::Idle;
    };
    callback.userdata1 = &stats.state;
    wgpuBufferMapAsync(
        stats.readback.get(), WGPUMapMode_Read, 0, bytes, callback);
    return;
  }

  if (stats.state != Readback::Mapped)
    return;

  if (const auto* read = static_cast<const uint32_t*>(
          wgpuBufferGetConstMappedRange(stats.readback.get(), 0, bytes)))
  {
    for (uint32_t i = 0; i < kGrassCounters; ++i)
      stats.counters[i] += read[i];

    uint64_t counted[kGrassQueries * kGrassStatistics];
    std::memcpy(counted, read + kGrassCounters, sizeof(counted));

    for (uint32_t q = 0; q < stats.copiedQueries; ++q)
      for (uint32_t i = 0; i < kGrassStatistics; ++i)
        stats.statistics[i] += double(counted[q * kGrassStatistics + i]);

    const uint32_t* const perPixel =
        read + kGrassCounters + statistics / sizeof(uint32_t);

    for (uint64_t p = 0; p < pixels; ++p)
    {
      const uint32_t shaded = perPixel[p];

      if (shaded == 0)
        continue;

      stats.fragmentsShaded += shaded;
      stats.pixelsCovered += 1.0;
      stats.overdraw[std::min(std::bit_width(shaded) - 1, 5)] += 1.0;
    }

    stats.screenPixels += double(pixels);
    ++stats.readbacks;
  }

  wgpuBufferUnmap(stats.readback.get());
  stats.state = Readback::Idle;

  // Every so often, the averages a frame read back.
  if (stats.readbacks < 60)
    return;

  const double frames = stats.readbacks;
  const auto per = [&](int i) { return stats.counters[i] / frames; };
  const double covered = std::max(stats.pixelsCovered, 1.0);
  const auto share = [&](int bucket)
  { return 100.0 * stats.overdraw[bucket] / covered; };
  // A strip of 2n + 1 vertices (n segments) is 2n - 1 triangles.
  const double triangles = per(5) * 7.0 + per(6) * 3.0 + per(7) * 1.0;
  char line[1280];
  std::snprintf(
      line,
      sizeof(line),
      "Grass a frame: cells %.0f, kept this far away %.0f, covered %.0f, "
      "tall enough %.0f, in view %.0f | drawn %.0f (fine %.0f, mid %.0f, "
      "coarse %.0f; by lattice %.0f/%.0f/%.0f/%.0f), out of room %.0f, "
      "shadow casters %.0f | triangles %.0f | shaded: vertices %.0f, "
      "triangles out %.0f, fragments %.0f (%.2f a pixel) | drawn at each "
      "pixel: fragments %.0f over %.0f pixels (%.1f%% of the screen): "
      "overdraw %.2f; pixels 1x %.1f%%, 2-3x %.1f%%, 4-7x %.1f%%, 8-15x "
      "%.1f%%, 16-31x %.1f%%, 32x+ %.1f%%",
      per(0),
      per(1),
      per(2),
      per(3),
      per(4),
      per(5) + per(6) + per(7),
      per(5),
      per(6),
      per(7),
      per(10),
      per(11),
      per(12),
      per(13),
      per(9),
      per(8),
      triangles,
      stats.statistics[0] / frames,
      stats.statistics[1] / frames,
      stats.statistics[2] / frames,
      stats.statistics[2] / frames /
          std::max(double(m_sceneSize.x) * double(m_sceneSize.y), 1.0),
      stats.fragmentsShaded / frames,
      stats.pixelsCovered / frames,
      100.0 * stats.pixelsCovered / std::max(stats.screenPixels, 1.0),
      stats.fragmentsShaded / covered,
      share(0),
      share(1),
      share(2),
      share(3),
      share(4),
      share(5));
  LOG_INFO(line);

  // Grown from tiles kept built: those, and what building them cost.
  if (stats.tileFrames > 0 && stats.tiles[2] > 0.0)
  {
    const double tileFrames = stats.tileFrames;
    const auto tiles = [&](int i) { return stats.tiles[i] / tileFrames; };
    std::snprintf(
        line,
        sizeof(line),
        "Grass tiles a frame: grown from %.0f (their blades looked at %.0f), "
        "built %.1f (cells %.0f, blades kept %.0f, out of a tile's room "
        "%.0f), kept %.0f, no room for %.1f, hidden %.1f | kept blades %.1f "
        "MB of %.1f MB",
        tiles(0),
        per(0),
        tiles(1),
        per(14),
        per(15),
        per(16),
        tiles(2),
        tiles(3),
        per(17),
        tiles(4) / 1048576.0,
        tiles(5) / 1048576.0);
    LOG_INFO(line);
  }

  stats.tiles = {};
  stats.tileFrames = 0;
  stats.readbacks = 0;
  stats.counters = {};
  stats.statistics = {};
  stats.fragmentsShaded = stats.pixelsCovered = stats.screenPixels = 0.0;
  stats.overdraw = {};
}

float WebGpuRenderer::renderScale() const
{
  return m_forcedRenderScale.value_or(m_renderScale);
}

void WebGpuRenderer::setRenderScale(float scale)
{
  m_renderScale = std::isfinite(scale)
                      ? std::clamp(scale, LEAST_RENDER_SCALE, MOST_RENDER_SCALE)
                      : 1.0f;
}

void WebGpuRenderer::setTarget(WGPUCommandEncoder encoder,
                               WGPUTextureView target,
                               glm::ivec2 size)
{
  m_encoder = encoder;
  m_target = target;
  m_viewport = size;
  // The scene's drawn at its share of that, at least a pixel each way.
  const float scale = renderScale();
  m_sceneSize = scale == 1.0f
                    ? size
                    : glm::max(glm::ivec2(glm::round(glm::vec2(size) * scale)),
                               glm::ivec2(1));
  m_acquire = nullptr;
}

void WebGpuRenderer::setLateTarget(WGPUCommandEncoder encoder,
                                   glm::ivec2 size,
                                   std::function<void()> acquire)
{
  setTarget(encoder, nullptr, size);
  m_acquire = std::move(acquire);
}

bool WebGpuRenderer::acquireTarget()
{
  if (!m_target && m_acquire)
  {
    // Out of the member first: it calls setTarget, which clears it.
    const std::function<void()> acquire = std::move(m_acquire);
    m_acquire = nullptr;
    acquire();
  }

  return m_encoder && m_target;
}

MeshHandle WebGpuRenderer::createMesh(const MeshData& mesh)
{
  if (mesh.empty())
    return {};

  const WGPUDevice device = m_context.device();
  const uint64_t vertexBytes = mesh.vertices.size() * sizeof(MeshVertex);
  const uint64_t indexBytes = mesh.indices.size() * sizeof(uint32_t);
  // A skinned mesh's vertices are read by skinning's compute pass too.
  const bool skinned = mesh.skinned() && m_skinningPipeline;

  GpuMesh gpu;
  gpu.vertices = makeBuffer(
      device,
      vertexBytes,
      WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst |
          (skinned ? WGPUBufferUsage_Storage : WGPUBufferUsage_None));
  gpu.indices = makeBuffer(
      device, indexBytes, WGPUBufferUsage_Index | WGPUBufferUsage_CopyDst);

  if (!gpu.vertices || !gpu.indices)
    return {};

  wgpuQueueWriteBuffer(m_context.queue(),
                       gpu.vertices.get(),
                       0,
                       mesh.vertices.data(),
                       vertexBytes);
  wgpuQueueWriteBuffer(
      m_context.queue(), gpu.indices.get(), 0, mesh.indices.data(), indexBytes);
  gpu.indexCount = static_cast<uint32_t>(mesh.indices.size());
  gpu.vertexCount = static_cast<uint32_t>(mesh.vertices.size());
  gpu.version = nextVersion();

  if (skinned)
  {
    const uint64_t weightBytes = mesh.skinWeights.size() * sizeof(SkinWeights);
    gpu.skinWeights = makeBuffer(
        device, weightBytes, WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);

    if (gpu.skinWeights)
    {
      wgpuQueueWriteBuffer(m_context.queue(),
                           gpu.skinWeights.get(),
                           0,
                           mesh.skinWeights.data(),
                           weightBytes);
      gpu.joints = static_cast<uint32_t>(mesh.skin->joints.size());
    }
  }

  gpu.sections = std::make_shared<std::vector<GpuSection>>();
  const Aabb bounds = mesh.bounds();
  gpu.boundsCenter = bounds.center();

  for (const MeshVertex& vertex : mesh.vertices)
    gpu.boundsRadius = std::max(
        gpu.boundsRadius, glm::distance(vertex.position, gpu.boundsCenter));

  const auto addSection = [&](uint32_t firstIndex,
                              uint32_t indexCount,
                              const MeshMaterial& material)
  {
    // Clamp to the indices there are, so a bad section can't read past them.
    const uint32_t first = std::min(firstIndex, gpu.indexCount);
    const uint32_t count = std::min(indexCount, gpu.indexCount - first);
    std::optional<GpuMaterial> gpuMaterial = makeMaterial(material);

    // Even an empty section keeps its place, so slot numbers stay the mesh's.
    if (gpuMaterial)
      gpu.sections->push_back({first, count, std::move(*gpuMaterial)});
  };

  if (mesh.sections.empty())
    addSection(0, gpu.indexCount, MeshMaterial{});

  for (const MeshSection& section : mesh.sections)
    addSection(section.firstIndex, section.indexCount, section.material);

  if (gpu.sections->size() != std::max<std::size_t>(mesh.sections.size(), 1))
    return {};

  uint32_t slot = 0;

  if (!m_freeSlots.empty())
  {
    slot = m_freeSlots.back();
    m_freeSlots.pop_back();
    m_meshes[slot] = std::move(gpu);
  }
  else
  {
    slot = static_cast<uint32_t>(m_meshes.size());

    if (slot >= kMeshSlotMask)
    {
      LOG_ERROR("Too many meshes (" + std::to_string(slot) + ")");
      return {};
    }

    m_meshes.emplace_back(std::move(gpu));
    m_meshGenerations.push_back(0);
  }

  return MeshHandle{(slot + 1) | (m_meshGenerations[slot] << kMeshSlotBits)};
}

void WebGpuRenderer::destroyMesh(MeshHandle mesh)
{
  if (!findMesh(mesh))
    return;

  const uint32_t slot = meshSlotOf(mesh);

  // Its skinned copies go with it (their handles then find nothing).
  if (!m_meshes[slot]->skin)
    for (uint32_t other = 0; other < m_meshes.size(); ++other)
      if (m_meshes[other] && m_meshes[other]->skin &&
          m_meshes[other]->skin->sourceSlot == slot)
        destroyMesh(MeshHandle{(other + 1) |
                               (m_meshGenerations[other] << kMeshSlotBits)});

  m_meshes[slot].reset();
  // Handles to it no longer match the slot.
  m_meshGenerations[slot] = (m_meshGenerations[slot] + 1) % kMeshGenerations;
  m_freeSlots.push_back(slot);
}

void WebGpuRenderer::setMeshName(MeshHandle mesh, std::string_view name)
{
  if (!findMesh(mesh))
    return;

  GpuMesh& named = *m_meshes[meshSlotOf(mesh)];
  named.name = name;
  named.litLabel = nullptr;
  named.outOfRainMap = meshNamed(m_rainMapExcluded, name);
  named.outOfFarCascades = meshNamed(m_farCascadesExcluded, name);
}

MeshHandle WebGpuRenderer::createSkinnedMesh(MeshHandle mesh)
{
  const GpuMesh* source = findMesh(mesh);

  if (!source || source->skin || !source->skinWeights || !m_skinningPipeline ||
      source->vertexCount == 0)
    return {};

  // Its own vertices, starting as the original's (as bound); the original's
  // indices and sections.
  const uint64_t vertexBytes =
      uint64_t(source->vertexCount) * sizeof(MeshVertex);
  GpuMesh gpu;
  gpu.vertices = makeBuffer(m_context.device(),
                            vertexBytes,
                            WGPUBufferUsage_Vertex | WGPUBufferUsage_Storage |
                                WGPUBufferUsage_CopyDst);

  if (!gpu.vertices)
    return {};

  gpu.indices = sharedBuffer(source->indices);
  gpu.indexCount = source->indexCount;
  gpu.vertexCount = source->vertexCount;
  gpu.joints = source->joints;
  gpu.sections = source->sections;
  gpu.boundsCenter = source->boundsCenter;
  gpu.boundsRadius = source->boundsRadius;
  gpu.version = nextVersion();
  gpu.name = source->name;
  gpu.outOfRainMap = source->outOfRainMap;
  gpu.outOfFarCascades = source->outOfFarCascades;
  gpu.skin = std::make_unique<GpuSkin>();
  GpuSkin& skin = *gpu.skin;
  skin.source = sharedBuffer(source->vertices);
  skin.weights = sharedBuffer(source->skinWeights);
  skin.vertexCount = source->vertexCount;
  skin.sourceSlot = meshSlotOf(mesh);

  std::array<WGPUBindGroupEntry, 3> entries{};
  entries[0].binding = 0;
  entries[0].buffer = skin.source.get();
  entries[0].size = vertexBytes;
  entries[1].binding = 1;
  entries[1].buffer = skin.weights.get();
  entries[1].size = uint64_t(source->vertexCount) * sizeof(SkinWeights);
  entries[2].binding = 2;
  entries[2].buffer = gpu.vertices.get();
  entries[2].size = vertexBytes;
  WGPUBindGroupDescriptor desc = {};
  desc.layout = m_skinningLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  skin.bindings.reset(wgpuDeviceCreateBindGroup(m_context.device(), &desc));

  if (!skin.bindings)
    return {};

  // As bound until it's posed: the identity for every joint.
  skin.palette.assign(gpu.joints, glm::mat4(1.0f));
  skin.dirty = true;

  uint32_t slot = 0;

  if (!m_freeSlots.empty())
  {
    slot = m_freeSlots.back();
    m_freeSlots.pop_back();
    m_meshes[slot] = std::move(gpu);
  }
  else
  {
    slot = static_cast<uint32_t>(m_meshes.size());

    if (slot >= kMeshSlotMask)
    {
      LOG_ERROR("Too many meshes (" + std::to_string(slot) + ")");
      return {};
    }

    m_meshes.emplace_back(std::move(gpu));
    m_meshGenerations.push_back(0);
  }

  return MeshHandle{(slot + 1) | (m_meshGenerations[slot] << kMeshSlotBits)};
}

void WebGpuRenderer::setSkinPose(MeshHandle skinned,
                                 std::span<const glm::mat4> palette,
                                 const Aabb& bounds)
{
  if (!findMesh(skinned))
    return;

  GpuMesh& mesh = *m_meshes[meshSlotOf(skinned)];

  if (!mesh.skin)
    return;

  GpuSkin& skin = *mesh.skin;
  // A joint the palette lacks stays as bound.
  skin.palette.assign(mesh.joints, glm::mat4(1.0f));
  std::copy_n(palette.begin(),
              std::min<std::size_t>(palette.size(), mesh.joints),
              skin.palette.begin());
  skin.dirty = true;

  if (!bounds.empty())
  {
    mesh.boundsCenter = bounds.center();
    mesh.boundsRadius = glm::length(bounds.extents());
  }
}

MaterialHandle WebGpuRenderer::createMaterial(const MeshMaterial& material)
{
  std::optional<GpuMaterial> gpu = makeMaterial(material);

  if (!gpu)
    return {};

  gpu->version = nextVersion();

  uint32_t slot = 0;

  if (!m_freeMaterialSlots.empty())
  {
    slot = m_freeMaterialSlots.back();
    m_freeMaterialSlots.pop_back();
    m_materials[slot] = std::move(gpu);
  }
  else
  {
    slot = static_cast<uint32_t>(m_materials.size());
    m_materials.push_back(std::move(gpu));
  }

  return MaterialHandle{slot + 1};
}

void WebGpuRenderer::updateMaterial(MaterialHandle handle,
                                    const MeshMaterial& material)
{
  if (!handle.valid() || handle.id > m_materials.size() ||
      !m_materials[handle.id - 1])
    return;

  std::optional<GpuMaterial> gpu =
      material.terrain ? makeTerrainMaterial(material, handle.id)
                       : makeMaterial(material);

  if (material.terrain && !gpu)
    gpu = makeStandardMaterial(brokenMaterial());

  if (!gpu)
    return;

  gpu->version = nextVersion();
  m_materials[handle.id - 1] = std::move(gpu);
}

void WebGpuRenderer::rebuildTerrain(uint32_t id)
{
  if (id == 0 || id > m_materials.size() || !m_materials[id - 1])
    return;

  const std::shared_ptr<const TerrainMaterial> terrain =
      m_materials[id - 1]->terrain;

  if (!terrain)
    return;

  MeshMaterial material;
  material.terrain = terrain;

  if (std::optional<GpuMaterial> gpu = makeTerrainMaterial(material, id))
  {
    gpu->version = nextVersion();
    m_materials[id - 1] = std::move(gpu);
  }
}

const WebGpuRenderer::GpuDeformation*
WebGpuRenderer::deformationOf(uint32_t id) const
{
  if (const auto patch = m_patches.find(id); patch != m_patches.end())
    id = patch->second;

  const auto it = m_deformations.find(id);
  return it != m_deformations.end() ? &it->second : nullptr;
}

void WebGpuRenderer::setTerrainDeformation(
    MaterialHandle handle,
    const TerrainDeformation& deformation)
{
  if (!handle.valid() || handle.id > m_materials.size() ||
      !m_materials[handle.id - 1])
    return;

  const auto it = m_deformations.find(handle.id);

  if (deformation.empty())
  {
    if (it == m_deformations.end())
      return;

    const uint32_t patch = it->second.settings.patch.id;
    m_deformations.erase(it);
    m_patches.erase(patch);

    if (const auto puddles = m_puddles.find(handle.id);
        puddles != m_puddles.end())
      puddles->second.stale = true;

    rebuildTerrain(handle.id);
    rebuildTerrain(patch);
    return;
  }

  const bool existed = it != m_deformations.end();
  GpuDeformation& gpu = m_deformations[handle.id];
  const TerrainDeformation was = gpu.settings;
  gpu.settings = deformation;
  bool rebind = !existed || was.patch != deformation.patch;

  if (was.patch != deformation.patch)
  {
    m_patches.erase(was.patch.id);
    rebuildTerrain(was.patch.id);
  }

  if (deformation.patch.valid())
    m_patches[deformation.patch.id] = handle.id;

  const WGPUDevice device = m_context.device();
  const auto make = [&](glm::ivec2 size, WGPUTextureFormat format, int layers)
  {
    auto texture = std::make_shared<GpuTexture>();
    GpuImage image = makeImage(device, size, format, TEXEL_IMAGE, layers);
    texture->texture = std::move(image.texture);
    texture->view = std::move(image.view);
    texture->size = glm::uvec2(image.size);
    return texture;
  };
  // Its windows, a layer each: half floats, flat until written.
  const auto size = static_cast<uint32_t>(deformation.size);

  if (!gpu.map || gpu.map->size.x != size)
  {
    gpu.map = make(glm::ivec2(deformation.size),
                   WGPUTextureFormat_R16Float,
                   GroundMarks::LEVELS);
    rebind = true;
  }

  // The ground under its patch, when it's new.
  if (deformation.ground != was.ground || !gpu.ground)
  {
    const glm::ivec2 groundSize =
        glm::max(deformation.groundSize, glm::ivec2(1));

    if (!gpu.ground || glm::ivec2(gpu.ground->size) != groundSize)
    {
      gpu.ground = make(groundSize, WGPUTextureFormat_RGBA32Float, 0);
      rebind = true;
    }

    const std::size_t count = std::size_t(groundSize.x) * groundSize.y;

    if (deformation.ground && deformation.ground->size() == count)
      writeTexture(m_context.queue(),
                   gpu.ground->texture.get(),
                   glm::ivec2(0),
                   groundSize,
                   deformation.ground->data(),
                   sizeof(glm::vec4));
  }

  // Its puddles take its window's pressed ground: found again once it moves.
  if (const auto puddles = m_puddles.find(handle.id);
      puddles != m_puddles.end() &&
      (rebind || was.windows != deformation.windows))
    puddles->second.stale = true;

  if (rebind)
  {
    rebuildTerrain(handle.id);
    rebuildTerrain(deformation.patch.id);
    return;
  }

  // Only its uniforms change (the patch following the camera): point lights'
  // shadows of the ground it leaves and comes to are drawn again, and all of
  // them if the window moved (where it's flat changed).
  if (was.windows != deformation.windows || was.size != deformation.size)
    ++m_shadowsEpoch;
  else if (was.patchCenter != deformation.patchCenter ||
           was.patchHalf != deformation.patchHalf)
    for (const TerrainDeformation* patch : {&was, &deformation})
    {
      const glm::vec2 reach(patch->patchHalf + patch->texel * 4.0f);
      m_shadowGroundMoved.emplace_back(
          patch->patchCenter - reach, patch->patchCenter + reach);
    }

  writeTerrainUniforms(handle.id);
}

std::shared_ptr<WebGpuRenderer::GpuTexture> WebGpuRenderer::unmarked()
{
  if (m_unmarked)
    return m_unmarked;

  GpuImage image = makeImage(m_context.device(),
                             glm::ivec2(1),
                             WGPUTextureFormat_R16Float,
                             TEXEL_IMAGE,
                             GroundMarks::LEVELS);
  m_unmarked = std::make_shared<GpuTexture>();
  m_unmarked->texture = std::move(image.texture);
  m_unmarked->view = std::move(image.view);
  m_unmarked->size = glm::uvec2(1);
  return m_unmarked;
}

void WebGpuRenderer::writeTerrainUniforms(uint32_t ground)
{
  const auto deformation = m_deformations.find(ground);
  const auto puddles = m_puddles.find(ground);
  const uint32_t patch = deformation != m_deformations.end()
                             ? deformation->second.settings.patch.id
                             : 0;

  for (const uint32_t id : {ground, patch})
  {
    if (id == 0 || id > m_materials.size() || !m_materials[id - 1] ||
        !m_materials[id - 1]->terrain || !m_materials[id - 1]->uniforms)
      continue;

    const TerrainMaterial& terrain = *m_materials[id - 1]->terrain;
    const TerrainUniforms uniforms = terrainMaterialUniforms(
        terrain,
        puddles != m_puddles.end() ? &puddles->second.settings : nullptr,
        terrain.deformable && deformation != m_deformations.end()
            ? &deformation->second.settings
            : nullptr,
        id != ground);
    wgpuQueueWriteBuffer(m_context.queue(),
                         m_materials[id - 1]->uniforms.get(),
                         0,
                         &uniforms,
                         sizeof(uniforms));
  }
}

void WebGpuRenderer::writeTerrainDeformation(MaterialHandle handle,
                                             int level,
                                             glm::ivec2 from,
                                             std::span<const uint16_t> halves)
{
  const auto it = m_deformations.find(handle.id);
  constexpr int TILE = GroundMarks::BLOCK;

  if (it == m_deformations.end() || !it->second.map || level < 0 ||
      level >= GroundMarks::LEVELS || halves.size() < std::size_t(TILE) * TILE)
    return;

  // Where it wraps to in the window.
  const int size = it->second.settings.size;
  const glm::ivec2 at = ((from % size) + size) % size;

  if (at.x + TILE > size || at.y + TILE > size)
    return;

  writeTexture(m_context.queue(),
               it->second.map->texture.get(),
               at,
               glm::ivec2(TILE),
               halves.data(),
               sizeof(uint16_t),
               static_cast<uint32_t>(level));
  // Point lights' shadows of the ground there drawn again (a few texels more,
  // as it's smoothed).
  const float texel = GroundMarks::texelOf(level);
  m_shadowGroundMoved.emplace_back(
      glm::vec2(from - 4) * texel, glm::vec2(from + TILE + 4) * texel);
}

void WebGpuRenderer::setTerrainPuddles(MaterialHandle handle,
                                       const TerrainPuddles& puddles)
{
  if (!handle.valid() || handle.id > m_materials.size() ||
      !m_materials[handle.id - 1])
    return;

  const auto rebuild = [&]
  {
    // Made again around it (it's only a bind group and its uniforms), and
    // its patch's, which shows the same water.
    rebuildTerrain(handle.id);

    if (const auto it = m_deformations.find(handle.id);
        it != m_deformations.end())
      rebuildTerrain(it->second.settings.patch.id);
  };

  // Without the passes that find them (logged), none.
  if (puddles.empty() || !m_puddlePipelines.back())
  {
    if (m_puddles.erase(handle.id) > 0)
      rebuild();

    return;
  }

  GpuPuddles& gpu = m_puddles[handle.id];
  const TerrainPuddles was = gpu.settings;

  if (gpu.map && was == puddles)
    return;

  gpu.settings = puddles;
  gpu.stale = true; // found again this frame (findPuddles())
  const WGPUDevice device = m_context.device();
  const auto make = [](GpuImage image)
  {
    auto texture = std::make_shared<GpuTexture>();
    texture->texture = std::move(image.texture);
    texture->view = std::move(image.view);
    texture->size = glm::uvec2(image.size);
    return texture;
  };
  // Its map: written by its pass, read by the terrain.
  bool rebind = false;

  if (!gpu.map || gpu.map->size != glm::uvec2(puddles.size))
  {
    gpu.map = make(makeImage(
        device,
        glm::ivec2(puddles.size),
        WGPUTextureFormat_RGBA8Unorm,
        WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding));
    rebind = true;
  }

  // The ground under its window, when it's new.
  if (puddles.ground != was.ground || !gpu.ground)
  {
    const glm::ivec2 size(std::max(puddles.groundSize, 1));

    if (!gpu.ground || glm::ivec2(gpu.ground->size) != size)
      gpu.ground = make(makeImage(device, size, WGPUTextureFormat_RGBA32Float));

    if (puddles.ground->size() == std::size_t(size.x) * size.y)
      writeTexture(m_context.queue(),
                   gpu.ground->texture.get(),
                   glm::ivec2(0),
                   size,
                   puddles.ground->data(),
                   sizeof(glm::vec4));
  }

  // How fast they fill (data, one level: it changes in place).
  if (puddles.fillRate != was.fillRate || !gpu.fillRate)
    gpu.fillRate = uploadTexture(puddles.fillRate, false);

  if (!gpu.uniforms)
    gpu.uniforms =
        makeBuffer(device,
                   sizeof(PuddleUniforms),
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

  if (rebind)
    rebuild();
  else if (was.origin != puddles.origin || was.size != puddles.size ||
           was.texel != puddles.texel)
    writeTerrainUniforms(handle.id); // where its map lies
}

void WebGpuRenderer::destroyMaterial(MaterialHandle material)
{
  if (!material.valid() || material.id > m_materials.size() ||
      !m_materials[material.id - 1])
    return;

  m_materials[material.id - 1].reset();
  m_puddles.erase(material.id);

  if (const auto it = m_deformations.find(material.id);
      it != m_deformations.end())
  {
    m_patches.erase(it->second.settings.patch.id);
    m_deformations.erase(it);
  }

  m_patches.erase(material.id);
  m_freeMaterialSlots.push_back(material.id - 1);
}

bool WebGpuRenderer::createDecalAtlas(uint32_t size)
{
  if (!makeDecalAtlas(size))
    return false;

  rebuildLitBindings();
  return true;
}

void WebGpuRenderer::writeDecalAtlas(uint32_t page,
                                     uint32_t level,
                                     glm::uvec4 at,
                                     const TextureData& image)
{
  const GpuImage& into = page == 0 ? m_decalImages : m_decalNormals;
  const uint32_t across =
      std::max(static_cast<uint32_t>(into.size.x) >> level, 1u);

  if (!into.texture || page > 1 || level >= m_decalAtlasLevels ||
      image.width != at.z || image.height != at.w ||
      image.rgba.size() < std::size_t(image.width) * image.height * 4 ||
      at.x + at.z > across || at.y + at.w > across)
  {
    LOG_WARN("An image written to the decal atlas doesn't fit where it's "
             "put: skipped");
    return;
  }

  WGPUTexelCopyTextureInfo destination = {};
  destination.texture = into.texture.get();
  destination.mipLevel = level;
  destination.origin = {at.x, at.y, 0};
  destination.aspect = WGPUTextureAspect_All;
  WGPUTexelCopyBufferLayout layout = {};
  layout.bytesPerRow = image.width * 4;
  layout.rowsPerImage = image.height;
  const WGPUExtent3D size = {image.width, image.height, 1};
  wgpuQueueWriteTexture(m_context.queue(),
                        &destination,
                        image.rgba.data(),
                        std::size_t(image.width) * image.height * 4,
                        &layout,
                        &size);
}

uint32_t WebGpuRenderer::createStainLayer(const StainLayerSettings& settings)
{
  const uint32_t id = m_nextStainLayer++;
  GpuStainLayer& layer = m_stainLayers[id];
  layer.settings = settings;
  layer.settings.maxTiles = std::clamp(settings.maxTiles, 1, STAIN_MOST_TILES);

  if (!growStainLayer(
          id,
          layer,
          static_cast<uint32_t>(std::min(16, layer.settings.maxTiles))))
  {
    m_stainLayers.erase(id);
    return 0;
  }

  return id;
}

void WebGpuRenderer::destroyStainLayer(uint32_t id)
{
  if (m_stainLayers.erase(id) == 0)
    return;

  // Its materials draw nothing.
  for (std::optional<GpuMaterial>& material : m_materials)
    if (material && material->stainLayer == id)
    {
      MeshMaterial none;
      none.stainLayer = id;

      if (std::optional<GpuMaterial> gpu = makeStainMaterial(none))
      {
        gpu->version = nextVersion();
        material = std::move(gpu);
      }
    }
}

void WebGpuRenderer::stampStains(uint32_t id, const StainUpdate& update)
{
  const auto it = m_stainLayers.find(id);

  if (it == m_stainLayers.end() || !stainStampPipeline())
    return;

  GpuStainLayer& layer = it->second;
  const auto firstShape = static_cast<uint32_t>(layer.shapes.size());

  // Each shape's image on the GPU, and its bind group, made once.
  for (const std::shared_ptr<const TextureData>& image : update.shapes)
  {
    layer.shapes.push_back(image.get());

    if (!image || m_stainShapes.contains(image.get()))
      continue;

    GpuStainShape shape;
    shape.image = uploadTexture(image);

    if (!shape.image)
      shape.image = m_white;

    std::array<WGPUBindGroupEntry, 2> entries{};
    entries[0].binding = 0;
    entries[0].textureView = shape.image->view.get();
    entries[1].binding = 1;
    entries[1].sampler = m_clampSampler.get();
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_stainShapeLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    shape.bindings.reset(wgpuDeviceCreateBindGroup(m_context.device(), &desc));
    m_stainShapes.emplace(image.get(), std::move(shape));
  }

  layer.cleared.insert(
      layer.cleared.end(), update.cleared.begin(), update.cleared.end());

  for (StainStamp stamp : update.stamps)
  {
    if (stamp.shape >= update.shapes.size())
      continue;

    stamp.shape += firstShape;
    layer.stamps.push_back(stamp);
  }
}

WebGpuRenderer::GpuImage WebGpuRenderer::makeImage(WGPUDevice device,
                                                   glm::ivec2 size,
                                                   WGPUTextureFormat format,
                                                   WGPUTextureUsage usage,
                                                   int layers)
{
  WGPUTextureDescriptor desc = {};
  desc.usage = usage;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {static_cast<uint32_t>(std::max(size.x, 1)),
               static_cast<uint32_t>(std::max(size.y, 1)),
               static_cast<uint32_t>(glm::max(layers, 1))};
  desc.format = format;
  desc.mipLevelCount = 1;
  desc.sampleCount = 1;
  GpuImage image;
  image.texture.reset(wgpuDeviceCreateTexture(device, &desc));

  // An array, however many layers it has.
  WGPUTextureViewDescriptor array = {};
  array.dimension = WGPUTextureViewDimension_2DArray;
  array.mipLevelCount = 1;
  array.arrayLayerCount = desc.size.depthOrArrayLayers;
  image.view.reset(wgpuTextureCreateView(
      image.texture.get(), layers > 0 ? &array : nullptr));
  image.size = glm::max(size, glm::ivec2(1));
  return image;
}

void WebGpuRenderer::writeImage(WGPUQueue queue,
                                const GpuImage& image,
                                glm::ivec2 origin,
                                glm::ivec2 size,
                                const void* pixels,
                                uint32_t bytesPerPixel)
{
  writeTexture(queue, image.texture.get(), origin, size, pixels, bytesPerPixel);
}

void WebGpuRenderer::writeTexture(WGPUQueue queue,
                                  WGPUTexture texture,
                                  glm::ivec2 origin,
                                  glm::ivec2 size,
                                  const void* pixels,
                                  uint32_t bytesPerPixel,
                                  uint32_t layer)
{
  if (size.x <= 0 || size.y <= 0 || !texture)
    return;

  WGPUTexelCopyTextureInfo destination = {};
  destination.texture = texture;
  destination.origin = {
      static_cast<uint32_t>(origin.x), static_cast<uint32_t>(origin.y), layer};
  destination.aspect = WGPUTextureAspect_All;
  WGPUTexelCopyBufferLayout layout = {};
  layout.bytesPerRow = static_cast<uint32_t>(size.x) * bytesPerPixel;
  layout.rowsPerImage = static_cast<uint32_t>(size.y);
  const WGPUExtent3D extent = {
      static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
  wgpuQueueWriteTexture(queue,
                        &destination,
                        pixels,
                        std::size_t(size.x) * size.y * bytesPerPixel,
                        &layout,
                        &extent);
}

GrassHandle WebGpuRenderer::createGrass(const GrassGround& ground)
{
  if (ground.empty())
    return {};

  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();

  GpuGrass grass;
  grass.state.groundGrid = ground.grid();
  const glm::vec2 texel = ground.grid().texelSize();
  grass.state.groundArea =
      static_cast<float>(ground.groundTexels()) * texel.x * texel.y;
  grass.ground =
      makeImage(device, ground.grid().size, WGPUTextureFormat_RGBA32Float);
  writeImage(queue,
             grass.ground,
             {0, 0},
             ground.grid().size,
             ground.texels().data(),
             sizeof(glm::vec4));

  // Unpainted (full, full-length grass everywhere, no data) and nothing
  // flattened, until told otherwise.
  const uint8_t full[4] = {255, 255, 255, 255};
  const uint8_t none[4] = {0, 0, 0, 0};
  const uint8_t uncut[4] = {0, 128, 128, 0}; // (no cut, no lean)
  const uint8_t standing[4] = {128, 128, 0, 255};
  grass.shape = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
  grass.data = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
  grass.trample = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
  writeImage(queue, grass.shape, {0, 0}, {1, 1}, full, 4);
  writeImage(queue, grass.data, {0, 0}, {1, 1}, none, 4);
  writeImage(queue, grass.trample, {0, 0}, {1, 1}, standing, 4);
  grass.now = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
  grass.cut = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
  grass.vigour = makeImage(device, {1, 1}, WGPUTextureFormat_R16Float);
  writeImage(queue, grass.now, {0, 0}, {1, 1}, full, 4);
  writeImage(queue, grass.cut, {0, 0}, {1, 1}, uncut, 4);
  const uint16_t middling = glm::packHalf1x16(0.5f);
  writeImage(queue, grass.vigour, {0, 0}, {1, 1}, &middling, 2);

  grass.growUniforms =
      makeBuffer(device,
                 sizeof(GrassGrowUniforms),
                 WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  grass.drawUniforms =
      makeBuffer(device,
                 sizeof(GrassUniforms),
                 WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  // (Its draws, then where each list starts, 256 bytes apart: see
  // meshGrassGrow.wgsl.)
  grass.draws =
      makeBuffer(device,
                 GRASS_DRAWS_BYTES,
                 WGPUBufferUsage_Storage | WGPUBufferUsage_Indirect |
                     WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  // Room for a few blades until the first frame says how many it needs.
  grass.state.capacity = {64, 64, 64};
  grass.blades =
      makeBuffer(device, 3 * 64 * kGrownBladeBytes, WGPUBufferUsage_Storage);
  grass.state.shadowCapacity = 64;
  grass.casters =
      makeBuffer(device, 64 * sizeof(uint32_t), WGPUBufferUsage_Storage);
  // Its tiles: room for their blades (made more as they need it), a count
  // for each, and a frame's list of them.
  grass.tiles = std::make_unique<GrassTileCache>();
  grass.tiles->setGround(ground.heights());
  grass.keptChunks = GrassTileCache::Limits().startChunks;
  grass.kept =
      makeBuffer(device,
                 uint64_t(grass.keptChunks) * kGrassChunk * kKeptBladeBytes,
                 WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc |
                     WGPUBufferUsage_CopyDst);
  grass.tileState = makeBuffer(
      device,
      uint64_t(GrassTileCache::Limits().mostTiles) * sizeof(glm::uvec4),
      WGPUBufferUsage_Storage);
  grass.listedRoom = grass.keptChunks;
  grass.listedIn =
      makeBuffer(device,
                 uint64_t(grass.listedRoom) * kGrassChunk * sizeof(uint32_t),
                 WGPUBufferUsage_Storage);
  grass.tileListRoom = 256;
  grass.tileList =
      makeBuffer(device,
                 uint64_t(grass.tileListRoom) * sizeof(GrassTileEntry),
                 WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);

  if (!grass.ground.texture || !grass.growUniforms || !grass.drawUniforms ||
      !grass.draws || !grass.blades || !grass.casters || !grass.kept ||
      !grass.tileState || !grass.tileList || !grass.listedIn)
    return {};

  rebuildGrassBindings(grass);

  uint32_t slot = 0;

  if (!m_freeGrassSlots.empty())
  {
    slot = m_freeGrassSlots.back();
    m_freeGrassSlots.pop_back();
    m_grass[slot] = std::move(grass);
  }
  else
  {
    slot = static_cast<uint32_t>(m_grass.size());
    m_grass.emplace_back(std::move(grass));
  }

  return GrassHandle{slot + 1};
}

void WebGpuRenderer::growImages(const GpuGrass& grass,
                                std::span<WGPUBindGroupEntry> entries) const
{
  entries[0].binding = 13;
  entries[0].textureView = grass.now.view.get();
  entries[1].binding = 14;
  entries[1].textureView = grass.cut.view.get();
  entries[2].binding = 15;
  entries[2].textureView = grass.data.view.get();
  entries[3].binding = 16;
  entries[3].textureView = grass.vigour.view.get();
}

void WebGpuRenderer::rebuildGrassBindings(GpuGrass& grass)
{
  const WGPUDevice device = m_context.device();
  {
    std::array<WGPUBindGroupEntry, 12> entries{};
    entries[0].binding = 0;
    entries[0].buffer = grass.growUniforms.get();
    entries[0].size = sizeof(GrassGrowUniforms);
    entries[1].binding = 1;
    entries[1].textureView = grass.ground.view.get();
    entries[2].binding = 2;
    entries[2].textureView = grass.shape.view.get();
    entries[3].binding = 3;
    entries[3].sampler = m_clampSampler.get();
    entries[4].binding = 4;
    entries[4].buffer = grass.blades.get();
    entries[4].size = WGPU_WHOLE_SIZE;
    entries[5].binding = 5;
    entries[5].buffer = grass.draws.get();
    entries[5].size = WGPU_WHOLE_SIZE;
    entries[6].binding = 6;
    entries[6].buffer = grass.casters.get();
    entries[6].size = WGPU_WHOLE_SIZE;
    entries[7].binding = 7;
    entries[7].buffer = m_grassCounters.get();
    entries[7].size = WGPU_WHOLE_SIZE;
    growImages(grass, std::span(entries).subspan(8));
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_grassGrowLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    grass.growBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));

    // Growing from tiles: as much again, and the tiles.
    if (m_grassTileLayout && grass.kept && grass.tileState && grass.tileList &&
        grass.listedIn && m_grassCulling.all)
    {
      std::array<WGPUBindGroupEntry, 17> tiled{};
      std::copy(entries.begin(), entries.end(), tiled.begin());
      tiled[12].binding = 8;
      tiled[12].buffer = grass.tileList.get();
      tiled[12].size = WGPU_WHOLE_SIZE;
      tiled[13].binding = 9;
      tiled[13].buffer = grass.kept.get();
      tiled[13].size = WGPU_WHOLE_SIZE;
      tiled[14].binding = 10;
      tiled[14].buffer = grass.tileState.get();
      tiled[14].size = WGPU_WHOLE_SIZE;
      tiled[15].binding = 11;
      tiled[15].buffer = grass.listedIn.get();
      tiled[15].size = WGPU_WHOLE_SIZE;
      tiled[16].binding = 12;
      tiled[16].textureView = m_grassCulling.all.get();
      desc.layout = m_grassTileLayout.get();
      desc.entryCount = tiled.size();
      desc.entries = tiled.data();
      grass.tileBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));
    }
  }
  // Each list's: all the blades, and where it starts among them.
  const std::shared_ptr<GpuTexture> farSplat =
      grass.farSplat ? grass.farSplat : solidTexture(glm::vec4(0.0f));
  const std::shared_ptr<GpuTexture> deformMap =
      grass.deformMap ? grass.deformMap : unmarked();

  for (std::size_t list = 0; list < grass.drawBindings.size(); ++list)
  {
    std::array<WGPUBindGroupEntry, 11> entries{};
    entries[0].binding = 0;
    entries[0].buffer = grass.blades.get();
    entries[0].size = WGPU_WHOLE_SIZE;
    entries[1].binding = 1;
    entries[1].buffer = grass.drawUniforms.get();
    entries[1].size = sizeof(GrassUniforms);
    entries[2].binding = 2;
    entries[2].textureView = grass.trample.view.get();
    entries[3].binding = 3;
    entries[3].sampler = m_clampSampler.get();
    entries[4].binding = 4;
    entries[4].textureView = grass.data.view.get();
    // (Its ground as the maps are now.)
    entries[5].binding = 5;
    entries[5].textureView = grass.now.view.get();
    entries[6].binding = 7;
    entries[6].buffer = grass.draws.get();
    entries[6].offset = (list + 1) * GRASS_LIST_START_BYTES;
    entries[6].size = sizeof(glm::uvec4);
    entries[7].binding = 8;
    entries[7].textureView = farSplat->view.get();
    entries[8].binding = 9;
    entries[8].textureView = deformMap->view.get();
    entries[9].binding = 10;
    entries[9].textureView = grass.vigour.view.get();
    const bool pixels = m_grassStats && m_grassStats->pixels;

    if (pixels)
    {
      entries[10].binding = 6;
      entries[10].buffer = m_grassStats->fragments.get();
      entries[10].size = WGPU_WHOLE_SIZE;
    }

    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_grassLayout.get();
    desc.entryCount = pixels ? 11 : 10;
    desc.entries = entries.data();
    grass.drawBindings[list].reset(wgpuDeviceCreateBindGroup(device, &desc));
  }

  // Its shadow's: every blade, those casting, its settings and where it's
  // flattened.
  if (m_grassShadowLayout)
  {
    std::array<WGPUBindGroupEntry, 6> entries{};
    entries[5].binding = 5;
    entries[5].textureView = deformMap->view.get();
    entries[0].binding = 0;
    entries[0].buffer = grass.blades.get();
    entries[0].size = WGPU_WHOLE_SIZE;
    entries[1].binding = 1;
    entries[1].buffer = grass.casters.get();
    entries[1].size = WGPU_WHOLE_SIZE;
    entries[2].binding = 2;
    entries[2].buffer = grass.drawUniforms.get();
    entries[2].size = sizeof(GrassUniforms);
    entries[3].binding = 3;
    entries[3].textureView = grass.trample.view.get();
    entries[4].binding = 4;
    entries[4].sampler = m_clampSampler.get();
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_grassShadowLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    grass.shadowBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));
  }
}

void WebGpuRenderer::updateGrassGround(GrassHandle handle,
                                       const GrassGround& ground)
{
  if (!handle.valid() || handle.id > m_grass.size() ||
      !m_grass[handle.id - 1] || ground.empty())
    return;

  GpuGrass& grass = *m_grass[handle.id - 1];
  const glm::ivec2 size = ground.grid().size;

  // A new texture only if it's another size (bound anew); else written over.
  if (grass.ground.size != size)
  {
    GpuImage image =
        makeImage(m_context.device(), size, WGPUTextureFormat_RGBA32Float);

    if (!image.texture)
      return;

    grass.ground = std::move(image);
    rebuildGrassBindings(grass);
  }

  writeImage(m_context.queue(),
             grass.ground,
             {0, 0},
             size,
             ground.texels().data(),
             sizeof(glm::vec4));
  grass.state.groundGrid = ground.grid();
  const glm::vec2 texel = ground.grid().texelSize();
  grass.state.groundArea =
      static_cast<float>(ground.groundTexels()) * texel.x * texel.y;

  if (grass.tiles)
    grass.tiles->setGround(ground.heights());
}

void WebGpuRenderer::updateGrassMaps(GrassHandle handle,
                                     const GrassMapsImage& image)
{
  if (!handle.valid() || handle.id > m_grass.size() || !m_grass[handle.id - 1])
    return;

  GpuGrass& grass = *m_grass[handle.id - 1];
  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();

  if (image.grid.empty())
  {
    // Unpainted: full, full-length grass everywhere.
    if (grass.shape.size != glm::ivec2(1))
    {
      grass.shape = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
      grass.data = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
      grass.now = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
      grass.cut = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
      rebuildGrassBindings(grass);
    }

    const uint8_t full[4] = {255, 255, 255, 255};
    const uint8_t none[4] = {0, 0, 0, 0};
    const uint8_t uncut[4] = {0, 128, 128, 0}; // (no cut, no lean)
    writeImage(queue, grass.shape, {0, 0}, {1, 1}, full, 4);
    writeImage(queue, grass.data, {0, 0}, {1, 1}, none, 4);
    writeImage(queue, grass.now, {0, 0}, {1, 1}, full, 4);
    writeImage(queue, grass.cut, {0, 0}, {1, 1}, uncut, 4);
    grass.state.mapsGrid = {};

    if (grass.tiles)
    {
      grass.tiles->clear();
      grass.tiles->setActive({}, {0, 0}, {});
    }

    return;
  }

  if (grass.state.mapsGrid.size != image.grid.size ||
      grass.shape.size != image.grid.size)
  {
    grass.shape =
        makeImage(device, image.grid.size, WGPUTextureFormat_RGBA8Unorm);
    grass.data =
        makeImage(device, image.grid.size, WGPUTextureFormat_RGBA8Unorm);
    grass.now =
        makeImage(device, image.grid.size, WGPUTextureFormat_RGBA8Unorm);
    grass.cut =
        makeImage(device, image.grid.size, WGPUTextureFormat_RGBA8Unorm);
    rebuildGrassBindings(grass);
  }

  grass.state.mapsGrid = image.grid;

  const glm::ivec2 from =
      glm::clamp(image.from, glm::ivec2(0), image.grid.size);
  const glm::ivec2 to = glm::clamp(image.to, from, image.grid.size);
  const std::size_t texels = std::size_t(to.x - from.x) * (to.y - from.y);

  if (texels > 0)
  {
    if (image.data.size() >= texels * 4)
      writeImage(queue, grass.data, from, to - from, image.data.data(), 4);

    if (image.shape.size() >= texels * 4)
    {
      writeImage(queue, grass.shape, from, to - from, image.shape.data(), 4);

      // Its tiles over where what grows blades changed built again (with a
      // few texels more round it: a change of coverage moves the band where
      // grass gives out kGrassEdgeBand texels round, and a blade's maps are
      // read between texels).
      if (grass.tiles)
      {
        const glm::vec2 texel = image.grid.texelSize();
        constexpr int ROUND = kGrassEdgeBand + 1;
        const auto regrow = [&](glm::ivec2 low, glm::ivec2 high)
        {
          if (high.x > low.x && high.y > low.y)
            grass.tiles->changed(
                image.grid.min + glm::vec2(low - ROUND) * texel,
                image.grid.min + glm::vec2(high + ROUND) * texel);
        };

        if (!image.regrow)
          regrow(from, to);
        else
          for (const glm::ivec4& rect : *image.regrow)
            regrow(glm::ivec2(rect.x, rect.y), glm::ivec2(rect.z, rect.w));
      }
    }

    if (image.now.size() >= texels * 4)
      writeImage(queue, grass.now, from, to - from, image.now.data(), 4);
    else if (image.shape.size() >= texels * 4)
      writeImage(queue, grass.now, from, to - from, image.shape.data(), 4);

    if (image.cut.size() >= texels * 4)
      writeImage(queue, grass.cut, from, to - from, image.cut.data(), 4);
  }

  // Tiles growing, as they are now.
  for (const GrassMapsTileImage& tile : image.tiles)
  {
    const glm::ivec2 low =
        glm::clamp(tile.from, glm::ivec2(0), image.grid.size);
    const glm::ivec2 high = glm::clamp(tile.to, low, image.grid.size);
    const std::size_t count = std::size_t(high.x - low.x) * (high.y - low.y);

    if (count == 0)
      continue;

    if (tile.now.size() >= count * 4)
      writeImage(queue, grass.now, low, high - low, tile.now.data(), 4);

    if (tile.cut.size() >= count * 4)
      writeImage(queue, grass.cut, low, high - low, tile.cut.data(), 4);
  }

  if (image.activeChanged && grass.tiles)
    grass.tiles->setActive(image.grid, image.activeTiles, image.active);
}

void WebGpuRenderer::updateGrassVigour(GrassHandle handle,
                                       const GrassVigourImage& image)
{
  if (!handle.valid() || handle.id > m_grass.size() || !m_grass[handle.id - 1])
    return;

  GpuGrass& grass = *m_grass[handle.id - 1];
  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();
  const glm::ivec2 size =
      image.size.x > 0 && image.size.y > 0 &&
              image.values.size() >= std::size_t(image.size.x) * image.size.y &&
              image.max.x > image.min.x && image.max.y > image.min.y
          ? image.size
          : glm::ivec2(0);

  if (size.x <= 0)
  {
    // None: grown as its maps say (its settings say where it isn't).
    grass.state.vigourRect = glm::vec4(0.0f);
    return;
  }

  if (grass.vigour.size != size)
  {
    grass.vigour = makeImage(device, size, WGPUTextureFormat_R16Float);
    rebuildGrassBindings(grass);
  }

  std::vector<uint16_t> halves(std::size_t(size.x) * size.y);

  for (std::size_t i = 0; i < halves.size(); ++i)
    halves[i] = glm::packHalf1x16(image.values[i]);

  writeImage(queue, grass.vigour, {0, 0}, size, halves.data(), 2);
  grass.state.vigourRect = glm::vec4(image.min, 1.0f / (image.max - image.min));
}

void WebGpuRenderer::updateGrassTrample(GrassHandle handle,
                                        const GrassTrampleImage& image)
{
  if (!handle.valid() || handle.id > m_grass.size() || !m_grass[handle.id - 1])
    return;

  if (image.size.x <= 0 || image.size.y <= 0)
    return;

  const bool all = image.to.x <= image.from.x || image.to.y <= image.from.y;
  const glm::ivec2 from =
      all ? glm::ivec2(0) : glm::clamp(image.from, glm::ivec2(0), image.size);
  const glm::ivec2 to =
      all ? image.size : glm::clamp(image.to, from, image.size);

  if (image.pixels.size() < std::size_t(to.x - from.x) * (to.y - from.y) * 4)
    return;

  GpuGrass& grass = *m_grass[handle.id - 1];

  // A texture of the map's size (made again when that changes, from all of
  // it).
  if (grass.trample.size != image.size)
  {
    if (from != glm::ivec2(0) || to != image.size)
      return;

    grass.trample =
        makeImage(m_context.device(), image.size, WGPUTextureFormat_RGBA8Unorm);
    rebuildGrassBindings(grass);
  }

  if (to.x > from.x && to.y > from.y)
    writeImage(m_context.queue(),
               grass.trample,
               from,
               to - from,
               image.pixels.data(),
               4);

  const glm::vec2 size = glm::max(image.max - image.min, glm::vec2(1e-4f));
  grass.state.trampleBounds = glm::vec4(image.min, 1.0f / size);
}

void WebGpuRenderer::destroyGrass(GrassHandle grass)
{
  if (!grass.valid() || grass.id > m_grass.size() || !m_grass[grass.id - 1])
    return;

  m_grass[grass.id - 1].reset();
  m_freeGrassSlots.push_back(grass.id - 1);
}

void WebGpuRenderer::drawGrass(const GrassBatch& batch)
{
  if (batch.grass.valid() && batch.grass.id <= m_grass.size() &&
      m_grass[batch.grass.id - 1])
  {
    m_plan.addGrass(batch);

    if (m_feed)
      m_feedPlan.addGrass(batch);
  }
}

WebGpuRenderer::GrassDraw
WebGpuRenderer::bladesDraw(const GpuMaterial& material,
                           std::size_t list,
                           bool equal) const
{
  if (list == 0)
    return equal ? GrassDraw::NearBladesEqual : GrassDraw::NearBlades;

  if (equal)
    return GrassDraw::BladesEqual;

  // (Counting the fragments shaded needs them shaded.)
  const bool counted = m_grassStats && m_grassStats->pixels;
  const bool atVertices = !counted && material.alphaMode == AlphaMode::Opaque &&
                          shaders::surfaceFitsVertices(material.surface->wgsl);
  return atVertices ? GrassDraw::VertexLitBlades : GrassDraw::Blades;
}

WGPURenderPipeline WebGpuRenderer::grassPipeline(const Surface& surface,
                                                 GrassDraw draw)
{
  wgpu::RenderPipeline& built = surface.grass[std::size_t(draw)];
  bool& broken = surface.grassBroken[std::size_t(draw)];

  if (built || broken)
    return built.get();

  const bool covered = draw == GrassDraw::CoveredGround;
  const bool ground = covered || draw == GrassDraw::Ground;
  const bool depthOnly = draw == GrassDraw::Depth;
  const bool equal =
      draw == GrassDraw::NearBladesEqual || draw == GrassDraw::BladesEqual;
  const WGPUDevice device = m_context.device();
  static constexpr std::array<const char*, 8> DRAWS = {"ground",
                                                       "covered ground",
                                                       "near blades",
                                                       "blades",
                                                       "depth",
                                                       "near blades (equal)",
                                                       "blades (equal)",
                                                       "vertex-lit blades"};
  const std::string label =
      surface.name + " surface: grass " + DRAWS[std::size_t(draw)];
  ValidationScope scope(m_context);

  const wgpu::ShaderModule module(wgpu::makeShader(
      device,
      shaders::meshPass(
          surface.wgsl, shaders::litPass(shaders::grassPass(surface.wgsl)))
          .c_str(),
      (surface.name + " surface: grass").c_str()));
  const std::array<WGPUBindGroupLayout, 3> groups = {
      m_litLayout.get(), surface.materialLayout.get(), m_grassLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = groups.size();
  layoutDesc.bindGroupLayouts = groups.data();
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  // Blades: as the opaque lit pipeline, but they come from storage (no
  // vertex buffers), as strips, seen from both sides. The ground: its mesh
  // again, blended over itself, at its very depth (both invariant: see
  // vs_ground). No depth bias: its steps grow with distance, so a far ground
  // pulled toward the camera covered the trees and streams on it. After
  // their depth pre-pass (depth only, no fragment stage), blades are lit
  // only where their depth is equal to it (both invariant: see BladeOut),
  // so each pixel shades just the nearest.
  // Ground wholly covered writes its depth, alone: drawn before a terrain, it
  // hides it there.
  WGPUDepthStencilState depth = depthState(true, WGPUCompareFunction_Less);

  if (ground)
    depth = depthState(covered, WGPUCompareFunction_LessEqual);
  else if (equal)
    depth = depthState(false, WGPUCompareFunction_Equal);

  WGPUBlendState blending = {};
  blending.color = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_SrcAlpha,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  blending.alpha = {
      WGPUBlendOperation_Add, WGPUBlendFactor_Zero, WGPUBlendFactor_One};
  WGPUColorTargetState color = {};
  color.format = SCENE_FORMAT;
  color.writeMask =
      depthOnly || covered ? WGPUColorWriteMask_None : WGPUColorWriteMask_All;
  color.blend = ground && !covered ? &blending : nullptr;

  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  // (Counting the fragments each pixel shades, when counting.)
  const bool counted = m_grassStats && m_grassStats->pixels;
  const bool atItsVertices = draw == GrassDraw::VertexLitBlades;
  const char* fragmentEntry = counted ? "fs_counted" : "fs_blade";
  const char* vertexEntry = "vs_main";

  if (ground)
  {
    fragmentEntry = covered ? "fs_covered" : "fs_ground";
    vertexEntry = "vs_ground";
  }
  else if (depthOnly)
  {
    fragmentEntry = "fs_depth";
    vertexEntry = "vs_depth";
  }
  else if (atItsVertices)
  {
    fragmentEntry = "fs_lit";
    vertexEntry = "vs_lit";
  }

  fragment.entryPoint = wgpu::sv(fragmentEntry);
  fragment.targetCount = 1;
  fragment.targets = &color;
  // What its blades find at their vertices (GRASS_AT_VERTICES in
  // meshGrass.wgsl): the nearest the air and the clouds' shadow, the rest
  // the clouds' and, far off, the sun's.
  const bool nearest =
      draw == GrassDraw::NearBlades || draw == GrassDraw::NearBladesEqual;
  WGPUConstantEntry atVertices = {};
  atVertices.key = wgpu::sv("GRASS_AT_VERTICES");
  atVertices.value = 6.0;

  if (nearest)
    atVertices.value = 3.0;
  else if (atItsVertices)
    atVertices.value = 7.0;

  if (!ground && !depthOnly && !atItsVertices)
  {
    fragment.constantCount = 1;
    fragment.constants = &atVertices;
  }

  const MeshVertexLayouts layouts;
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv(vertexEntry);

  if (ground)
  {
    desc.vertex.bufferCount = 1; // the mesh's vertices, no instances
    desc.vertex.buffers = layouts.buffers.data();
  }
  else
  {
    desc.vertex.constantCount = depthOnly ? 0 : 1;
    desc.vertex.constants = depthOnly ? nullptr : &atVertices;
  }

  desc.primitive.topology = ground ? WGPUPrimitiveTopology_TriangleList
                                   : WGPUPrimitiveTopology_TriangleStrip;
  desc.primitive.frontFace = WGPUFrontFace_CCW;
  desc.primitive.cullMode = ground ? WGPUCullMode_Back : WGPUCullMode_None;
  desc.depthStencil = &depth;
  desc.multisample.count = m_sampleCount;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv(label.c_str());
  built.reset(wgpuDeviceCreateRenderPipeline(device, &desc));

  if (const std::optional<std::string> error = scope.end())
  {
    LOG_ERROR("The \"" + label + "\" pipeline doesn't build: " + *error);
    built.reset();
  }

  broken = !built;
  return built.get();
}

void WebGpuRenderer::growGrass()
{
  for (std::optional<GpuGrass>& grass : m_grass)
    if (grass)
    {
      grass->grown = grass->placed = grass->casts = false;
      grass->groundPlaced = false;
      grass->castInto = 0;
      grass->groundDrawn = 0;
      grass->fromTiles = false;
      grass->builds = grass->tilesDrawn = 0;
    }

  if (m_plan.grassDraws().empty() || !m_grassGrowPipeline)
    return;

  const WGPUQueue queue = m_context.queue();
  // From tiles kept built, unless asked not to, or thinned the old way.
  const bool tiled = m_grassBuildPipeline && m_grassCountPipeline &&
                     m_grassOrderPipeline && m_grassTilePipeline &&
                     !m_grassUncached && !grassLegacyThinning();
  ++m_grassFrame;

  // Each field's frame planned (its tiles too), its buffers made bigger if
  // need be, its settings sent up.
  std::vector<GpuGrass*> growing;
  std::array<double, 6> tileStats{};

  for (const GrassBatch& batch : m_plan.grassDraws())
  {
    GpuGrass& grass = *m_grass[batch.grass.id - 1];

    if (grass.placed)
      continue;

    const std::optional<GrassPlan> plan =
        planGrass(batch, grass.state, m_plan.frame());

    if (!plan)
      continue;

    // Its ground past the maps: over its terrain's meadow layers (bound
    // again when its terrain's splat map is another).
    const uint32_t groundId = batch.ground.id;
    const GpuMaterial* groundMaterial =
        groundId > 0 && groundId <= m_materials.size() &&
                m_materials[groundId - 1]
            ? &*m_materials[groundId - 1]
            : nullptr;
    const TerrainMaterial* terrain = groundMaterial &&
                                             groundMaterial->terrain &&
                                             !groundMaterial->textures.empty()
                                         ? groundMaterial->terrain.get()
                                         : nullptr;
    const std::shared_ptr<GpuTexture> farSplat =
        terrain ? groundMaterial->textures.front() : nullptr;
    // Its ground's deformation, which its blades stand on (bound again when
    // its window's another texture).
    const auto deformed = m_deformations.find(groundId);
    const GpuDeformation* deformation =
        deformed != m_deformations.end() && deformed->second.map &&
                !deformed->second.settings.empty()
            ? &deformed->second
            : nullptr;
    const std::shared_ptr<GpuTexture> deformMap =
        deformation ? deformation->map : nullptr;

    if (farSplat != grass.farSplat || deformMap != grass.deformMap)
    {
      grass.farSplat = farSplat;
      grass.deformMap = deformMap;
      rebuildGrassBindings(grass);
    }

    // How it's drawn (its ground, even with no blades in reach); counting
    // its work, its pixels' row length.
    GrassUniforms draw = plan->draw;
    grassFarGround(draw, terrain);

    if (deformation)
    {
      grassDeformation(draw, deformation->settings);
    }

    if (m_grassStats)
      draw.shadow.w = static_cast<float>(m_grassStats->size.x);

    wgpuQueueWriteBuffer(
        queue, grass.drawUniforms.get(), 0, &draw, sizeof(draw));
    grass.placed = grass.groundPlaced = true;

    if (!plan->grows)
      continue;

    if (plan->capacity != grass.state.capacity ||
        plan->shadowCapacity != grass.state.shadowCapacity)
    {
      if (plan->capacity != grass.state.capacity)
      {
        grass.state.capacity = plan->capacity;
        uint64_t blades = 0;

        for (const uint32_t capacity : plan->capacity)
          blades += capacity;

        grass.blades = makeBuffer(m_context.device(),
                                  blades * kGrownBladeBytes,
                                  WGPUBufferUsage_Storage);
      }

      if (plan->shadowCapacity != grass.state.shadowCapacity)
      {
        grass.state.shadowCapacity = plan->shadowCapacity;
        grass.casters =
            makeBuffer(m_context.device(),
                       uint64_t(plan->shadowCapacity) * sizeof(uint32_t),
                       WGPUBufferUsage_Storage);
      }

      if (!grass.blades || !grass.casters)
        continue;

      rebuildGrassBindings(grass);
    }

    GrassGrowUniforms grow = plan->grow;
    grow.detail.w = m_grassStats ? 1.0f : 0.0f; // counting its blades

    // Leaving out tiles hidden behind what's drawn opaque, if this frame can.
    if (m_grassCulled)
      grow.hidden = glm::vec4(glm::vec2(m_grassCulling.size),
                              float(m_grassCulling.levels.size()),
                              0.0f);

    if (tiled && grass.tiles)
    {
      SFS_PROFILE_SCOPE("gpu/grass tiles");
      const GrassTileCache::Frame& frame =
          grass.tiles->plan(grow, m_grassFrame, m_grassTilesShown);
      bool rebind = false;

      // More room for its tiles' blades: those it has copied over.
      if (grass.tiles->poolChunks() > grass.keptChunks)
      {
        const uint64_t bytes = uint64_t(kGrassChunk) * kKeptBladeBytes;
        wgpu::Buffer kept =
            makeBuffer(m_context.device(),
                       grass.tiles->poolChunks() * bytes,
                       WGPUBufferUsage_Storage | WGPUBufferUsage_CopySrc |
                           WGPUBufferUsage_CopyDst);

        if (!kept)
          continue;

        wgpuCommandEncoderCopyBufferToBuffer(m_encoder,
                                             grass.kept.get(),
                                             0,
                                             kept.get(),
                                             0,
                                             grass.keptChunks * bytes);
        grass.kept = std::move(kept);
        grass.keptChunks = grass.tiles->poolChunks();
        rebind = true;
      }

      const uint32_t entries =
          static_cast<uint32_t>(frame.builds.size() + frame.drawn.size());

      if (entries > grass.tileListRoom)
      {
        grass.tileListRoom = std::max(entries + entries / 2, 256u);
        grass.tileList =
            makeBuffer(m_context.device(),
                       uint64_t(grass.tileListRoom) * sizeof(GrassTileEntry),
                       WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);

        if (!grass.tileList)
        {
          grass.tileListRoom = 0;
          continue;
        }

        rebind = true;
      }

      // Room for which list each of the frame's blades is in.
      if (frame.chunks > grass.listedRoom)
      {
        grass.listedRoom = std::max(frame.chunks + frame.chunks / 2, 256u);
        grass.listedIn = makeBuffer(
            m_context.device(),
            uint64_t(grass.listedRoom) * kGrassChunk * sizeof(uint32_t),
            WGPUBufferUsage_Storage);

        if (!grass.listedIn)
        {
          grass.listedRoom = 0;
          continue;
        }

        rebind = true;
      }

      if (rebind)
        rebuildGrassBindings(grass);

      if (!frame.builds.empty())
        wgpuQueueWriteBuffer(queue,
                             grass.tileList.get(),
                             0,
                             frame.builds.data(),
                             frame.builds.size() * sizeof(GrassTileEntry));

      if (!frame.drawn.empty())
        wgpuQueueWriteBuffer(queue,
                             grass.tileList.get(),
                             frame.builds.size() * sizeof(GrassTileEntry),
                             frame.drawn.data(),
                             frame.drawn.size() * sizeof(GrassTileEntry));

      grow.tiles = glm::uvec4(static_cast<uint32_t>(frame.builds.size()),
                              static_cast<uint32_t>(frame.builds.size()),
                              static_cast<uint32_t>(frame.drawn.size()),
                              frame.chunks);
      grass.fromTiles = true;
      grass.builds = static_cast<uint32_t>(frame.builds.size());
      grass.tilesDrawn = static_cast<uint32_t>(frame.drawn.size());
      static const bool kGrowthLog = debugFeatures::flag("SFS_GRASS_GROWTH");

      if (kGrowthLog && m_grassFrame % 240 == 0)
      {
        std::size_t active = 0;

        for (const GrassTileEntry& entry : frame.drawn)
          active += (entry.lattice & kGrassTileActive) != 0 ? 1 : 0;

        LOG_INFO("Grass tiles drawn: " + std::to_string(frame.drawn.size()) +
                 ", " + std::to_string(active) + " over maps growing");
      }

      const double chunkBytes = double(kGrassChunk) * kKeptBladeBytes;
      tileStats[0] += double(frame.drawn.size());
      tileStats[1] += double(frame.builds.size());
      tileStats[2] += double(grass.tiles->tiles());
      tileStats[3] += double(frame.outOfRoom);
      tileStats[4] += grass.tiles->usedChunks() * chunkBytes;
      tileStats[5] += grass.tiles->poolChunks() * chunkBytes;
    }

    // Each list's draw: its blades' strip (2 vertices a segment, and the tip),
    // as many as grow; then the shadow casters' (2 segments). Then where each
    // list starts: one after the other, as far as each has room (from tiles,
    // as far as their blades reach, worked out by cs_order).
    constexpr std::size_t START = GRASS_LIST_START_BYTES / sizeof(uint32_t);
    std::array<uint32_t, GRASS_DRAWS_BYTES / sizeof(uint32_t)> draws = {
        9, 0, 0, 0, 5, 0, 0, 0, 3, 0, 0, 0, 5, 0, 0, 0};
    draws[2 * START] = grass.state.capacity[0];
    draws[3 * START] = grass.state.capacity[0] + grass.state.capacity[1];
    wgpuQueueWriteBuffer(
        queue, grass.draws.get(), 0, draws.data(), sizeof(draws));
    wgpuQueueWriteBuffer(
        queue, grass.growUniforms.get(), 0, &grow, sizeof(grow));
    growing.push_back(&grass);
    grass.grown = true;
    grass.casts = plan->draw.shadow.y > 0.0f;
    grass.workgroups = plan->workgroups;
  }

  if (m_grassStats)
  {
    for (std::size_t i = 0; i < tileStats.size(); ++i)
      m_grassStats->tiles[i] += tileStats[i];

    m_grassStats->tileFrames += 1;
  }

  if (growing.empty())
    return;

  // The tiles not built yet (or built again) first, in a pass of their own.
  if (std::any_of(growing.begin(),
                  growing.end(),
                  [](const GpuGrass* grass) { return grass->builds > 0; }))
  {
    const char* passLabel = m_passLabel;
    m_passLabel = "grass growth: tiles";
    WGPUComputePassDescriptor passDesc = {};
    passDesc.timestampWrites = timedComputePass();
    m_passLabel = passLabel;
    const WGPUComputePassEncoder pass =
        wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);
    wgpuComputePassEncoderSetPipeline(pass, m_grassBuildPipeline.get());

    for (GpuGrass* grass : growing)
    {
      if (grass->builds == 0)
        continue;

      wgpuComputePassEncoderSetBindGroup(
          pass, 0, grass->tileBindings.get(), 0, nullptr);
      wgpuComputePassEncoderDispatchWorkgroups(pass, grass->builds, 1, 1);
    }

    wgpuComputePassEncoderEnd(pass);
    wgpuComputePassEncoderRelease(pass);
  }

  // Then the frame's blades: from its tiles in view, or all of them.
  WGPUComputePassDescriptor passDesc = {};
  passDesc.timestampWrites = timedComputePass();
  const WGPUComputePassEncoder pass =
      wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);

  for (GpuGrass* grass : growing)
  {
    if (!grass->fromTiles)
    {
      wgpuComputePassEncoderSetPipeline(pass, m_grassGrowPipeline.get());
      wgpuComputePassEncoderSetBindGroup(
          pass, 0, grass->growBindings.get(), 0, nullptr);
      const glm::uvec3& workgroups = grass->workgroups;
      wgpuComputePassEncoderDispatchWorkgroups(
          pass, workgroups.x, workgroups.y, workgroups.z);
    }
    else if (grass->tilesDrawn > 0)
    {
      // Its blades drawn counted, a tile a workgroup (at most 65535 a side);
      // where each tile's go worked out; then grown into their places.
      wgpuComputePassEncoderSetBindGroup(
          pass, 0, grass->tileBindings.get(), 0, nullptr);
      constexpr uint32_t MOST_SIDE = 65535;
      const uint32_t across = std::min(grass->tilesDrawn, MOST_SIDE);
      const uint32_t down = (grass->tilesDrawn + MOST_SIDE - 1) / MOST_SIDE;
      wgpuComputePassEncoderSetPipeline(pass, m_grassCountPipeline.get());
      wgpuComputePassEncoderDispatchWorkgroups(pass, across, down, 1);
      wgpuComputePassEncoderSetPipeline(pass, m_grassOrderPipeline.get());
      wgpuComputePassEncoderDispatchWorkgroups(pass, 1, 1, 1);
      wgpuComputePassEncoderSetPipeline(pass, m_grassTilePipeline.get());
      wgpuComputePassEncoderDispatchWorkgroups(pass, across, down, 1);
    }
  }

  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
}

void WebGpuRenderer::encodeStains()
{
  // Every layer's stamps as instances, in order by tile (each tile's in the
  // order given), written at once; then a pass a tile stamped or emptied.
  m_stainInstances.clear();
  m_stainInstanceShapes.clear();
  m_stainRuns.clear();

  for (auto& [id, layer] : m_stainLayers)
  {
    layer.retired.reset();

    if (layer.cleared.empty() && layer.stamps.empty())
      continue;

    uint32_t highest = 0;

    for (const uint32_t tile : layer.cleared)
      highest = std::max(highest, tile);

    for (const StainStamp& stamp : layer.stamps)
      highest = std::max(highest, stamp.tile);

    const auto most = static_cast<uint32_t>(layer.settings.maxTiles);

    if (highest >= layer.capacity)
    {
      uint32_t tiles = std::max(layer.capacity, 1u);

      while (tiles <= highest && tiles < most)
        tiles = std::min(tiles * 2, most);

      if (highest >= tiles || !growStainLayer(id, layer, tiles))
      {
        LOG_ERROR("A stain layer's tiles don't fit: its stamps are dropped");
        layer.cleared.clear();
        layer.stamps.clear();
        layer.shapes.clear();
        continue;
      }
    }

    // Counted into place by tile: tile t's stamps end up in
    // m_stainOrder[m_stainStarts[t + 1] .. m_stainStarts[t + 2]).
    const uint32_t tiles = layer.capacity;
    m_stainStarts.assign(tiles + 2, 0);
    m_stainClearing.assign(tiles, 0);

    for (const uint32_t tile : layer.cleared)
      m_stainClearing[tile] = 1;

    for (const StainStamp& stamp : layer.stamps)
      ++m_stainStarts[stamp.tile + 2];

    for (uint32_t t = 2; t < tiles + 2; ++t)
      m_stainStarts[t] += m_stainStarts[t - 1];

    m_stainOrder.resize(layer.stamps.size());

    for (std::size_t i = 0; i < layer.stamps.size(); ++i)
      m_stainOrder[m_stainStarts[layer.stamps[i].tile + 1]++] =
          static_cast<uint32_t>(i);

    for (uint32_t tile = 0; tile < tiles; ++tile)
    {
      const uint32_t from = tile == 0 ? 0 : m_stainStarts[tile];
      const uint32_t to = m_stainStarts[tile + 1];

      if (from == to && m_stainClearing[tile] == 0)
        continue;

      StainRun run;
      run.layer = &layer;
      run.tile = tile;
      run.first = static_cast<uint32_t>(m_stainInstances.size());
      run.count = to - from;
      run.clear = m_stainClearing[tile] != 0;
      m_stainRuns.push_back(run);

      for (uint32_t i = from; i < to; ++i)
      {
        const StainStamp& stamp = layer.stamps[m_stainOrder[i]];
        m_stainInstances.push_back({glm::vec4(stamp.centre, stamp.halfU),
                                    glm::vec4(stamp.halfV, 0.0f, 0.0f),
                                    stamp.color});
        m_stainInstanceShapes.push_back(layer.shapes[stamp.shape]);
      }
    }

    layer.cleared.clear();
    layer.stamps.clear();
    layer.shapes.clear();
  }

  if (m_stainRuns.empty())
    return;

  const uint64_t bytes = m_stainInstances.size() * sizeof(StainInstance);

  if (bytes > m_stainStampsSize)
  {
    m_stainStampsSize =
        std::max<uint64_t>(bytes * 2, 64 * sizeof(StainInstance));
    m_stainStamps =
        makeBuffer(m_context.device(),
                   m_stainStampsSize,
                   WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
  }

  if (!m_stainStamps)
    return;

  if (bytes > 0)
    wgpuQueueWriteBuffer(m_context.queue(),
                         m_stainStamps.get(),
                         0,
                         m_stainInstances.data(),
                         bytes);

  for (const StainRun& run : m_stainRuns)
  {
    WGPURenderPassColorAttachment color = {};
    color.view = run.layer->tileViews[run.tile].get();
    color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    color.loadOp = run.clear ? WGPULoadOp_Clear : WGPULoadOp_Load;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = {0.0, 0.0, 0.0, 0.0};
    WGPURenderPassDescriptor desc = {};
    desc.colorAttachmentCount = 1;
    desc.colorAttachments = &color;
    WGPURenderPassEncoder pass =
        wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);

    if (run.count > 0)
    {
      wgpuRenderPassEncoderSetPipeline(pass, m_stainStampPipeline.get());
      wgpuRenderPassEncoderSetVertexBuffer(
          pass, 0, m_stainStamps.get(), 0, WGPU_WHOLE_SIZE);
    }

    // A draw for each run of stamps of one shape.
    for (uint32_t i = run.first; i < run.first + run.count;)
    {
      const TextureData* shape = m_stainInstanceShapes[i];
      uint32_t end = i + 1;

      while (end < run.first + run.count && m_stainInstanceShapes[end] == shape)
        ++end;

      const auto found = m_stainShapes.find(shape);

      if (found != m_stainShapes.end() && found->second.bindings)
      {
        wgpuRenderPassEncoderSetBindGroup(
            pass, 0, found->second.bindings.get(), 0, nullptr);
        wgpuRenderPassEncoderDraw(pass, 6, end - i, 0, i);
        ++m_drawsEncoded;
      }

      i = end;
    }

    endPass(pass);
  }
}

bool WebGpuRenderer::growStainLayer(uint32_t id,
                                    GpuStainLayer& layer,
                                    uint32_t tiles)
{
  const WGPUDevice device = m_context.device();
  WGPUTextureDescriptor desc = {};
  desc.usage = WGPUTextureUsage_RenderAttachment |
               WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc |
               WGPUTextureUsage_CopyDst;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {static_cast<uint32_t>(STAIN_TILE_TEXELS),
               static_cast<uint32_t>(STAIN_TILE_TEXELS),
               tiles};
  desc.format = WGPUTextureFormat_RGBA8Unorm;
  desc.mipLevelCount = 1;
  desc.sampleCount = 1;
  desc.label = wgpu::sv("stain tiles");
  wgpu::Texture texture(wgpuDeviceCreateTexture(device, &desc));

  if (!texture)
  {
    LOG_ERROR("A stain layer's tiles can't be made");
    return false;
  }

  // What it held, copied over first.
  if (layer.capacity > 0 && layer.texture && m_encoder)
  {
    WGPUTexelCopyTextureInfo from = {};
    from.texture = layer.texture.get();
    from.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyTextureInfo to = from;
    to.texture = texture.get();
    const WGPUExtent3D extent = {static_cast<uint32_t>(STAIN_TILE_TEXELS),
                                 static_cast<uint32_t>(STAIN_TILE_TEXELS),
                                 layer.capacity};
    wgpuCommandEncoderCopyTextureToTexture(m_encoder, &from, &to, &extent);
  }

  WGPUTextureViewDescriptor view = {};
  view.format = WGPUTextureFormat_RGBA8Unorm;
  view.dimension = WGPUTextureViewDimension_2DArray;
  view.mipLevelCount = 1;
  view.arrayLayerCount = tiles;
  view.aspect = WGPUTextureAspect_All;
  layer.view.reset(wgpuTextureCreateView(texture.get(), &view));
  layer.tileViews.resize(tiles);
  view.dimension = WGPUTextureViewDimension_2D;
  view.arrayLayerCount = 1;

  for (uint32_t tile = 0; tile < tiles; ++tile)
  {
    view.baseArrayLayer = tile;
    layer.tileViews[tile].reset(wgpuTextureCreateView(texture.get(), &view));
  }

  layer.retired = std::move(layer.texture);
  layer.texture = std::move(texture);
  layer.capacity = tiles;

  // Its materials bind the new array.
  for (std::optional<GpuMaterial>& material : m_materials)
    if (material && material->stainLayer == id)
    {
      MeshMaterial drawn;
      drawn.stainLayer = id;
      drawn.roughness = material->roughness;

      if (std::optional<GpuMaterial> gpu = makeStainMaterial(drawn))
      {
        gpu->version = nextVersion();
        material = std::move(gpu);
      }
    }

  return true;
}

WGPURenderPipeline WebGpuRenderer::stainStampPipeline()
{
  if (m_stainStampPipeline || m_stainStampBroken)
    return m_stainStampPipeline.get();

  const WGPUDevice device = m_context.device();
  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(wgpu::makeShader(
      device, std::string(shaders::stainStampWgsl).c_str(), "stain stamp"));

  // Group 0: the shape's image and its sampler.
  std::array<WGPUBindGroupLayoutEntry, 2> entries{};
  entries[0].binding = 0;
  entries[0].visibility = WGPUShaderStage_Fragment;
  entries[0].texture.sampleType = WGPUTextureSampleType_Float;
  entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
  entries[1].binding = 1;
  entries[1].visibility = WGPUShaderStage_Fragment;
  entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
  WGPUBindGroupLayoutDescriptor layoutEntries = {};
  layoutEntries.entryCount = entries.size();
  layoutEntries.entries = entries.data();
  m_stainShapeLayout.reset(
      wgpuDeviceCreateBindGroupLayout(device, &layoutEntries));
  const WGPUBindGroupLayout groups[] = {m_stainShapeLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = 1;
  layoutDesc.bindGroupLayouts = groups;
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  const std::array<WGPUVertexAttribute, 3> attributes{
      attribute(
          WGPUVertexFormat_Float32x4, offsetof(StainInstance, centreHalfU), 0),
      attribute(WGPUVertexFormat_Float32x4, offsetof(StainInstance, halfV), 1),
      attribute(WGPUVertexFormat_Float32x4, offsetof(StainInstance, color), 2),
  };
  WGPUVertexBufferLayout instances = {};
  instances.stepMode = WGPUVertexStepMode_Instance;
  instances.arrayStride = sizeof(StainInstance);
  instances.attributeCount = attributes.size();
  instances.attributes = attributes.data();

  // Over what's there, premultiplied: colour and coverage alike.
  WGPUBlendState blending = {};
  blending.color = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_One,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  blending.alpha = blending.color;
  WGPUColorTargetState color = {};
  color.format = WGPUTextureFormat_RGBA8Unorm;
  color.writeMask = WGPUColorWriteMask_All;
  color.blend = &blending;
  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_stamp");
  fragment.targetCount = 1;
  fragment.targets = &color;
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_stamp");
  desc.vertex.bufferCount = 1;
  desc.vertex.buffers = &instances;
  desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  desc.primitive.cullMode = WGPUCullMode_None;
  desc.multisample.count = 1;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv("stain stamp");
  m_stainStampPipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  const std::optional<std::string> error = scope.end();

  if (error || !m_stainStampPipeline || !m_stainShapeLayout)
  {
    LOG_ERROR("The \"stain stamp\" pipeline doesn't build" +
              (error ? ": " + *error : std::string()));
    m_stainStampPipeline.reset();
    m_stainStampBroken = true;
  }

  return m_stainStampPipeline.get();
}

void WebGpuRenderer::findPuddles()
{
  // Those whose deformation's window moved, too.
  bool any = false;
  int largest = 0;

  for (auto& [id, gpu] : m_puddles)
  {
    const GpuDeformation* deformation = deformationOf(id);

    if (deformation && deformation->settings.windows != gpu.deformFrom)
      gpu.stale = true;

    if (gpu.stale && gpu.map && gpu.ground && gpu.uniforms)
    {
      any = true;
      largest = std::max(largest, gpu.settings.size);
    }
  }

  if (!any || !m_puddlePipelines.back())
    return;

  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();

  // The work textures, ping-ponged between the passes: as big as the
  // biggest window.
  if (m_puddleWork[0].size.x < largest)
    for (GpuImage& work : m_puddleWork)
      work = makeImage(
          device,
          glm::ivec2(largest),
          WGPUTextureFormat_RG32Float,
          WGPUTextureUsage_TextureBinding | WGPUTextureUsage_StorageBinding);

  WGPUComputePassDescriptor passDesc = {};
  passDesc.timestampWrites = timedComputePass();
  const WGPUComputePassEncoder pass =
      wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);

  for (auto& [id, gpu] : m_puddles)
  {
    if (!gpu.stale || !gpu.map || !gpu.ground || !gpu.uniforms)
      continue;

    gpu.stale = false;
    const TerrainPuddles& settings = gpu.settings;
    const GpuDeformation* deformation = deformationOf(id);
    const bool pressed = deformation && deformation->map;
    gpu.deformFrom =
        deformation ? deformation->settings.windows : GroundMarks::Windows{};

    PuddleUniforms uniforms{};
    uniforms.window = glm::vec4(
        settings.origin, settings.texel, static_cast<float>(settings.size));
    uniforms.ground = glm::vec4(settings.origin,
                                settings.groundTexel,
                                static_cast<float>(settings.groundSize));
    uniforms.shape =
        glm::vec4(settings.depth,
                  std::round(settings.radius / std::max(settings.texel, 1e-3f)),
                  settings.microRelief,
                  settings.microReliefSize);
    uniforms.deform = glm::vec4(
        pressed ? 1.0f : 0.0f,
        pressed ? deformation->settings.texel : 1.0f,
        pressed ? static_cast<float>(deformation->settings.size) : 1.0f,
        kPuddleDepthRange);

    for (std::size_t level = 0; level < gpu.deformFrom.size(); ++level)
      uniforms.deformFrom[level] =
          glm::ivec4(gpu.deformFrom[level], GroundMarks::SCALES[level], 0);

    uniforms.rate =
        glm::vec4(settings.fillFrom,
                  1.0f / glm::max(settings.fillSize, glm::vec2(1e-3f)));
    wgpuQueueWriteBuffer(
        queue, gpu.uniforms.get(), 0, &uniforms, sizeof(uniforms));

    // Two bind groups: reading one work texture and writing the other, each
    // way round.
    const std::shared_ptr<GpuTexture> flat = unmarked();
    const std::shared_ptr<GpuTexture> fillRate =
        gpu.fillRate ? gpu.fillRate : solidTexture(glm::vec4(1.0f));
    std::array<wgpu::BindGroup, 2> groups;

    for (int from = 0; from < 2; ++from)
    {
      std::array<WGPUBindGroupEntry, 7> entries{};
      entries[0].binding = 0;
      entries[0].buffer = gpu.uniforms.get();
      entries[0].size = sizeof(PuddleUniforms);
      entries[1].binding = 1;
      entries[1].textureView = gpu.ground->view.get();
      entries[2].binding = 2;
      entries[2].textureView =
          pressed ? deformation->map->view.get() : flat->view.get();
      entries[3].binding = 3;
      entries[3].textureView = m_puddleWork[from].view.get();
      entries[4].binding = 4;
      entries[4].textureView = m_puddleWork[1 - from].view.get();
      entries[5].binding = 5;
      entries[5].textureView = gpu.map->view.get();
      entries[6].binding = 6;
      entries[6].textureView = fillRate->view.get();
      WGPUBindGroupDescriptor desc = {};
      desc.layout = m_puddleLayout.get();
      desc.entryCount = entries.size();
      desc.entries = entries.data();
      groups[from].reset(wgpuDeviceCreateBindGroup(device, &desc));
    }

    if (!groups[0] || !groups[1])
      continue;

    // Its height into the first work texture, then each pass from one into
    // the other (the closing's brim and bottom end up in the first), then
    // the map from the first.
    const uint32_t workgroups = (static_cast<uint32_t>(settings.size) + 7) / 8;

    for (std::size_t i = 0; i < m_puddlePipelines.size(); ++i)
    {
      const bool intoFirst = i % 2 == 0;
      wgpuComputePassEncoderSetPipeline(pass, m_puddlePipelines[i].get());
      wgpuComputePassEncoderSetBindGroup(
          pass, 0, groups[intoFirst ? 1 : 0].get(), 0, nullptr);
      wgpuComputePassEncoderDispatchWorkgroups(pass, workgroups, workgroups, 1);
    }
  }

  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
}

void WebGpuRenderer::encodeGrassBlades(WGPURenderPassEncoder pass)
{
  for (const GrassBatch& batch : m_plan.grassDraws())
  {
    GpuGrass& grass = *m_grass[batch.grass.id - 1];

    if (!grass.grown || m_grassGroundOnly)
      continue;

    grass.grown = false; // drawn once, though queued twice
    const uint32_t id = batch.material.id;
    const GpuMaterial* material =
        id > 0 && id <= m_materials.size() && m_materials[id - 1]
            ? &*m_materials[id - 1]
            : nullptr;

    if (!material || !material->surface)
      continue;

    forgetBound(); // the mesh draws need their state setting again after

    // The blades' depth first (an opaque material's: a masked one's may cut
    // them out as it lights them), so the ground under them and all but the
    // nearest blade at each pixel go unshaded: the nearest lists' only
    // (m_grassPrepassLists), where blades are big enough on the screen that
    // shading them costs more than placing them again.
    const bool prepass =
        material->alphaMode == AlphaMode::Opaque &&
        (m_grassPrepass > 0 || (m_grassPrepass < 0 && (m_grassFrame / 2) % 2));
    std::size_t depthLists = prepass ? m_grassPrepassLists : 0;
    const WGPURenderPipeline depthOnly =
        depthLists > 0 ? grassPipeline(*material->surface, GrassDraw::Depth)
                       : nullptr;
    // Each list's lit pipeline: equal to its depth, or as without it.
    std::array<WGPURenderPipeline, 3> lit = {};

    for (std::size_t list = 0; list < lit.size(); ++list)
    {
      const bool equal = depthOnly && list < depthLists;
      lit[list] =
          grassPipeline(*material->surface, bladesDraw(*material, list, equal));

      if (!lit[list] && equal) // (without it, as they're lit)
        depthLists = list;
    }

    if (depthOnly && depthLists > 0)
    {
      beginTimedSpan(pass, "lit: grass depth");
      wgpuRenderPassEncoderSetPipeline(pass, depthOnly);
      wgpuRenderPassEncoderSetBindGroup(
          pass, 1, material->bindings.get(), 0, nullptr);

      for (std::size_t list = 0; list < depthLists; ++list)
      {
        wgpuRenderPassEncoderSetBindGroup(
            pass, 2, grass.drawBindings[list].get(), 0, nullptr);
        ++m_drawsEncoded;
        wgpuRenderPassEncoderDrawIndirect(
            pass, grass.draws.get(), list * 4 * sizeof(uint32_t));
      }
    }

    // The blades: the nearest list's finding the air at their vertices.
    if (!lit[0] || !lit[1] || !lit[2])
      continue;

    beginTimedSpan(pass, "lit: grass blades");
    wgpuRenderPassEncoderSetBindGroup(
        pass, 1, material->bindings.get(), 0, nullptr);
    // (Counting what they cost, when counting.)
    const bool counting = m_grassStats && m_grassStats->queries &&
                          m_grassStats->queried < kGrassQueries;
#ifndef __EMSCRIPTEN__
    if (counting)
      wgpuRenderPassEncoderBeginPipelineStatisticsQuery(
          pass, m_grassStats->queries.get(), m_grassStats->queried);
#endif
    for (std::size_t list = 0; list < grass.drawBindings.size(); ++list)
    {
      if (list == 0 || lit[list] != lit[list - 1])
        wgpuRenderPassEncoderSetPipeline(pass, lit[list]);

      wgpuRenderPassEncoderSetBindGroup(
          pass, 2, grass.drawBindings[list].get(), 0, nullptr);
      ++m_drawsEncoded;
      wgpuRenderPassEncoderDrawIndirect(
          pass, grass.draws.get(), list * 4 * sizeof(uint32_t));
    }
#ifndef __EMSCRIPTEN__
    if (counting)
    {
      wgpuRenderPassEncoderEndPipelineStatisticsQuery(pass);
      m_grassStats->queried += 1;
    }
#endif
  }
}

void WebGpuRenderer::encodeGrassGround(WGPURenderPassEncoder pass,
                                       GrassDraw part)
{
  beginTimedSpan(pass,
                 part == GrassDraw::CoveredGround ? "lit: grass's ground depth"
                                                  : "lit: grass's ground");

  for (const GrassBatch& batch : m_plan.grassDraws())
  {
    GpuGrass& grass = *m_grass[batch.grass.id - 1];
    const auto bit = static_cast<uint8_t>(1u << std::size_t(part));

    if (!grass.placed || (grass.groundDrawn & bit))
      continue;

    grass.groundDrawn |= bit; // drawn once, though queued twice
    const uint32_t id = batch.material.id;
    const GpuMaterial* material =
        id > 0 && id <= m_materials.size() && m_materials[id - 1]
            ? &*m_materials[id - 1]
            : nullptr;
    const GpuMesh* mesh = findMesh(batch.mesh);

    if (!mesh || !material || !material->surface)
      continue;

    const WGPURenderPipeline pipeline = grassPipeline(*material->surface, part);

    if (!pipeline)
      continue;

    forgetBound(); // the mesh draws need their state setting again after
    wgpuRenderPassEncoderSetPipeline(pass, pipeline);
    wgpuRenderPassEncoderSetBindGroup(
        pass, 1, material->bindings.get(), 0, nullptr);
    wgpuRenderPassEncoderSetBindGroup(
        pass, 2, grass.drawBindings[0].get(), 0, nullptr);
    wgpuRenderPassEncoderSetVertexBuffer(
        pass, 0, mesh->vertices.get(), 0, WGPU_WHOLE_SIZE);
    wgpuRenderPassEncoderSetIndexBuffer(
        pass, mesh->indices.get(), WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    ++m_drawsEncoded;
    wgpuRenderPassEncoderDrawIndexed(pass, mesh->indexCount, 1, 0, 0, 0);
  }
}

bool WebGpuRenderer::drawsTerrain(const Draw& draw) const
{
  const std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];
  return mesh && !mesh->sections->empty() &&
         materialFor(*mesh, 0, draw).terrain != nullptr;
}

void WebGpuRenderer::encodeGrassShadows(WGPURenderPassEncoder pass,
                                        uint32_t offset,
                                        uint32_t cascade)
{
  if (!m_grassShadowPipeline)
    return;

  bool bound = false;

  for (const GrassBatch& batch : m_plan.grassDraws())
  {
    GpuGrass& grass = *m_grass[batch.grass.id - 1];

    if (!grass.grown || !grass.casts || !grass.shadowBindings ||
        (grass.castInto & (1u << cascade)))
      continue;

    grass.castInto |= 1u << cascade; // drawn once, though queued twice

    if (!bound)
    {
      wgpuRenderPassEncoderSetPipeline(pass, m_grassShadowPipeline.get());
      wgpuRenderPassEncoderSetBindGroup(
          pass, 0, m_shadowBindings.get(), 1, &offset);
      forgetBound(); // the mesh draws need their state setting again after
      bound = true;
    }

    wgpuRenderPassEncoderSetBindGroup(
        pass, 1, grass.shadowBindings.get(), 0, nullptr);
    ++m_drawsEncoded;
    wgpuRenderPassEncoderDrawIndirect(
        pass, grass.draws.get(), 12 * sizeof(uint32_t));
  }
}

void WebGpuRenderer::beginFrame(const FrameParams& frame)
{
  m_skinsDrawn.clear();
  m_debugLines.clear();
  m_debugLineVertices = 0;
  m_feed.reset();

  if (m_capabilities.pointLightShadows)
  {
    m_plan.begin(frame);
    return;
  }

  FrameParams unshadowed = frame;
  unshadowed.shadows.pointLights = 0;
  m_plan.begin(unshadowed);
}

void WebGpuRenderer::drawMesh(const MeshBatch& batch)
{
  const GpuMesh* mesh = m_plan.open() ? findMesh(batch.mesh) : nullptr;

  if (!mesh)
    return;

  // A skinned copy is deformed before the frame's passes, if it's been posed.
  if (mesh->skin && mesh->skin->dirty)
    m_skinsDrawn.push_back(meshSlotOf(batch.mesh));

  // Whether any section draws see-through with the batch's materials.
  bool hasBlend = false;

  for (std::size_t i = 0; i < mesh->sections->size(); ++i)
  {
    const uint32_t id = i < batch.materials.size() ? batch.materials[i].id : 0;
    const GpuMaterial& material =
        id > 0 && id <= m_materials.size() && m_materials[id - 1]
            ? *m_materials[id - 1]
            : (*mesh->sections)[i].material;
    hasBlend = hasBlend || isSeeThrough(material.alphaMode);
  }

  m_plan.addMesh(batch, meshSlotOf(batch.mesh), plannedMesh(*mesh), hasBlend);

  // What the frame's camera feed sees, lit (it casts nothing of its own).
  if (m_feed && !batch.feedInstances.empty())
  {
    MeshBatch seen = batch;
    seen.instances = batch.feedInstances;
    seen.shadowInstances = {};
    seen.lightShadowInstances = {};
    seen.feedInstances = {};
    m_feedPlan.addMesh(
        seen, meshSlotOf(batch.mesh), plannedMesh(*mesh), hasBlend);
  }
}

void WebGpuRenderer::endFrame()
{
  if (!m_plan.open())
    return;

  readTiming();
  readGrassStats();

  const uint32_t pointResolution = m_plan.frame().shadows.pointResolution;
  {
    SFS_PROFILE_SCOPE("renderer/plan");
    m_plan.finish(m_sceneSize,
                  m_shadowResolution,
                  pointResolution,
                  [this](uint32_t slot) -> const PlannedMesh*
                  {
                    const std::optional<GpuMesh>& mesh = m_meshes[slot];

                    if (!mesh)
                      return nullptr;

                    m_plannedMesh = plannedMesh(*mesh);
                    return &m_plannedMesh;
                  });
  }

  if (m_feed)
  {
    SFS_PROFILE_SCOPE("renderer/camera feed plan");
    m_feedPlan.finish(m_feed->size,
                      m_shadowResolution,
                      pointResolution,
                      [this](uint32_t slot) -> const PlannedMesh*
                      {
                        const std::optional<GpuMesh>& mesh = m_meshes[slot];

                        if (!mesh)
                          return nullptr;

                        m_plannedMesh = plannedMesh(*mesh);
                        return &m_plannedMesh;
                      });
  }

  if (!m_encoder || (!m_target && !m_acquire) || m_viewport.x <= 0 ||
      m_viewport.y <= 0)
  {
    m_feed.reset();
    return;
  }

  ++m_frameCount;
  prepareRenderTextures();

  // Each step's CPU time and the draw calls it records (the profiler's), and
  // its passes' GPU time under its label (SFS_GPU_TIMING).
  const auto step = [this](const char* label, auto&& encode)
  {
    SFS_PROFILE_SCOPE(label);
    m_passLabel = label + 4; // past "gpu/"
    m_drawsEncoded = 0;
    encode();
    SFS_PROFILE_COUNT(label, m_drawsEncoded);
    m_passLabel = "other";
  };
  {
    SFS_PROFILE_SCOPE("gpu/targets");
    ensureTargets();

    if (!m_plan.shadowedLights().empty())
      ensurePointShadowMaps(
          static_cast<uint32_t>(m_plan.shadowedLights().size()),
          pointResolution);

    if (m_plan.frame().shadows.enabled)
      ensureShadowAtlas(m_plan.shadowCascades());
  }
  step("gpu/sky", [&] { encodeSky(); });
  step("gpu/stains", [&] { encodeStains(); });
  {
    SFS_PROFILE_SCOPE("gpu/uploads");
    m_occluded = prepareOcclusion();
    m_aired = prepareAir();
    m_rained = m_plan.rainMapOn() && ensureRainMap();
    uploadFrame();
    uploadLights();
    uploadDebugLines();
  }

  // Skinned meshes deformed first: every pass draws them.
  if (!m_skinsDrawn.empty())
    step("gpu/skinning", [&] { encodeSkinning(); });

  // Puddles found where they've changed, and grass grown, first: its nearest
  // blades cast into the sun's shadow. Ambient occlusion before it: its depth
  // shows which grass is hidden behind what's drawn opaque.
  step("gpu/puddles", [&] { findPuddles(); });

  if (m_occluded)
    step("gpu/occlusion", [&] { encodeOcclusion(); });

  m_grassCulled = m_occluded && !m_grassUnculled && m_grassCullingPipeline &&
                  !m_plan.grassDraws().empty();

  if (m_grassCulled)
    step("gpu/grass culling",
         [&]
         {
           ensureGrassCulling();
           encodeGrassCulling();
         });

  step("gpu/grass growth",
       [&]
       {
         beginGrassStats();
         growGrass();
       });

  if (m_plan.frame().shadows.enabled)
    step("gpu/sun shadows", [&] { encodeShadowPass(); });

  if (m_rained)
    step("gpu/rain map", [&] { encodeRainMap(); });

  step("gpu/point shadows", [&] { encodePointShadows(); });

  if (m_aired)
    step("gpu/air", [&] { encodeAir(); });
  else
    m_airPrevious.reset();

  step("gpu/lit", [&] { encodeLitPass(); });
  step("gpu/taa", [&] { encodeTaa(); });
  step("gpu/depth of field", [&] { encodeDepthOfField(); });

  if (m_plan.frame().bloom.enabled && !m_bloom.empty())
    step("gpu/bloom", [&] { encodeBloom(); });

  step("gpu/exposure", [&] { encodeExposure(); });

  if (m_feed)
    step("gpu/camera feed", [&] { encodeFeed(); });

  m_feed.reset();

  // Only these draw into the target: everything before is submitted, so the
  // GPU works on it while the window's next picture is waited for.
  if (acquireTarget())
  {
    step("gpu/composite", [&] { encodeComposite(); });
    step("gpu/ui", [&] { encodeUi(); });
  }

  copyTiming();
  copyGrassStats();
}

void WebGpuRenderer::ensureShadowAtlas(uint32_t cascades)
{
  const glm::uvec2 size = shadowAtlasSize(
      std::min(cascades, m_capabilities.sunShadowCascades), m_shadowResolution);

  if (m_shadowMap && size == m_shadowMapSize)
    return;

  m_shadowView = makeDepthTexture(
      m_context.device(),
      glm::ivec2(size),
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding,
      m_shadowMap);
  m_shadowMapSize = size;
  rebuildLitBindings();
}

void WebGpuRenderer::createShadowMap()
{
  ensureShadowAtlas(1);

  // Comparison sampling with linear filtering: each tap is a hardware 2x2
  // percentage-closer filter.
  WGPUSamplerDescriptor desc = {};
  desc.addressModeU = WGPUAddressMode_ClampToEdge;
  desc.addressModeV = WGPUAddressMode_ClampToEdge;
  desc.addressModeW = WGPUAddressMode_ClampToEdge;
  desc.magFilter = WGPUFilterMode_Linear;
  desc.minFilter = WGPUFilterMode_Linear;
  desc.mipmapFilter = WGPUMipmapFilterMode_Nearest;
  desc.lodMinClamp = 0.0f;
  desc.lodMaxClamp = 1.0f;
  desc.compare = WGPUCompareFunction_LessEqual;
  desc.maxAnisotropy = 1;
  m_shadowSampler.reset(wgpuDeviceCreateSampler(m_context.device(), &desc));

  // Rain's overhead map's stand-in, until it rains.
  m_rainMapView = makeDepthTexture(
      m_context.device(),
      glm::ivec2(1),
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding,
      m_rainMap);
  m_rainHeightsView =
      makeRainHeights(m_context.device(), glm::ivec2(1), m_rainHeights);
}

bool WebGpuRenderer::createTextureResources()
{
  const WGPUDevice device = m_context.device();

  // Textures repeat, as glTF's default wrap does.
  WGPUSamplerDescriptor sampler = {};
  sampler.addressModeU = WGPUAddressMode_Repeat;
  sampler.addressModeV = WGPUAddressMode_Repeat;
  sampler.addressModeW = WGPUAddressMode_Repeat;
  sampler.magFilter = WGPUFilterMode_Linear;
  sampler.minFilter = WGPUFilterMode_Linear;
  sampler.mipmapFilter = WGPUMipmapFilterMode_Linear;
  sampler.lodMinClamp = 0.0f;
  sampler.lodMaxClamp = 32.0f;
  sampler.maxAnisotropy = 8;
  m_linearSampler.reset(wgpuDeviceCreateSampler(device, &sampler));
  // Pixel art keeps hard texel edges up close, and still uses mipmaps far off.
  sampler.magFilter = WGPUFilterMode_Nearest;
  sampler.minFilter = WGPUFilterMode_Nearest;
  sampler.mipmapFilter = WGPUMipmapFilterMode_Nearest;
  sampler.maxAnisotropy = 1;
  m_nearestSampler.reset(wgpuDeviceCreateSampler(device, &sampler));

  // White stands in for a missing texture: colour x 1, and a metallic-
  // roughness of 1 leaves the material's factors as they are.
  auto white = std::make_shared<TextureData>();
  white->width = white->height = 1;
  white->rgba = {255, 255, 255, 255};
  m_white = uploadTexture(white);
  m_textures.clear();

  // What the lit pass binds for ambient occlusion while there's none (never
  // read then).
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_TextureBinding;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {1, 1, 1};
    desc.format = SCENE_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    m_noOcclusion.reset(wgpuDeviceCreateTexture(device, &desc));

    if (m_noOcclusion)
      m_noOcclusionView.reset(
          wgpuTextureCreateView(m_noOcclusion.get(), nullptr));
  }
  // And the lit air's, until there's fog or rain to light.
  m_noAirView = makeAirTexture(device, {1, 1, 1}, m_noAir);
  return m_linearSampler && m_nearestSampler && m_white && m_noOcclusionView &&
         m_noAirView;
}

std::shared_ptr<WebGpuRenderer::GpuTexture>
WebGpuRenderer::uploadTexture(const std::shared_ptr<const TextureData>& texture,
                              bool mipmaps)
{
  if (!texture || texture->empty() ||
      texture->rgba.size() < std::size_t(texture->width) * texture->height * 4)
    return nullptr;

  if (const auto it = m_textures.find(texture.get()); it != m_textures.end())
  {
    if (it->second.source.lock() == texture)
      if (std::shared_ptr<GpuTexture> live = it->second.gpu.lock())
        return live;

    m_textures.erase(it);
  }

  // Bigger than the device can make (a huge image, a modest GPU): halved
  // until it fits.
  uint32_t width = texture->width, height = texture->height;
  const std::vector<uint8_t>* texels = &texture->rgba;
  std::vector<uint8_t> shrunk;
  const uint32_t most = std::max(m_context.maxTextureSize(), 1u);

  if (width > most || height > most)
    LOG_INFO("A " + std::to_string(width) + "x" + std::to_string(height) +
             " texture is bigger than this GPU allows (" +
             std::to_string(most) + "); it's drawn at a smaller size");

  while (width > most || height > most)
  {
    uint32_t nextWidth = 0, nextHeight = 0;
    shrunk = halve(*texels, width, height, nextWidth, nextHeight);
    texels = &shrunk;
    width = nextWidth;
    height = nextHeight;
  }

  const WGPUDevice device = m_context.device();
  const uint32_t levels = mipmaps ? mipLevels(width, height) : 1;
  WGPUTextureDescriptor desc = {};
  desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {width, height, 1};
  // Colour images are sRGB, so sampling gives linear colour; data stays as is.
  desc.format = texture->linear ? WGPUTextureFormat_RGBA8Unorm
                                : WGPUTextureFormat_RGBA8UnormSrgb;
  desc.mipLevelCount = levels;
  desc.sampleCount = 1;

  auto gpu = std::make_shared<GpuTexture>();
  gpu->nearest = texture->nearest;
  gpu->levels = levels;
  gpu->size = {width, height};
  gpu->texture.reset(wgpuDeviceCreateTexture(device, &desc));

  if (!gpu->texture)
    return nullptr;

  writeLevel(m_context.queue(), gpu->texture.get(), 0, *texels, width, height);
  std::vector<uint8_t> level;
  const std::vector<uint8_t>* previous = texels;

  for (uint32_t i = 1; i < levels; ++i)
  {
    uint32_t nextWidth = 0, nextHeight = 0;
    level = halve(*previous, width, height, nextWidth, nextHeight);
    width = nextWidth;
    height = nextHeight;
    writeLevel(m_context.queue(), gpu->texture.get(), i, level, width, height);
    previous = &level;
  }

  gpu->view.reset(wgpuTextureCreateView(gpu->texture.get(), nullptr));

  if (!gpu->view)
    return nullptr;

  // Forget entries whose meshes are all gone, so the map doesn't grow forever.
  std::erase_if(
      m_textures, [](const auto& entry) { return entry.second.gpu.expired(); });
  m_textures[texture.get()] = {texture, gpu};
  return gpu;
}

std::shared_ptr<WebGpuRenderer::GpuTexture>
WebGpuRenderer::solidTexture(const glm::vec4& value)
{
  std::array<uint8_t, 4> rgba{};

  for (int i = 0; i < 4; ++i)
    rgba[i] = static_cast<uint8_t>(
        std::lround(std::clamp(value[i], 0.0f, 1.0f) * 255.0f));

  const uint32_t key = uint32_t(rgba[0]) | uint32_t(rgba[1]) << 8 |
                       uint32_t(rgba[2]) << 16 | uint32_t(rgba[3]) << 24;

  if (const auto it = m_solidTextures.find(key); it != m_solidTextures.end())
    return it->second;

  auto texture = std::make_shared<TextureData>();
  texture->width = texture->height = 1;
  texture->rgba.assign(rgba.begin(), rgba.end());
  texture->linear = true;
  std::shared_ptr<GpuTexture> gpu = uploadTexture(texture);

  if (!gpu)
    return m_white;

  m_solidTextures.emplace(key, gpu);
  return gpu;
}

std::optional<WebGpuRenderer::GpuMaterial>
WebGpuRenderer::makeMaterial(const MeshMaterial& material)
{
  if (material.stainLayer != 0)
    return makeStainMaterial(material);

  if (material.terrain)
  {
    if (std::optional<GpuMaterial> gpu = makeTerrainMaterial(material))
      return gpu;

    return makeStandardMaterial(brokenMaterial());
  }

  if (!material.shader)
    return makeStandardMaterial(material);

  if (std::optional<GpuMaterial> gpu = makeGraphMaterial(material))
    return gpu;

  // A shader that doesn't build draws magenta, so it's noticed.
  return makeStandardMaterial(brokenMaterial());
}

std::optional<WebGpuRenderer::GpuMaterial>
WebGpuRenderer::makeStandardMaterial(const MeshMaterial& material)
{
  const WGPUDevice device = m_context.device();
  GpuMaterial gpu;
  gpu.alphaMode = material.alphaMode;
  gpu.doubleSided = material.doubleSided;
  gpu.surface = m_standard;
  // A tree's or a plant's: the same textures and parameters, with its foliage
  // (as the standard surface, should its surface not build).
  const bool foliage = material.foliage.enabled && foliageSurface();

  if (foliage)
  {
    gpu.surface = m_foliage;
    gpu.alphaMode =
        isSeeThrough(material.alphaMode) ? material.alphaMode : AlphaMode::Mask;
  }

  std::shared_ptr<GpuTexture> base = uploadTexture(material.baseTexture);
  std::shared_ptr<GpuTexture> metallicRoughness =
      uploadTexture(material.metallicRoughnessTexture);
  std::shared_ptr<GpuTexture> normal = uploadTexture(material.normalTexture);

  if (!base)
    base = m_white;

  if (!metallicRoughness)
    metallicRoughness = m_white;

  if (!normal)
    normal = solidTexture(materialGraph::kFlatNormal);

  const FoliageUniforms uniforms = foliageMaterialUniforms(material);
  const std::size_t uniformSize =
      foliage ? sizeof(FoliageUniforms) : sizeof(MaterialUniforms);
  gpu.uniforms = makeBuffer(
      device, uniformSize, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

  if (!gpu.uniforms)
    return std::nullopt;

  wgpuQueueWriteBuffer(
      m_context.queue(), gpu.uniforms.get(), 0, &uniforms, uniformSize);

  std::array<WGPUBindGroupEntry, 5> entries{};
  entries[0].binding = 0;
  entries[0].textureView = base->view.get();
  entries[1].binding = 1;
  entries[1].sampler =
      base->nearest ? m_nearestSampler.get() : m_linearSampler.get();
  entries[2].binding = 2;
  entries[2].textureView = metallicRoughness->view.get();
  entries[3].binding = 3;
  entries[3].buffer = gpu.uniforms.get();
  entries[3].size = uniformSize;
  entries[4].binding = 4;
  entries[4].textureView = normal->view.get();

  WGPUBindGroupDescriptor desc = {};
  desc.layout = gpu.surface->materialLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  gpu.bindings.reset(wgpuDeviceCreateBindGroup(device, &desc));

  if (!gpu.bindings)
    return std::nullopt;

  gpu.textures = {
      std::move(base), std::move(metallicRoughness), std::move(normal)};
  return gpu;
}

std::optional<WebGpuRenderer::GpuMaterial>
WebGpuRenderer::makeGraphMaterial(const MeshMaterial& material)
{
  const materialGraph::MaterialShader& shader = *material.shader;
  const WGPUDevice device = m_context.device();
  GpuMaterial gpu;
  gpu.alphaMode = material.alphaMode;
  gpu.doubleSided = material.doubleSided;
  gpu.surface = graphSurface(shader, material.alphaMode);

  if (!gpu.surface)
    return std::nullopt;

  const std::vector<glm::vec4> parameters = graphMaterialParameters(material);
  const uint64_t bytes = parameters.size() * sizeof(glm::vec4);
  gpu.uniforms = makeBuffer(
      device, bytes, WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

  if (!gpu.uniforms)
    return std::nullopt;

  wgpuQueueWriteBuffer(
      m_context.queue(), gpu.uniforms.get(), 0, parameters.data(), bytes);

  std::vector<WGPUBindGroupEntry> entries(1 + 2 * shader.textureCount());
  entries[0].binding = 0;
  entries[0].buffer = gpu.uniforms.get();
  entries[0].size = bytes;

  for (std::size_t i = 0; i < shader.textureCount(); ++i)
  {
    std::shared_ptr<GpuTexture> texture =
        i < material.shaderTextures.size()
            ? uploadTexture(material.shaderTextures[i])
            : nullptr;

    if (!texture)
      texture = solidTexture(shader.missingTexture(i));

    entries[1 + 2 * i].binding = static_cast<uint32_t>(1 + 2 * i);
    entries[1 + 2 * i].textureView = texture->view.get();
    entries[2 + 2 * i].binding = static_cast<uint32_t>(2 + 2 * i);
    entries[2 + 2 * i].sampler =
        texture->nearest ? m_nearestSampler.get() : m_linearSampler.get();
    gpu.textures.push_back(std::move(texture));
  }

  WGPUBindGroupDescriptor desc = {};
  desc.layout = gpu.surface->materialLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  gpu.bindings.reset(wgpuDeviceCreateBindGroup(device, &desc));

  if (!gpu.bindings)
    return std::nullopt;

  return gpu;
}

namespace
{

// An RGBA8 image resized (bilinearly) to `width` x `height`.
std::vector<uint8_t>
resized(const TextureData& image, uint32_t width, uint32_t height)
{
  std::vector<uint8_t> out(std::size_t(width) * height * 4);

  if (image.width == width && image.height == height)
  {
    std::copy_n(image.rgba.begin(), out.size(), out.begin());
    return out;
  }

  const float sx = static_cast<float>(image.width) / static_cast<float>(width);
  const float sy =
      static_cast<float>(image.height) / static_cast<float>(height);

  for (uint32_t y = 0; y < height; ++y)
    for (uint32_t x = 0; x < width; ++x)
    {
      // Repeating at the edges, as the textures tile.
      const float fx = (static_cast<float>(x) + 0.5f) * sx - 0.5f;
      const float fy = (static_cast<float>(y) + 0.5f) * sy - 0.5f;
      const auto x0 = static_cast<int>(std::floor(fx));
      const auto y0 = static_cast<int>(std::floor(fy));
      const float tx = fx - static_cast<float>(x0);
      const float ty = fy - static_cast<float>(y0);
      const auto wrap = [](int v, uint32_t n)
      {
        const int m = static_cast<int>(n);
        return static_cast<uint32_t>(((v % m) + m) % m);
      };
      const auto at = [&](int px, int py, int c)
      {
        return static_cast<float>(
            image.rgba[(std::size_t(wrap(py, image.height)) * image.width +
                        wrap(px, image.width)) *
                           4 +
                       c]);
      };

      for (int c = 0; c < 4; ++c)
      {
        const float top = at(x0, y0, c) * (1.0f - tx) + at(x0 + 1, y0, c) * tx;
        const float bottom =
            at(x0, y0 + 1, c) * (1.0f - tx) + at(x0 + 1, y0 + 1, c) * tx;
        out[(std::size_t(y) * width + x) * 4 + c] =
            static_cast<uint8_t>(std::lround(
                std::clamp(top * (1.0f - ty) + bottom * ty, 0.0f, 255.0f)));
      }
    }

  return out;
}

bool usableImage(const std::shared_ptr<const TextureData>& image)
{
  return image && !image->empty() &&
         image->rgba.size() >= std::size_t(image->width) * image->height * 4;
}

} // namespace

std::shared_ptr<WebGpuRenderer::GpuTexture>
WebGpuRenderer::terrainLayers(const TerrainMaterial& terrain, bool detail)
{
  const std::size_t count = std::clamp<std::size_t>(
      terrain.layers.size(), 1, std::size_t{kMaxTerrainLayers});
  // Each layer's images: its colour; or its normal map and roughness.
  std::vector<std::shared_ptr<const TextureData>> sources;

  for (std::size_t i = 0; i < count; ++i)
  {
    const TerrainLayer layer =
        i < terrain.layers.size() ? terrain.layers[i] : TerrainLayer{};

    if (detail)
    {
      sources.push_back(layer.normalTexture);
      sources.push_back(layer.roughnessTexture);
    }
    else
      sources.push_back(layer.baseTexture);
  }

  std::string key = detail ? "detail" : "color";

  for (const auto& source : sources)
    key += ":" + std::to_string(reinterpret_cast<std::uintptr_t>(source.get()));

  if (const auto it = m_layerArrays.find(key); it != m_layerArrays.end())
  {
    bool same = it->second.sources.size() == sources.size();

    for (std::size_t i = 0; same && i < sources.size(); ++i)
      same = it->second.sources[i].lock() == sources[i];

    if (same)
      if (std::shared_ptr<GpuTexture> live = it->second.gpu.lock())
        return live;

    m_layerArrays.erase(it);
  }

  // Every layer the size of the largest (within what the device allows).
  uint32_t width = 4, height = 4;

  for (const auto& source : sources)
    if (usableImage(source))
    {
      width = std::max(width, source->width);
      height = std::max(height, source->height);
    }

  const uint32_t most = std::min(m_context.maxTextureSize(), 2048u);

  while (width > most || height > most)
  {
    width = std::max(width / 2, 1u);
    height = std::max(height / 2, 1u);
  }

  // At least two layers: wgpu's OpenGL backend makes a one-layer array a
  // plain 2D texture, which an array binding can't take.
  const auto layers = static_cast<uint32_t>(std::max<std::size_t>(count, 2));
  const uint32_t levels = mipLevels(width, height);

  const WGPUDevice device = m_context.device();
  WGPUTextureDescriptor desc = {};
  desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {width, height, layers};
  desc.format =
      detail ? WGPUTextureFormat_RGBA8Unorm : WGPUTextureFormat_RGBA8UnormSrgb;
  desc.mipLevelCount = levels;
  desc.sampleCount = 1;
  auto gpu = std::make_shared<GpuTexture>();
  gpu->levels = levels;
  gpu->size = {width, height};
  gpu->texture.reset(wgpuDeviceCreateTexture(device, &desc));

  if (!gpu->texture)
    return nullptr;

  for (uint32_t layer = 0; layer < layers; ++layer)
  {
    const std::size_t i = std::min<std::size_t>(layer, count - 1);
    std::vector<uint8_t> pixels(std::size_t(width) * height * 4, 255);

    if (detail)
    {
      // Normal xy (flat without a map), roughness (green of its map; white
      // without one), opaque.
      const std::shared_ptr<const TextureData>& normal = sources[2 * i];
      const std::shared_ptr<const TextureData>& rough = sources[2 * i + 1];
      const std::vector<uint8_t> normals = usableImage(normal)
                                               ? resized(*normal, width, height)
                                               : std::vector<uint8_t>();
      const std::vector<uint8_t> roughness =
          usableImage(rough) ? resized(*rough, width, height)
                             : std::vector<uint8_t>();

      for (std::size_t p = 0; p < std::size_t(width) * height; ++p)
      {
        pixels[p * 4 + 0] = normals.empty() ? 128 : normals[p * 4 + 0];
        pixels[p * 4 + 1] = normals.empty() ? 128 : normals[p * 4 + 1];
        pixels[p * 4 + 2] = roughness.empty() ? 255 : roughness[p * 4 + 1];
        pixels[p * 4 + 3] = 255;
      }
    }
    else if (usableImage(sources[i]))
      pixels = resized(*sources[i], width, height);

    uint32_t levelWidth = width, levelHeight = height;
    std::vector<uint8_t> level = std::move(pixels);

    for (uint32_t mip = 0; mip < levels; ++mip)
    {
      if (mip > 0)
      {
        uint32_t nextWidth = 0, nextHeight = 0;
        level = halve(level, levelWidth, levelHeight, nextWidth, nextHeight);
        levelWidth = nextWidth;
        levelHeight = nextHeight;
      }

      WGPUTexelCopyTextureInfo destination = {};
      destination.texture = gpu->texture.get();
      destination.mipLevel = mip;
      destination.origin = {0, 0, layer};
      destination.aspect = WGPUTextureAspect_All;
      WGPUTexelCopyBufferLayout layout = {};
      layout.bytesPerRow = levelWidth * 4;
      layout.rowsPerImage = levelHeight;
      const WGPUExtent3D extent = {levelWidth, levelHeight, 1};
      wgpuQueueWriteTexture(m_context.queue(),
                            &destination,
                            level.data(),
                            level.size(),
                            &layout,
                            &extent);
    }
  }

  WGPUTextureViewDescriptor view = {};
  view.format = desc.format;
  view.dimension = WGPUTextureViewDimension_2DArray;
  view.baseMipLevel = 0;
  view.mipLevelCount = levels;
  view.baseArrayLayer = 0;
  view.arrayLayerCount = layers;
  view.aspect = WGPUTextureAspect_All;
  gpu->view.reset(wgpuTextureCreateView(gpu->texture.get(), &view));

  if (!gpu->view)
    return nullptr;

  std::erase_if(m_layerArrays,
                [](const auto& entry) { return entry.second.gpu.expired(); });
  CachedLayers& cached = m_layerArrays[key];
  cached.sources.assign(sources.begin(), sources.end());
  cached.gpu = gpu;
  return gpu;
}

std::optional<WebGpuRenderer::GpuMaterial>
WebGpuRenderer::makeTerrainMaterial(const MeshMaterial& material, uint32_t id)
{
  const WGPUDevice device = m_context.device();

  // Its surface, the first time: group 1 its parameters, the splat map and
  // its sampler, the layers' arrays and theirs, the tint, the puddle map,
  // its deformation's map and ground (which a patch's vertices are placed
  // by, so those, its parameters and the layers' sampler are seen by the
  // vertex stage too), and the game's paint.
  if (!m_terrain && !m_terrainBroken)
  {
    constexpr WGPUShaderStage BOTH =
        WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    std::array<WGPUBindGroupLayoutEntry, 11> entries{};
    entries[0] = wgpu::storageEntry(0, BOTH, WGPUBufferBindingType_Uniform);

    for (const uint32_t binding : {1u, 3u, 4u, 6u, 7u, 8u, 9u, 10u})
    {
      entries[binding].binding = binding;
      entries[binding].visibility =
          binding == 8 || binding == 9 ? BOTH : WGPUShaderStage_Fragment;
      entries[binding].texture.sampleType =
          binding == 9 ? WGPUTextureSampleType_UnfilterableFloat
                       : WGPUTextureSampleType_Float;
      entries[binding].texture.viewDimension =
          binding == 3 || binding == 4 || binding == 8
              ? WGPUTextureViewDimension_2DArray
              : WGPUTextureViewDimension_2D;
    }

    for (const uint32_t binding : {2u, 5u})
    {
      entries[binding].binding = binding;
      entries[binding].visibility =
          binding == 5 ? BOTH : WGPUShaderStage_Fragment;
      entries[binding].sampler.type = WGPUSamplerBindingType_Filtering;
    }

    WGPUBindGroupLayoutDescriptor layout = {};
    layout.entryCount = entries.size();
    layout.entries = entries.data();
    m_terrain =
        buildSurface("terrain",
                     std::string(shaders::meshTerrainSurfaceWgsl),
                     wgpu::BindGroupLayout(
                         wgpuDeviceCreateBindGroupLayout(device, &layout)));

    if (!m_terrain)
    {
      LOG_ERROR("Terrain materials don't build: they draw magenta");
      m_terrainBroken = true;
    }
  }

  if (!m_terrain)
    return std::nullopt;

  const TerrainMaterial& terrain = *material.terrain;
  GpuMaterial gpu;
  gpu.alphaMode = AlphaMode::Opaque;
  gpu.surface = m_terrain;
  // The splat map without mipmaps, so painting it can update it in place.
  std::shared_ptr<GpuTexture> splat = uploadTexture(terrain.splat, false);

  if (!splat)
    splat = solidTexture(glm::vec4(0.0f));

  // What a game paints, without mipmaps too: it changes them in place.
  std::shared_ptr<GpuTexture> tint = uploadTexture(terrain.tint, false);

  if (!tint)
    tint = m_white;

  std::shared_ptr<GpuTexture> paint = uploadTexture(terrain.paint, false);

  if (!paint)
    paint = solidTexture(glm::vec4(0.0f));

  // Its puddle map, one level (without one: water stands nowhere); a patch
  // shows its ground's.
  const auto patchOf = m_patches.find(id);
  const bool patch = patchOf != m_patches.end();
  const auto puddlesAt = m_puddles.find(patch ? patchOf->second : id);
  const GpuPuddles* gpuPuddles =
      id != 0 && puddlesAt != m_puddles.end() ? &puddlesAt->second : nullptr;
  const TerrainPuddles* puddles =
      gpuPuddles && gpuPuddles->map ? &gpuPuddles->settings : nullptr;
  std::shared_ptr<GpuTexture> puddleMap =
      puddles && terrain.puddles ? gpuPuddles->map : nullptr;

  if (!puddleMap)
    puddleMap = solidTexture(glm::vec4(1.0f, 0.0f, 0.0f, 1.0f));

  std::shared_ptr<GpuTexture> colors = terrainLayers(terrain, false);
  std::shared_ptr<GpuTexture> details = terrainLayers(terrain, true);

  if (!colors || !details)
    return std::nullopt;

  // Its deformation (flat without one).
  const GpuDeformation* deformation =
      id != 0 && terrain.deformable ? deformationOf(id) : nullptr;
  std::shared_ptr<GpuTexture> deformMap =
      deformation && deformation->map ? deformation->map : unmarked();
  std::shared_ptr<GpuTexture> deformGround =
      deformation && deformation->ground ? deformation->ground
                                         : solidTexture(glm::vec4(0.0f));

  const TerrainUniforms uniforms = terrainMaterialUniforms(
      terrain, puddles, deformation ? &deformation->settings : nullptr, patch);
  gpu.uniforms = makeBuffer(device,
                            sizeof(uniforms),
                            WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

  if (!gpu.uniforms)
    return std::nullopt;

  wgpuQueueWriteBuffer(
      m_context.queue(), gpu.uniforms.get(), 0, &uniforms, sizeof(uniforms));

  std::array<WGPUBindGroupEntry, 11> entries{};
  entries[0].binding = 0;
  entries[0].buffer = gpu.uniforms.get();
  entries[10].binding = 10;
  entries[10].textureView = paint->view.get();
  entries[0].size = sizeof(TerrainUniforms);
  entries[8].binding = 8;
  entries[8].textureView = deformMap->view.get();
  entries[9].binding = 9;
  entries[9].textureView = deformGround->view.get();
  entries[6].binding = 6;
  entries[6].textureView = tint->view.get();
  entries[7].binding = 7;
  entries[7].textureView = puddleMap->view.get();
  entries[1].binding = 1;
  entries[1].textureView = splat->view.get();
  entries[2].binding = 2;
  entries[2].sampler = m_clampSampler.get();
  entries[3].binding = 3;
  entries[3].textureView = colors->view.get();
  entries[4].binding = 4;
  entries[4].textureView = details->view.get();
  entries[5].binding = 5;
  entries[5].sampler = m_linearSampler.get();
  WGPUBindGroupDescriptor desc = {};
  desc.layout = gpu.surface->materialLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  gpu.bindings.reset(wgpuDeviceCreateBindGroup(device, &desc));

  if (!gpu.bindings)
    return std::nullopt;

  gpu.textures = {std::move(splat),
                  std::move(colors),
                  std::move(details),
                  std::move(tint),
                  std::move(puddleMap),
                  std::move(deformMap),
                  std::move(deformGround),
                  std::move(paint)};
  gpu.terrain = material.terrain;
  gpu.cutOut = terrain.deformable && deformationOf(id) != nullptr;
  return gpu;
}

std::optional<WebGpuRenderer::GpuMaterial>
WebGpuRenderer::makeStainMaterial(const MeshMaterial& material)
{
  const WGPUDevice device = m_context.device();
  const auto layerAt = m_stainLayers.find(material.stainLayer);

  // No such layer: nothing to draw.
  if (layerAt == m_stainLayers.end() || !layerAt->second.view)
  {
    MeshMaterial none;
    none.baseColor = glm::vec4(0.0f);
    none.alphaMode = AlphaMode::Blend;
    std::optional<GpuMaterial> gpu = makeStandardMaterial(none);

    if (gpu)
      gpu->stainLayer = material.stainLayer;

    return gpu;
  }

  // Its surface, the first time: group 1 its parameters, the tiles and
  // their sampler.
  if (!m_stainSurface && !m_stainSurfaceBroken)
  {
    std::array<WGPUBindGroupLayoutEntry, 3> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].texture.sampleType = WGPUTextureSampleType_Float;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Fragment;
    entries[2].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor layout = {};
    layout.entryCount = entries.size();
    layout.entries = entries.data();
    m_stainSurface =
        buildSurface("stain",
                     std::string(shaders::meshStainSurfaceWgsl),
                     wgpu::BindGroupLayout(
                         wgpuDeviceCreateBindGroupLayout(device, &layout)));

    if (!m_stainSurface)
    {
      LOG_ERROR("Stain layers don't build: they draw magenta");
      m_stainSurfaceBroken = true;
    }
  }

  if (!m_stainSurface)
    return makeStandardMaterial(brokenMaterial());

  const StainLayerSettings& settings = layerAt->second.settings;
  // meshStainSurface.wgsl's Stain: the rim's width in a tile's texture space.
  const glm::vec4 uniforms(
      settings.rimWidth / (static_cast<float>(STAIN_TILE_TEXELS) *
                           std::max(settings.texel, 1.0e-6f)),
      settings.rimHeight,
      std::clamp(settings.depthShade, 0.0f, 1.0f),
      std::clamp(material.roughness, 0.0f, 1.0f));
  GpuMaterial gpu;
  gpu.alphaMode = AlphaMode::Blend;
  gpu.surface = m_stainSurface;
  gpu.stainLayer = material.stainLayer;
  gpu.roughness = material.roughness;
  gpu.uniforms = makeBuffer(device,
                            sizeof(uniforms),
                            WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

  if (!gpu.uniforms)
    return std::nullopt;

  wgpuQueueWriteBuffer(
      m_context.queue(), gpu.uniforms.get(), 0, &uniforms, sizeof(uniforms));
  std::array<WGPUBindGroupEntry, 3> entries{};
  entries[0].binding = 0;
  entries[0].buffer = gpu.uniforms.get();
  entries[0].size = sizeof(uniforms);
  entries[1].binding = 1;
  entries[1].textureView = layerAt->second.view.get();
  entries[2].binding = 2;
  entries[2].sampler = m_clampSampler.get();
  WGPUBindGroupDescriptor desc = {};
  desc.layout = gpu.surface->materialLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  gpu.bindings.reset(wgpuDeviceCreateBindGroup(device, &desc));

  if (!gpu.bindings)
    return std::nullopt;

  return gpu;
}

void WebGpuRenderer::updateTexture(
    const std::shared_ptr<const TextureData>& texture,
    glm::ivec2 from,
    glm::ivec2 to)
{
  if (!usableImage(texture))
    return;

  const auto it = m_textures.find(texture.get());

  if (it == m_textures.end() || it->second.source.lock() != texture)
    return;

  const std::shared_ptr<GpuTexture> gpu = it->second.gpu.lock();

  // Only a texture with one level, at its own size (a splat map).
  if (!gpu || gpu->levels != 1 || gpu->size.x != texture->width ||
      gpu->size.y != texture->height)
    return;

  from = glm::clamp(from, glm::ivec2(0), glm::ivec2(gpu->size));
  to = glm::clamp(to, glm::ivec2(0), glm::ivec2(gpu->size));

  if (to.x <= from.x || to.y <= from.y)
    return;

  const glm::ivec2 size = to - from;
  std::vector<uint8_t> rows(std::size_t(size.x) * size.y * 4);

  for (int y = 0; y < size.y; ++y)
    std::copy_n(
        texture->rgba.begin() +
            static_cast<std::ptrdiff_t>(
                (std::size_t(from.y + y) * texture->width + from.x) * 4),
        std::size_t(size.x) * 4,
        rows.begin() +
            static_cast<std::ptrdiff_t>(std::size_t(y) * size.x * 4));

  writeTexture(
      m_context.queue(), gpu->texture.get(), from, size, rows.data(), 4);
  ++m_shadowTextures; // a see-through caster may be cut out by it
}

const WebGpuRenderer::GpuMaterial&
WebGpuRenderer::materialFor(const GpuMesh& mesh,
                            std::size_t index,
                            const Draw& draw) const
{
  if (index < draw.materialCount)
  {
    const uint32_t id = m_drawing->drawMaterials()[draw.firstMaterial + index];

    if (id > 0 && id <= m_materials.size() && m_materials[id - 1])
      return *m_materials[id - 1];
  }

  return (*mesh.sections)[index].material;
}

bool WebGpuRenderer::createPipelines()
{
  const WGPUDevice device = m_context.device();

  // Bind group layouts: the shadow pass reads only the frame uniforms; the
  // lit pass also samples the shadow map.
  const WGPUBindGroupLayoutEntry uniformEntry =
      wgpu::storageEntry(0,
                         WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                         WGPUBufferBindingType_Uniform);

  {
    // And the map (cascade) being drawn's view-projection, at a dynamic
    // offset.
    std::array<WGPUBindGroupLayoutEntry, 2> entries{};
    entries[0] = uniformEntry;
    entries[1] = wgpu::storageEntry(
        1, WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform);
    entries[1].buffer.hasDynamicOffset = true;
    entries[1].buffer.minBindingSize = sizeof(glm::mat4);
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_shadowLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  {
    // Then the point lights, each cluster's range of light indices, and the
    // indices.
    // And the point lights' cube shadow maps.
    // And a physical sky's: its reflections, their sampler, the sky, and the
    // BRDF table.
    // And ambient occlusion's map (read texel by texel).
    // And rain's overhead map (its streaks and splashes read it as they're
    // placed), and its heights.
    // And the projected decals, and their atlas's images and normal maps
    // (read with the sky's sampler).
    // And the grid of lit air. All but the decals are read at vertices too:
    // grass's far blades are lit there.
    std::array<WGPUBindGroupLayoutEntry, 18> entries{};
    entries[0] = uniformEntry;
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[1].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[2].sampler.type = WGPUSamplerBindingType_Comparison;
    entries[6].binding = 6;
    entries[6].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[6].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[6].texture.viewDimension = WGPUTextureViewDimension_CubeArray;

    for (uint32_t binding = 3; binding <= 5; ++binding)
      entries[binding] =
          wgpu::storageEntry(binding,
                             WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                             WGPUBufferBindingType_ReadOnlyStorage);

    for (const uint32_t binding : {7u, 9u, 10u})
    {
      entries[binding].binding = binding;
      entries[binding].visibility =
          WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
      entries[binding].texture.sampleType = WGPUTextureSampleType_Float;
      entries[binding].texture.viewDimension = WGPUTextureViewDimension_2D;
    }

    entries[8].binding = 8;
    entries[8].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[8].sampler.type = WGPUSamplerBindingType_Filtering;
    entries[11].binding = 11;
    entries[11].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[11].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[11].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[12].binding = 12;
    entries[12].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[12].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[12].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[13].binding = 13;
    entries[13].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[13].texture.sampleType = WGPUTextureSampleType_Uint;
    entries[13].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[14] = wgpu::storageEntry(
        14, WGPUShaderStage_Fragment, WGPUBufferBindingType_ReadOnlyStorage);

    entries[17].binding = 17;
    entries[17].visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[17].texture.sampleType = WGPUTextureSampleType_Float;
    entries[17].texture.viewDimension = WGPUTextureViewDimension_3D;

    for (const uint32_t binding : {15u, 16u})
    {
      entries[binding].binding = binding;
      entries[binding].visibility = WGPUShaderStage_Fragment;
      entries[binding].texture.sampleType = WGPUTextureSampleType_Float;
      entries[binding].texture.viewDimension = WGPUTextureViewDimension_2D;
    }

    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_litLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }

  // Bind groups. The shadow pass's is fixed for the renderer's lifetime (the
  // uniform buffer never changes); the lit pass's is rebuilt when the light
  // buffers grow.
  {
    std::array<WGPUBindGroupEntry, 2> entries{};
    entries[0].binding = 0;
    entries[0].buffer = m_frameUniforms.get();
    entries[0].size = sizeof(FrameUniforms);
    entries[1].binding = 1;
    entries[1].buffer = m_cascadeUniforms.get();
    entries[1].size = sizeof(glm::mat4);

    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_shadowLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_shadowBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));
  }
  // The point-shadow pass's group 0: the frame, and the face being drawn (at
  // a dynamic offset).
  {
    std::array<WGPUBindGroupLayoutEntry, 2> entries{};
    entries[0] = uniformEntry;
    entries[1] =
        wgpu::storageEntry(1,
                           WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                           WGPUBufferBindingType_Uniform);
    entries[1].buffer.hasDynamicOffset = true;
    entries[1].buffer.minBindingSize = sizeof(FaceUniforms);
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_pointShadowLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  // Grass's group 2: its grown blades, its settings, where it's flattened,
  // its maps (data for its material, coverage for its ground) and where the
  // list drawn starts among its blades.
  {
    std::array<WGPUBindGroupLayoutEntry, 11> entries{};
    const WGPUShaderStage both =
        WGPUShaderStage_Vertex | WGPUShaderStage_Fragment;
    entries[0] =
        wgpu::storageEntry(0, both, WGPUBufferBindingType_ReadOnlyStorage);
    entries[1] = wgpu::storageEntry(1, both, WGPUBufferBindingType_Uniform);
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Vertex;
    entries[2].texture.sampleType = WGPUTextureSampleType_Float;
    entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[3].binding = 3;
    entries[3].visibility = both;
    entries[3].sampler.type = WGPUSamplerBindingType_Filtering;
    entries[4].binding = 4;
    entries[4].visibility = both;
    entries[4].texture.sampleType = WGPUTextureSampleType_Float;
    entries[4].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[5].binding = 5;
    entries[5].visibility = WGPUShaderStage_Fragment;
    entries[5].texture.sampleType = WGPUTextureSampleType_Float;
    entries[5].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[6] = wgpu::storageEntry(
        7, WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform);
    // Its ground's terrain's splat map (its ground past the maps).
    entries[7].binding = 8;
    entries[7].visibility = WGPUShaderStage_Fragment;
    entries[7].texture.sampleType = WGPUTextureSampleType_Float;
    entries[7].texture.viewDimension = WGPUTextureViewDimension_2D;
    // Its ground's deformation window (blades stand in its ruts).
    entries[8].binding = 9;
    entries[8].visibility = both;
    entries[8].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[8].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    // Its vigour field (its ground's, at its vertices).
    entries[9].binding = 10;
    entries[9].visibility = WGPUShaderStage_Vertex;
    entries[9].texture.sampleType = WGPUTextureSampleType_Float;
    entries[9].texture.viewDimension = WGPUTextureViewDimension_2D;
    // And, counting (SFS_GRASS_STATS), the fragments each pixel shades.
    entries[10] = wgpu::storageEntry(
        6, WGPUShaderStage_Fragment, WGPUBufferBindingType_Storage);
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = m_grassStats && m_grassStats->pixels ? 11 : 10;
    desc.entries = entries.data();
    m_grassLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  // Growing grass: its settings, ground and maps in, its blades and their
  // draws out.
  {
    std::array<WGPUBindGroupLayoutEntry, 12> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Compute;
    entries[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Compute;
    entries[2].texture.sampleType = WGPUTextureSampleType_Float;
    entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[3].binding = 3;
    entries[3].visibility = WGPUShaderStage_Compute;
    entries[3].sampler.type = WGPUSamplerBindingType_Filtering;
    entries[4] = wgpu::storageEntry(
        4, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    entries[5] = wgpu::storageEntry(
        5, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    entries[6] = wgpu::storageEntry(
        6, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    entries[7] = wgpu::storageEntry(
        7, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);

    // Its maps as they are now, where they're cut, their data and its vigour
    // field (growImages()).
    for (uint32_t i = 0; i < 4; ++i)
    {
      entries[8 + i].binding = 13 + i;
      entries[8 + i].visibility = WGPUShaderStage_Compute;
      entries[8 + i].texture.sampleType = WGPUTextureSampleType_Float;
      entries[8 + i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }

    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_grassGrowLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));

    ValidationScope scope(m_context);
    const wgpu::ShaderModule module(wgpu::makeShader(
        device, std::string(shaders::meshGrassGrowWgsl).c_str(), "grass grow"));
    const WGPUBindGroupLayout groups[] = {m_grassGrowLayout.get()};
    WGPUPipelineLayoutDescriptor layoutDesc = {};
    layoutDesc.bindGroupLayoutCount = 1;
    layoutDesc.bindGroupLayouts = groups;
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
    WGPUComputePipelineDescriptor pipeline = {};
    pipeline.layout = layout.get();
    pipeline.compute.module = module.get();
    pipeline.compute.entryPoint = wgpu::sv("cs_main");
    pipeline.label = wgpu::sv("grass grow");
    m_grassGrowPipeline.reset(
        wgpuDeviceCreateComputePipeline(device, &pipeline));

    if (const std::optional<std::string> error = scope.end())
    {
      LOG_ERROR("The \"grass grow\" pipeline doesn't build: " + *error);
      m_grassGrowPipeline.reset();
    }

    // From tiles kept built: as much again, then the tiles (those to build,
    // then those to grow from), their kept blades, how many each has (and
    // lists this frame), and which list each of the frame's blades is in.
    std::array<WGPUBindGroupLayoutEntry, 17> tiled{};
    std::copy(entries.begin(), entries.end(), tiled.begin());
    tiled[12] = wgpu::storageEntry(
        8, WGPUShaderStage_Compute, WGPUBufferBindingType_ReadOnlyStorage);
    tiled[13] = wgpu::storageEntry(
        9, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    tiled[14] = wgpu::storageEntry(
        10, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    tiled[15] = wgpu::storageEntry(
        11, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    // And the farthest depths over the screen's blocks (ensureGrassCulling()).
    tiled[16].binding = 12;
    tiled[16].visibility = WGPUShaderStage_Compute;
    tiled[16].texture.sampleType = WGPUTextureSampleType_Uint;
    tiled[16].texture.viewDimension = WGPUTextureViewDimension_2D;
    desc.entryCount = tiled.size();
    desc.entries = tiled.data();
    m_grassTileLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
    ValidationScope tileScope(m_context);
    const WGPUBindGroupLayout tileGroups[] = {m_grassTileLayout.get()};
    layoutDesc.bindGroupLayouts = tileGroups;
    const wgpu::PipelineLayout tileLayout(
        wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
    pipeline.layout = tileLayout.get();
    pipeline.compute.entryPoint = wgpu::sv("cs_build");
    pipeline.label = wgpu::sv("grass tiles: build");
    m_grassBuildPipeline.reset(
        wgpuDeviceCreateComputePipeline(device, &pipeline));
    pipeline.compute.entryPoint = wgpu::sv("cs_count");
    pipeline.label = wgpu::sv("grass tiles: count");
    m_grassCountPipeline.reset(
        wgpuDeviceCreateComputePipeline(device, &pipeline));
    pipeline.compute.entryPoint = wgpu::sv("cs_order");
    pipeline.label = wgpu::sv("grass tiles: order");
    m_grassOrderPipeline.reset(
        wgpuDeviceCreateComputePipeline(device, &pipeline));
    pipeline.compute.entryPoint = wgpu::sv("cs_grow");
    pipeline.label = wgpu::sv("grass tiles: grow");
    m_grassTilePipeline.reset(
        wgpuDeviceCreateComputePipeline(device, &pipeline));

    if (const std::optional<std::string> error = tileScope.end())
    {
      LOG_ERROR("The \"grass tiles\" pipelines don't build: " + *error);
      m_grassBuildPipeline.reset();
      m_grassCountPipeline.reset();
      m_grassOrderPipeline.reset();
      m_grassTilePipeline.reset();
    }
  }
  // The farthest depths over the screen's blocks, for leaving out grass
  // hidden behind what's drawn opaque (grassCulling.wgsl): a level a pass,
  // from what it reads (with its settings); and a 1 x 1 of them till there's
  // ambient occlusion's depth to work them out from.
  {
    std::array<WGPUBindGroupLayoutEntry, 3> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Fragment;
    entries[2].texture.sampleType = WGPUTextureSampleType_Uint;
    entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_grassCullingLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));

    ValidationScope scope(m_context);
    const wgpu::ShaderModule module(
        wgpu::makeShader(device,
                         std::string(shaders::grassCullingWgsl).c_str(),
                         "grass culling"));
    const WGPUBindGroupLayout groups[] = {m_grassCullingLayout.get()};
    WGPUPipelineLayoutDescriptor layoutDesc = {};
    layoutDesc.bindGroupLayoutCount = 1;
    layoutDesc.bindGroupLayouts = groups;
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
    WGPUColorTargetState color = {};
    color.format = GRASS_CULLING_FORMAT;
    color.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragment = {};
    fragment.module = module.get();
    fragment.entryPoint = wgpu::sv("fs_main");
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor pipeline = {};
    pipeline.layout = layout.get();
    pipeline.vertex.module = module.get();
    pipeline.vertex.entryPoint = wgpu::sv("vs_main");
    pipeline.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pipeline.primitive.cullMode = WGPUCullMode_None;
    pipeline.multisample.count = 1;
    pipeline.multisample.mask = 0xFFFFFFFFu;
    pipeline.fragment = &fragment;
    pipeline.label = wgpu::sv("grass culling");
    m_grassCullingPipeline.reset(
        wgpuDeviceCreateRenderPipeline(device, &pipeline));

    if (const std::optional<std::string> error = scope.end())
    {
      LOG_ERROR("The \"grass culling\" pipeline doesn't build: " + *error);
      m_grassCullingPipeline.reset();
    }

    // Reading the depths and normals, then each level the one before.
    m_grassCulling.params =
        makeBuffer(device,
                   2 * kFaceStride,
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    const std::array<glm::ivec4, 2> reading = {
        glm::ivec4(1, 0, 0, 0), glm::ivec4(0)};

    for (std::size_t i = 0; i < reading.size(); ++i)
      wgpuQueueWriteBuffer(m_context.queue(),
                           m_grassCulling.params.get(),
                           i * kFaceStride,
                           &reading[i],
                           sizeof(glm::ivec4));

    WGPUTextureDescriptor texture = {};
    texture.usage = WGPUTextureUsage_TextureBinding;
    texture.dimension = WGPUTextureDimension_2D;
    texture.size = {1, 1, 1};
    texture.format = GRASS_CULLING_FORMAT;
    texture.mipLevelCount = 1;
    texture.sampleCount = 1;
    m_grassCulling.none.reset(wgpuDeviceCreateTexture(device, &texture));
    m_grassCulling.noneView.reset(
        wgpuTextureCreateView(m_grassCulling.none.get(), nullptr));
    m_grassCulling.all.reset(
        wgpuTextureCreateView(m_grassCulling.none.get(), nullptr));
  }
  // Finding puddles (puddles.wgsl): its settings, the ground, its
  // deformation and the last pass's work in, the next's work and the puddle
  // map out, then how fast they fill; a pipeline a pass.
  {
    std::array<WGPUBindGroupLayoutEntry, 7> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform);

    for (uint32_t binding = 1; binding <= 3; ++binding)
    {
      entries[binding].binding = binding;
      entries[binding].visibility = WGPUShaderStage_Compute;
      entries[binding].texture.sampleType =
          WGPUTextureSampleType_UnfilterableFloat;
      entries[binding].texture.viewDimension =
          binding == 2 ? WGPUTextureViewDimension_2DArray
                       : WGPUTextureViewDimension_2D;
    }

    const WGPUTextureFormat outputs[] = {
        WGPUTextureFormat_RG32Float, WGPUTextureFormat_RGBA8Unorm};

    for (uint32_t i = 0; i < 2; ++i)
    {
      WGPUBindGroupLayoutEntry& entry = entries[4 + i];
      entry.binding = 4 + i;
      entry.visibility = WGPUShaderStage_Compute;
      entry.storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
      entry.storageTexture.format = outputs[i];
      entry.storageTexture.viewDimension = WGPUTextureViewDimension_2D;
    }

    entries[6].binding = 6;
    entries[6].visibility = WGPUShaderStage_Compute;
    entries[6].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[6].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_puddleLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));

    ValidationScope scope(m_context);
    const wgpu::ShaderModule module(wgpu::makeShader(
        device, std::string(shaders::puddlesWgsl).c_str(), "puddles"));
    const WGPUBindGroupLayout groups[] = {m_puddleLayout.get()};
    WGPUPipelineLayoutDescriptor layoutDesc = {};
    layoutDesc.bindGroupLayoutCount = 1;
    layoutDesc.bindGroupLayouts = groups;
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
    static constexpr const char* PASSES[] = {"cs_height",
                                             "cs_spreadX",
                                             "cs_spreadY",
                                             "cs_closeX",
                                             "cs_closeY",
                                             "cs_puddles"};

    for (std::size_t i = 0; i < m_puddlePipelines.size(); ++i)
    {
      WGPUComputePipelineDescriptor pipeline = {};
      pipeline.layout = layout.get();
      pipeline.compute.module = module.get();
      pipeline.compute.entryPoint = wgpu::sv(PASSES[i]);
      const std::string label = std::string("puddles: ") + PASSES[i];
      pipeline.label = wgpu::sv(label.c_str());
      m_puddlePipelines[i].reset(
          wgpuDeviceCreateComputePipeline(device, &pipeline));
    }

    if (const std::optional<std::string> error = scope.end())
    {
      LOG_ERROR("The \"puddles\" pipelines don't build: " + *error);

      for (wgpu::ComputePipeline& pipeline : m_puddlePipelines)
        pipeline.reset();
    }
  }
  // Grass into the sun's shadow: group 1 its blades, those casting, its
  // settings and where it's flattened. Depth only (no fragment stage), biased
  // as meshes are.
  {
    std::array<WGPUBindGroupLayoutEntry, 6> entries{};

    for (uint32_t binding = 0; binding <= 1; ++binding)
      entries[binding] =
          wgpu::storageEntry(binding,
                             WGPUShaderStage_Vertex,
                             WGPUBufferBindingType_ReadOnlyStorage);

    entries[5].binding = 5;
    entries[5].visibility = WGPUShaderStage_Vertex;
    entries[5].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[5].texture.viewDimension = WGPUTextureViewDimension_2DArray;
    entries[2] = wgpu::storageEntry(
        2, WGPUShaderStage_Vertex, WGPUBufferBindingType_Uniform);
    entries[3].binding = 3;
    entries[3].visibility = WGPUShaderStage_Vertex;
    entries[3].texture.sampleType = WGPUTextureSampleType_Float;
    entries[3].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[4].binding = 4;
    entries[4].visibility = WGPUShaderStage_Vertex;
    entries[4].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_grassShadowLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));

    ValidationScope scope(m_context);
    const wgpu::ShaderModule module(wgpu::makeShader(
        device, shaders::grassShadowPass().c_str(), "grass shadow"));
    const std::array<WGPUBindGroupLayout, 2> groups = {
        m_shadowLayout.get(), m_grassShadowLayout.get()};
    WGPUPipelineLayoutDescriptor layoutDesc = {};
    layoutDesc.bindGroupLayoutCount = groups.size();
    layoutDesc.bindGroupLayouts = groups.data();
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
    WGPUDepthStencilState depth = depthState(true, WGPUCompareFunction_Less);
    depth.depthBias = 2;
    depth.depthBiasSlopeScale = 2.0f;
    WGPURenderPipelineDescriptor pipeline = {};
    pipeline.layout = layout.get();
    pipeline.vertex.module = module.get();
    pipeline.vertex.entryPoint = wgpu::sv("vs_main");
    pipeline.primitive.topology = WGPUPrimitiveTopology_TriangleStrip;
    pipeline.primitive.frontFace = WGPUFrontFace_CCW;
    pipeline.primitive.cullMode = WGPUCullMode_None;
    pipeline.depthStencil = &depth;
    pipeline.multisample.count = 1;
    pipeline.multisample.mask = 0xFFFFFFFFu;
    pipeline.label = wgpu::sv("grass shadow");
    m_grassShadowPipeline.reset(
        wgpuDeviceCreateRenderPipeline(device, &pipeline));

    if (const std::optional<std::string> error = scope.end())
    {
      LOG_ERROR("The \"grass shadow\" pipeline doesn't build: " + *error);
      m_grassShadowPipeline.reset();
    }
  }

  // A physical sky's (failing, logged: its flat colour behind, its diffuse
  // light for reflections).
  if (!createSkyResources())
    LOG_ERROR("A physical sky's passes don't build: it draws without its "
              "reflections");

  ensurePointShadowMaps(1, 16); // until a light needs more
  makeDecalAtlas(1);            // until a game's projected decals need one
  ensureLightBuffers(1, 1, 1, 1);

  if (!createPostPipelines() || !createUiPipeline())
    return false;

  m_standard = buildSurface("standard",
                            std::string(shaders::meshStandardSurfaceWgsl),
                            standardMaterialLayout(false));

  return m_shadowLayout && m_litLayout && m_shadowBindings && m_litBindings &&
         m_standard;
}

wgpu::BindGroupLayout WebGpuRenderer::standardMaterialLayout(bool vertexToo)
{
  const WGPUDevice device = m_context.device();
  // Group 1 of the standard surface's pipelines: the section's material (its
  // parameters seen by the vertex stage too for a surface that moves its
  // vertices by them, as foliage's does).
  std::array<WGPUBindGroupLayoutEntry, 5> entries{};
  entries[0].binding = 0; // base colour texture
  entries[0].visibility = WGPUShaderStage_Fragment;
  entries[0].texture.sampleType = WGPUTextureSampleType_Float;
  entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
  entries[1].binding = 1; // its sampler
  entries[1].visibility = WGPUShaderStage_Fragment;
  entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
  entries[2].binding = 2; // metallic-roughness texture
  entries[2].visibility = WGPUShaderStage_Fragment;
  entries[2].texture.sampleType = WGPUTextureSampleType_Float;
  entries[2].texture.viewDimension = WGPUTextureViewDimension_2D;
  entries[3] = wgpu::storageEntry(
      3,
      vertexToo ? WGPUShaderStage_Vertex | WGPUShaderStage_Fragment
                : WGPUShaderStage_Fragment,
      WGPUBufferBindingType_Uniform);
  entries[4].binding = 4; // normal map
  entries[4].visibility = WGPUShaderStage_Fragment;
  entries[4].texture.sampleType = WGPUTextureSampleType_Float;
  entries[4].texture.viewDimension = WGPUTextureViewDimension_2D;
  WGPUBindGroupLayoutDescriptor layout = {};
  layout.entryCount = entries.size();
  layout.entries = entries.data();
  return wgpu::BindGroupLayout(
      wgpuDeviceCreateBindGroupLayout(device, &layout));
}

bool WebGpuRenderer::foliageSurface()
{
  if (!m_foliage && !m_foliageBroken)
  {
    m_foliage = buildSurface("foliage",
                             std::string(shaders::meshFoliageSurfaceWgsl),
                             standardMaterialLayout(true));

    if (!m_foliage)
    {
      LOG_ERROR("The foliage surface doesn't build: trees draw with the "
                "standard one");
      m_foliageBroken = true;
    }
  }

  return m_foliage != nullptr;
}

std::shared_ptr<WebGpuRenderer::Surface>
WebGpuRenderer::buildSurface(std::string name,
                             const std::string& surfaceWgsl,
                             wgpu::BindGroupLayout materialLayout)
{
  const WGPUDevice device = m_context.device();

  if (!materialLayout)
    return nullptr;

  ValidationScope scope(m_context);

  const MeshVertexLayouts layouts;
  // Group 0: the frame (and, lit, the shadow map); group 1: the section's
  // material.
  const auto pipelineLayout = [&](WGPUBindGroupLayout frame)
  {
    const std::array<WGPUBindGroupLayout, 2> groups = {
        frame, materialLayout.get()};
    WGPUPipelineLayoutDescriptor desc = {};
    desc.bindGroupLayoutCount = groups.size();
    desc.bindGroupLayouts = groups.data();
    return wgpu::PipelineLayout(wgpuDeviceCreatePipelineLayout(device, &desc));
  };

  auto surface = std::make_shared<Surface>();
  surface->name = std::move(name);
  surface->wgsl = surfaceWgsl;
  surface->timed = surfaceWgsl.find("time") != std::string::npos;
  const auto label = [&](const char* what)
  { return surface->name + " surface: " + what; };

  // Shadow pipeline: depth only, with a fragment stage that cuts out where a
  // masked or see-through material isn't solid. No culling, so open meshes
  // (planes, roof undersides) still cast; slope-scaled bias keeps sloped faces
  // clean.
  {
    const std::string shadowLabel = label("shadow");
    const wgpu::ShaderModule module(wgpu::makeShader(
        device,
        shaders::meshPass(surfaceWgsl, shaders::meshShadowWgsl).c_str(),
        shadowLabel.c_str()));
    const wgpu::PipelineLayout layout = pipelineLayout(m_shadowLayout.get());

    WGPUDepthStencilState depth = depthState(true, WGPUCompareFunction_Less);
    depth.depthBias = 2;
    depth.depthBiasSlopeScale = 2.0f;

    WGPUFragmentState fragment = {};
    fragment.module = module.get();
    fragment.entryPoint = wgpu::sv("fs_main");
    fragment.targetCount = 0;

    WGPURenderPipelineDescriptor desc = {};
    desc.layout = layout.get();
    desc.vertex.module = module.get();
    desc.vertex.entryPoint = wgpu::sv("vs_main");
    desc.vertex.bufferCount = layouts.buffers.size();
    desc.vertex.buffers = layouts.buffers.data();
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.frontFace = WGPUFrontFace_CCW;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.depthStencil = &depth;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &fragment;
    desc.label = wgpu::sv(shadowLabel.c_str());
    surface->shadow.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  }

  // Point-light shadow pipeline: as the sun's, but it writes each surface's
  // distance from the light as its depth (so no depth bias: the lit pass
  // offsets instead).
  {
    const std::string shadowLabel = label("point shadow");
    const wgpu::ShaderModule module(wgpu::makeShader(
        device,
        shaders::meshPass(surfaceWgsl, shaders::meshPointShadowWgsl).c_str(),
        shadowLabel.c_str()));
    const wgpu::PipelineLayout layout =
        pipelineLayout(m_pointShadowLayout.get());

    const WGPUDepthStencilState depth =
        depthState(true, WGPUCompareFunction_Less);

    WGPUFragmentState fragment = {};
    fragment.module = module.get();
    fragment.entryPoint = wgpu::sv("fs_main");
    fragment.targetCount = 0;

    WGPURenderPipelineDescriptor desc = {};
    desc.layout = layout.get();
    desc.vertex.module = module.get();
    desc.vertex.entryPoint = wgpu::sv("vs_main");
    desc.vertex.bufferCount = layouts.buffers.size();
    desc.vertex.buffers = layouts.buffers.data();
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.frontFace = WGPUFrontFace_CCW;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.depthStencil = &depth;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &fragment;
    desc.label = wgpu::sv(shadowLabel.c_str());
    surface->pointShadow.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  }

  // Lit pipelines: back faces culled (but for double-sided materials). Opaque
  // ones test and write depth; see-through ones test it, blend over what's
  // there and leave depth alone.
  {
    const wgpu::ShaderModule module(wgpu::makeShader(
        device,
        shaders::meshPass(
            surfaceWgsl, shaders::litPass(shaders::meshLitVertexWgsl))
            .c_str(),
        label("lit").c_str()));
    const wgpu::PipelineLayout layout = pipelineLayout(m_litLayout.get());

    // How a pipeline puts its colour down: over what's there, blended by
    // alpha, or added to it.
    enum class Blending
    {
      None,
      Alpha,
      Add,
    };
    const auto build = [&](Blending kind, WGPUCullMode cull, const char* what)
    {
      const bool blend = kind != Blending::None;
      const WGPUDepthStencilState depth =
          depthState(!blend, WGPUCompareFunction_Less);

      // Colour blends by alpha; the target's alpha stays 1 (the editor shows
      // the viewport as an image, which a lower alpha would let show through).
      WGPUBlendState blending = {};
      blending.color = {WGPUBlendOperation_Add,
                        WGPUBlendFactor_SrcAlpha,
                        kind == Blending::Add
                            ? WGPUBlendFactor_One
                            : WGPUBlendFactor_OneMinusSrcAlpha};
      blending.alpha = {
          WGPUBlendOperation_Add, WGPUBlendFactor_Zero, WGPUBlendFactor_One};

      WGPUColorTargetState color = {};
      color.format = SCENE_FORMAT;
      color.writeMask = WGPUColorWriteMask_All;
      color.blend = blend ? &blending : nullptr;

      WGPUFragmentState fragment = {};
      fragment.module = module.get();
      fragment.entryPoint = wgpu::sv("fs_main");
      fragment.targetCount = 1;
      fragment.targets = &color;

      WGPURenderPipelineDescriptor desc = {};
      desc.layout = layout.get();
      desc.vertex.module = module.get();
      desc.vertex.entryPoint = wgpu::sv("vs_main");
      desc.vertex.bufferCount = layouts.buffers.size();
      desc.vertex.buffers = layouts.buffers.data();
      desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
      desc.primitive.frontFace = WGPUFrontFace_CCW;
      desc.primitive.cullMode = cull;
      desc.depthStencil = &depth;
      desc.multisample.count = m_sampleCount;
      desc.multisample.mask = 0xFFFFFFFFu;
      desc.fragment = &fragment;
      const std::string pipelineLabel = label(what);
      desc.label = wgpu::sv(pipelineLabel.c_str());
      return wgpu::RenderPipeline(
          wgpuDeviceCreateRenderPipeline(device, &desc));
    };
    surface->lit = build(Blending::None, WGPUCullMode_Back, "lit");
    surface->blend = build(Blending::Alpha, WGPUCullMode_Back, "blend");
    surface->additive = build(Blending::Add, WGPUCullMode_Back, "additive");
    surface->litTwoSided =
        build(Blending::None, WGPUCullMode_None, "lit two-sided");
    surface->blendTwoSided =
        build(Blending::Alpha, WGPUCullMode_None, "blend two-sided");
    surface->additiveTwoSided =
        build(Blending::Add, WGPUCullMode_None, "additive two-sided");
  }

  if (const std::optional<std::string> error = scope.end())
  {
    LOG_ERROR("The " + surface->name +
              " surface's pipelines don't build: " + *error);
    return nullptr;
  }

  if (!surface->shadow || !surface->lit || !surface->blend ||
      !surface->additive || !surface->litTwoSided || !surface->blendTwoSided ||
      !surface->additiveTwoSided || !surface->pointShadow)
    return nullptr;

  surface->materialLayout = std::move(materialLayout);
  return surface;
}

std::shared_ptr<const WebGpuRenderer::Surface>
WebGpuRenderer::graphSurface(const materialGraph::MaterialShader& shader,
                             AlphaMode mode)
{
  const std::string wgsl = shaders::graphSurface(shader, mode);

  if (const auto it = m_surfaces.find(wgsl); it != m_surfaces.end())
    if (std::shared_ptr<const Surface> live = it->second.lock())
      return live;

  if (m_brokenSurfaces.contains(wgsl))
    return nullptr;

  std::shared_ptr<const Surface> surface = buildSurface(
      "material graph",
      wgsl,
      graphMaterialLayout(m_context.device(), shader.textureCount()));

  if (!surface)
  {
    m_brokenSurfaces.insert(wgsl);
    return nullptr;
  }

  // Forget surfaces no material uses any more.
  std::erase_if(
      m_surfaces, [](const auto& entry) { return entry.second.expired(); });
  m_surfaces[wgsl] = surface;
  return surface;
}

void WebGpuRenderer::ensureTargets()
{
  if (m_depth && m_depthSize == m_sceneSize)
    return;

  const WGPUDevice device = m_context.device();

  // Multisampled, as the lit pass draws; depth of field reads it after.
  m_depthView = makeDepthTexture(
      device,
      m_sceneSize,
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding,
      m_depth,
      m_sampleCount);
  m_depthSize = m_sceneSize;

  const auto colorTexture = [&](glm::ivec2 size, wgpu::Texture& texture)
  {
    WGPUTextureDescriptor desc = {};
    // (Copied between: temporal anti-aliasing's blend back over the scene.)
    desc.usage = WGPUTextureUsage_RenderAttachment |
                 WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc |
                 WGPUTextureUsage_CopyDst;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {
        static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
    desc.format = SCENE_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    texture.reset(wgpuDeviceCreateTexture(device, &desc));
    return wgpu::TextureView(wgpuTextureCreateView(texture.get(), nullptr));
  };
  m_sceneView = colorTexture(m_sceneSize, m_scene);
  // What the lit pass draws into, a few samples a pixel, resolved into that.
  const auto multisampled = [&](wgpu::Texture& texture)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_RenderAttachment;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {static_cast<uint32_t>(m_sceneSize.x),
                 static_cast<uint32_t>(m_sceneSize.y),
                 1};
    desc.format = SCENE_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = m_sampleCount;
    texture.reset(wgpuDeviceCreateTexture(device, &desc));
    return wgpu::TextureView(wgpuTextureCreateView(texture.get(), nullptr));
  };
  m_sceneSamplesView = multisampled(m_sceneSamples);

  // Bloom's levels, each half the last.
  m_bloom.clear();
  glm::ivec2 size = m_sceneSize;

  while (static_cast<int>(m_bloom.size()) < BLOOM_LEVELS)
  {
    size = glm::max(size / 2, glm::ivec2(1));

    if (!m_bloom.empty() && std::min(size.x, size.y) < BLOOM_SMALLEST)
      break;

    BloomLevel& level = m_bloom.emplace_back();
    level.size = size;
    level.view = colorTexture(size, level.texture);
  }

  // Each pass's parameters and bindings: a source, the sampler, the
  // parameters and (only the composite reads it) the glow.
  const std::shared_ptr<GpuTexture> black =
      solidTexture(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
  const auto bindings =
      [&](WGPUTextureView source, wgpu::Buffer& params, WGPUTextureView glow)
  {
    params = makeBuffer(device,
                        sizeof(PostUniforms),
                        WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    std::array<WGPUBindGroupEntry, 5> entries{};
    entries[0].binding = 0;
    entries[0].textureView = source;
    entries[1].binding = 1;
    entries[1].sampler = m_clampSampler.get();
    entries[2].binding = 2;
    entries[2].buffer = params.get();
    entries[2].size = sizeof(PostUniforms);
    entries[3].binding = 3;
    entries[3].textureView = glow;
    entries[4].binding = 4;
    entries[4].textureView = m_exposureView[0].get();
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_postLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    return wgpu::BindGroup(wgpuDeviceCreateBindGroup(device, &desc));
  };

  for (std::size_t i = 0; i < m_bloom.size(); ++i)
  {
    BloomLevel& level = m_bloom[i];
    level.down =
        bindings(i == 0 ? m_sceneView.get() : m_bloom[i - 1].view.get(),
                 level.downParams,
                 black->view.get());

    if (i + 1 < m_bloom.size())
      level.up = bindings(
          m_bloom[i + 1].view.get(), level.upParams, black->view.get());
  }

  m_compositeBindings =
      bindings(m_sceneView.get(),
               m_compositeParams,
               m_bloom.empty() ? black->view.get() : m_bloom[0].view.get());

  // Depth of field: its targets, and the passes' bindings (a source, the
  // sampler, the parameters, the depth, and the far and near blur laid over
  // the scene, or the tiles the near one is gathered by).
  const glm::ivec2 half = glm::max(m_sceneSize / 2, glm::ivec2(1));
  const int tile = focusTileSize(m_sceneSize);
  const glm::ivec2 tiles = (half + tile - 1) / tile;
  // (The last lays them over the scene itself.)
  const std::array<glm::ivec2, FocusCombine> focusSizes = {
      half, tiles, tiles, half, half};

  for (std::size_t i = 0; i < focusSizes.size(); ++i)
    m_focus[i].view = colorTexture(focusSizes[i], m_focus[i].target);

  m_focusParams = makeBuffer(device,
                             sizeof(FocusUniforms),
                             WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  const auto focusBindings = [&](WGPUTextureView source,
                                 WGPUTextureView farBlur,
                                 WGPUTextureView nearBlur)
  {
    std::array<WGPUBindGroupEntry, 6> entries{};
    entries[0].binding = 0;
    entries[0].textureView = source;
    entries[1].binding = 1;
    entries[1].sampler = m_clampSampler.get();
    entries[2].binding = 2;
    entries[2].buffer = m_focusParams.get();
    entries[2].size = sizeof(FocusUniforms);
    entries[3].binding = 3;
    entries[3].textureView = m_depthView.get();
    entries[4].binding = 4;
    entries[4].textureView = farBlur;
    entries[5].binding = 5;
    entries[5].textureView = nearBlur;
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_focusLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    return wgpu::BindGroup(wgpuDeviceCreateBindGroup(device, &desc));
  };

  if (m_capabilities.depthOfField)
  {
    const WGPUTextureView none = black->view.get();
    const WGPUTextureView halved = m_focus[FocusPrepare].view.get();
    m_focus[FocusPrepare].bindings =
        focusBindings(m_sceneView.get(), none, none);
    m_focus[FocusTiles].bindings = focusBindings(halved, none, none);
    m_focus[FocusSpread].bindings =
        focusBindings(m_focus[FocusTiles].view.get(), none, none);
    m_focus[FocusFar].bindings = focusBindings(halved, none, none);
    m_focus[FocusNear].bindings =
        focusBindings(halved, m_focus[FocusSpread].view.get(), none);
    m_focus[FocusCombine].bindings =
        focusBindings(m_focus[FocusSpread].view.get(),
                      m_focus[FocusFar].view.get(),
                      m_focus[FocusNear].view.get());
  }

  // Auto exposure's metering: the scene, and last frame's correction.
  {
    std::array<WGPUBindGroupEntry, 4> entries{};
    entries[0].binding = 0;
    entries[0].textureView = m_sceneView.get();
    entries[1].binding = 1;
    entries[1].textureView = m_exposureView[1].get();
    entries[2].binding = 2;
    entries[2].buffer = m_exposureParams.get();
    entries[2].size = sizeof(ExposureUniforms);
    entries[3].binding = 3;
    entries[3].textureView = m_exposureView[0].get();
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_exposureLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_exposureBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));
  }
  // Temporal anti-aliasing: two blends, each reading the other as its
  // history; none yet at this size.
  m_taaPrevious.reset();

  if (m_taaPipeline)
    for (std::size_t i = 0; i < m_taa.size(); ++i)
    {
      m_taaView[i] = colorTexture(m_sceneSize, m_taa[i]);
    }

  if (m_taaPipeline)
    for (std::size_t i = 0; i < m_taa.size(); ++i)
    {
      std::array<WGPUBindGroupEntry, 5> entries{};
      entries[0].binding = 0;
      entries[0].textureView = m_sceneView.get();
      entries[1].binding = 1;
      entries[1].textureView = m_taaView[1 - i].get();
      entries[2].binding = 2;
      entries[2].textureView = m_depthView.get();
      entries[3].binding = 3;
      entries[3].sampler = m_clampSampler.get();
      entries[4].binding = 4;
      entries[4].buffer = m_taaParams.get();
      entries[4].size = sizeof(TaaUniforms);
      WGPUBindGroupDescriptor desc = {};
      desc.layout = m_taaLayout.get();
      desc.entryCount = entries.size();
      desc.entries = entries.data();
      m_taaBindings[i].reset(wgpuDeviceCreateBindGroup(device, &desc));
    }
}

void WebGpuRenderer::ensureLightBuffers(std::size_t lights,
                                        std::size_t clusters,
                                        std::size_t indices,
                                        std::size_t decals)
{
  // Grown geometrically (never empty: storage bindings need some size).
  const auto grow = [&](wgpu::Buffer& buffer,
                        std::size_t& capacity,
                        std::size_t wanted,
                        std::size_t elementSize)
  {
    if (buffer && wanted <= capacity)
      return false;

    capacity = std::max({wanted, capacity * 2, std::size_t{64}});
    buffer = makeBuffer(m_context.device(),
                        capacity * elementSize,
                        WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    return true;
  };
  bool grew =
      grow(m_lightBuffer, m_lightCapacity, lights, sizeof(GpuPointLight));
  grew |= grow(m_clusterRangeBuffer,
               m_clusterRangeCapacity,
               clusters,
               sizeof(glm::uvec4));
  grew |= grow(
      m_clusterIndexBuffer, m_clusterIndexCapacity, indices, sizeof(uint32_t));
  grew |= grow(m_decalBuffer, m_decalCapacity, decals, sizeof(GpuDecal));

  if (grew)
    rebuildLitBindings();
}

bool WebGpuRenderer::makeDecalAtlas(uint32_t size)
{
  const uint32_t most = std::min(8192u, m_context.maxTextureSize());
  const uint32_t across = std::clamp(size, 1u, most);
  // As many mip levels as it has room for, at most the atlas's.
  uint32_t levels = 1;

  while (levels < DECAL_ATLAS_LEVELS && (across >> levels) > 0)
    ++levels;

  const auto make = [&](WGPUTextureFormat format)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {across, across, 1};
    desc.format = format;
    desc.mipLevelCount = levels;
    desc.sampleCount = 1;
    GpuImage image;
    image.texture.reset(wgpuDeviceCreateTexture(m_context.device(), &desc));

    if (image.texture)
      image.view.reset(wgpuTextureCreateView(image.texture.get(), nullptr));

    image.size = glm::ivec2(static_cast<int>(across));
    return image;
  };
  GpuImage images = make(WGPUTextureFormat_RGBA8UnormSrgb);
  GpuImage normals = make(WGPUTextureFormat_RGBA8Unorm);

  if (!images.view || !normals.view)
  {
    LOG_ERROR("The decal atlas couldn't be made: projected decals aren't "
              "drawn");
    return false;
  }

  m_decalImages = std::move(images);
  m_decalNormals = std::move(normals);
  m_decalAtlasLevels = levels;
  return true;
}

void WebGpuRenderer::rebuildLitBindings()
{
  m_feedLitBindings.reset(); // (a camera feed's made again when it's drawn)

  // Not until the light buffers and shadow maps are all there.
  if (!m_lightBuffer || !m_clusterRangeBuffer || !m_clusterIndexBuffer ||
      !m_pointShadowCubes || !m_skyReflections.view || !m_brdfTableView ||
      !m_noOcclusionView || !m_rainMapView || !m_rainHeightsView ||
      !m_decalBuffer || !m_decalImages.view || !m_decalNormals.view ||
      !m_noAirView)
    return;

  m_litBindings = makeLitBindings(m_frameUniforms.get(),
                                  m_clusterRangeBuffer.get(),
                                  m_clusterRangeCapacity * sizeof(glm::uvec4),
                                  m_clusterIndexBuffer.get(),
                                  m_clusterIndexCapacity * sizeof(uint32_t),
                                  m_occlusion.occlusionView
                                      ? m_occlusion.occlusionView.get()
                                      : m_noOcclusionView.get());
  bindAirLight();
}

wgpu::BindGroup WebGpuRenderer::makeLitBindings(WGPUBuffer frameUniforms,
                                                WGPUBuffer ranges,
                                                uint64_t rangeBytes,
                                                WGPUBuffer indices,
                                                uint64_t indexBytes,
                                                WGPUTextureView occlusion)
{
  std::array<WGPUBindGroupEntry, 18> entries{};
  entries[0].binding = 0;
  entries[0].buffer = frameUniforms;
  entries[0].size = sizeof(FrameUniforms);
  entries[1].binding = 1;
  entries[1].textureView = m_shadowView.get();
  entries[2].binding = 2;
  entries[2].sampler = m_shadowSampler.get();
  entries[3].binding = 3;
  entries[3].buffer = m_lightBuffer.get();
  entries[3].size = m_lightCapacity * sizeof(GpuPointLight);
  entries[4].binding = 4;
  entries[4].buffer = ranges;
  entries[4].size = rangeBytes;
  entries[5].binding = 5;
  entries[5].buffer = indices;
  entries[5].size = indexBytes;
  entries[6].binding = 6;
  entries[6].textureView = m_pointShadowCubes.get();
  entries[7].binding = 7;
  entries[7].textureView = m_skyReflections.view.get();
  entries[8].binding = 8;
  entries[8].sampler = m_skySampler.get();
  entries[9].binding = 9;
  entries[9].textureView = m_skyRadiance.view.get();
  entries[10].binding = 10;
  entries[10].textureView = m_brdfTableView.get();
  entries[11].binding = 11;
  entries[11].textureView = occlusion;
  entries[12].binding = 12;
  entries[12].textureView = m_rainMapView.get();
  entries[13].binding = 13;
  entries[13].textureView = m_rainHeightsView.get();
  entries[14].binding = 14;
  entries[14].buffer = m_decalBuffer.get();
  entries[14].size = m_decalCapacity * sizeof(GpuDecal);
  entries[15].binding = 15;
  entries[15].textureView = m_decalImages.view.get();
  entries[16].binding = 16;
  entries[16].textureView = m_decalNormals.view.get();
  entries[17].binding = 17;
  entries[17].textureView =
      m_air.gatheredView ? m_air.gatheredView.get() : m_noAirView.get();

  WGPUBindGroupDescriptor desc = {};
  desc.layout = m_litLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  return wgpu::BindGroup(wgpuDeviceCreateBindGroup(m_context.device(), &desc));
}

void WebGpuRenderer::ensurePointShadowMaps(uint32_t lights, uint32_t resolution)
{
  // Room for a power of two of lights, so it's remade only now and then.
  uint32_t capacity = 1;

  while (capacity < lights && capacity < kMaxShadowedPointLights)
    capacity *= 2;

  resolution = std::clamp(resolution, 16u, 2048u);

  if (m_pointShadowMap && capacity <= m_pointShadowCapacity &&
      resolution == m_pointShadowResolution)
    return;

  capacity = std::max(capacity, m_pointShadowCapacity);
  const WGPUDevice device = m_context.device();

  WGPUTextureDescriptor texture = {};
  texture.usage = WGPUTextureUsage_RenderAttachment |
                  WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
  texture.dimension = WGPUTextureDimension_2D;
  texture.size = {resolution, resolution, capacity * 6};
  texture.format = DEPTH_FORMAT;
  texture.mipLevelCount = 1;
  texture.sampleCount = 1;
  m_pointShadowMap.reset(wgpuDeviceCreateTexture(device, &texture));
  // The still casters' cubes, copied into those.
  texture.usage = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
  m_pointShadowStill.reset(wgpuDeviceCreateTexture(device, &texture));

  WGPUTextureViewDescriptor cubes = {};
  cubes.format = DEPTH_FORMAT;
  cubes.dimension = WGPUTextureViewDimension_CubeArray;
  cubes.mipLevelCount = 1;
  cubes.arrayLayerCount = capacity * 6;
  cubes.aspect = WGPUTextureAspect_DepthOnly;
  m_pointShadowCubes.reset(
      wgpuTextureCreateView(m_pointShadowMap.get(), &cubes));
  m_pointShadowFaces.clear();
  m_pointShadowStillFaces.clear();

  for (uint32_t layer = 0; layer < capacity * 6; ++layer)
  {
    WGPUTextureViewDescriptor face = {};
    face.format = DEPTH_FORMAT;
    face.dimension = WGPUTextureViewDimension_2D;
    face.baseArrayLayer = layer;
    face.arrayLayerCount = 1;
    face.mipLevelCount = 1;
    face.aspect = WGPUTextureAspect_DepthOnly;
    m_pointShadowFaces.emplace_back(
        wgpuTextureCreateView(m_pointShadowMap.get(), &face));
    m_pointShadowStillFaces.emplace_back(
        wgpuTextureCreateView(m_pointShadowStill.get(), &face));
  }

  m_pointShadowCapacity = capacity;
  m_pointShadowResolution = resolution;
  m_stillShadows.assign(capacity, {}); // all drawn again

  m_faceUniforms =
      makeBuffer(device,
                 kFaceStride * capacity * 6,
                 WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  std::array<WGPUBindGroupEntry, 2> entries{};
  entries[0].binding = 0;
  entries[0].buffer = m_frameUniforms.get();
  entries[0].size = sizeof(FrameUniforms);
  entries[1].binding = 1;
  entries[1].buffer = m_faceUniforms.get();
  entries[1].size = sizeof(FaceUniforms);
  WGPUBindGroupDescriptor desc = {};
  desc.layout = m_pointShadowLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  m_pointShadowBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));

  rebuildLitBindings();
}

namespace
{
// FNV-1a-like, a 32-bit word at a time, over a value (a whole number of
// words) onto `hash`.
template <typename T>
void hashInto(uint64_t& hash, const T& value)
{
  static_assert(sizeof(T) % 4 == 0);
  std::array<uint32_t, sizeof(T) / 4> words;
  std::memcpy(words.data(), &value, sizeof(T));

  for (const uint32_t word : words)
  {
    hash ^= word;
    hash *= 1099511628211ull;
  }
}

// How many frames a point light's shadow caster stays as it is before it's
// drawn into its light's still cube (so one that's only paused, a character
// between steps, isn't).
constexpr uint32_t STILL_FRAMES = 30;
} // namespace

uint64_t WebGpuRenderer::casterKey(const Draw& draw) const
{
  const std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];

  if (!mesh)
    return 0;

  // A skinned copy moves without its instance moving: never still.
  if (mesh->skin)
    return 0;

  uint64_t key = 14695981039346656037ull;
  hashInto(key, mesh->version);

  for (std::size_t i = 0; i < mesh->sections->size(); ++i)
  {
    const GpuMaterial& material = materialFor(*mesh, i, draw);
    hashInto(key, material.version);

    if (material.alphaMode == AlphaMode::Opaque)
      continue;

    if (material.surface && material.surface->timed)
      return 0;

    hashInto(key, m_shadowTextures);
  }

  return key == 0 ? 1 : key;
}

void WebGpuRenderer::encodePointShadows()
{
  const auto& shadowed = m_plan.shadowedLights();
  std::vector<glm::vec4> groundMoved;
  groundMoved.swap(m_shadowGroundMoved);

  if (m_stillShadows.size() < m_pointShadowCapacity)
    m_stillShadows.resize(m_pointShadowCapacity);

  for (std::size_t i = shadowed.size(); i < m_stillShadows.size(); ++i)
    m_stillShadows[i] = {}; // unused: not kept

  // Each light's casters, still and moving, as runs of the plan's instances;
  // and which cubes are drawn how.
  struct Cube
  {
    std::size_t index = 0;
    glm::vec3 light{0.0f};
    std::array<bool, 6> faces{true, true, true, true, true, true}; // in reach
    bool redraw = false; // its still cube
    bool copy = false;   // that into the lit pass's
    std::vector<Draw> kept;
    std::vector<Draw> moving;
  };
  std::vector<Cube> cubes;
  std::vector<uint64_t> keys;

  for (std::size_t i = 0; i < shadowed.size(); ++i)
  {
    StillShadows& still = m_stillShadows[i];
    const PointLight& light = m_plan.frame().pointLights[shadowed[i].light];

    // What it's drawn for: where the light is, how far it reaches, the
    // map's detail and anything that changes all of them; drawn again, too,
    // if the ground moved within its reach.
    uint64_t lightKey = 14695981039346656037ull;
    hashInto(lightKey, light.position);
    hashInto(lightKey, light.radius);
    hashInto(lightKey, light.shadowNear);
    hashInto(lightKey, light.spotDirection);
    hashInto(lightKey, light.spotCosOuter);
    hashInto(lightKey, m_pointShadowResolution);
    hashInto(lightKey, m_shadowsEpoch);
    lightKey = lightKey == 0 ? 1 : lightKey;
    bool redraw = still.light != lightKey;

    for (const glm::vec4& moved : groundMoved)
    {
      const glm::vec2 at(light.position);
      const glm::vec2 nearest =
          glm::clamp(at, glm::vec2(moved), glm::vec2(moved.z, moved.w));
      redraw = redraw || glm::distance(nearest, at) <= light.radius;
    }

    // Its casters now, and how long each has been as it is.
    keys.clear();
    std::unordered_map<uint64_t, uint32_t> frames;
    frames.reserve(still.still.size());

    for (const Draw& draw : shadowed[i].draws)
    {
      const uint64_t drawKey = casterKey(draw);

      for (uint32_t k = 0; k < draw.instanceCount; ++k)
      {
        uint64_t key = drawKey;

        if (key != 0)
        {
          hashInto(key, m_plan.instances()[draw.firstInstance + k]);
          key = key == 0 ? 1 : key;
        }

        keys.push_back(key);

        if (key == 0)
          continue;

        const auto was = still.still.find(key);
        frames[key] = was != still.still.end()
                          ? std::min(was->second + 1, STILL_FRAMES)
                          : 1;
      }
    }

    // Its still cube's drawn again if one of its casters moved (or went), or
    // one that was moving has been still a while.
    for (auto it = still.kept.begin(); !redraw && it != still.kept.end(); ++it)
      redraw = !frames.contains(*it);

    for (auto it = frames.begin(); !redraw && it != frames.end(); ++it)
      redraw = it->second >= STILL_FRAMES && !still.kept.contains(it->first);

    if (redraw)
    {
      still.kept.clear();

      for (const auto& [key, count] : frames)
        if (count >= STILL_FRAMES)
          still.kept.insert(key);
    }

    still.still = std::move(frames);
    still.light = lightKey;

    Cube cube;
    cube.index = i;
    cube.light = light.position;

    // A spot's only lights some of its faces: nothing's drawn into the rest.
    for (int face = 0; face < 6; ++face)
      cube.faces[static_cast<std::size_t>(face)] =
          lightReachesFace(light, face);

    cube.redraw = redraw;
    // Runs of instances, still or moving, each a draw of its own.
    std::size_t at = 0;

    for (const Draw& draw : shadowed[i].draws)
    {
      Draw run = draw;
      run.instanceCount = 0;
      bool keptRun = false;
      const auto flush = [&]
      {
        if (run.instanceCount > 0)
          (keptRun ? cube.kept : cube.moving).push_back(run);
      };

      for (uint32_t k = 0; k < draw.instanceCount; ++k, ++at)
      {
        const bool kept = keys[at] != 0 && still.kept.contains(keys[at]);

        if (run.instanceCount > 0 && kept != keptRun)
        {
          flush();
          run.firstInstance = draw.firstInstance + k;
          run.instanceCount = 0;
        }

        if (run.instanceCount == 0)
          run.firstInstance = draw.firstInstance + k;

        keptRun = kept;
        ++run.instanceCount;
      }

      flush();
    }

    cube.copy = redraw || !cube.moving.empty() || !still.copied;
    still.copied = cube.moving.empty();

    if (cube.copy)
      cubes.push_back(std::move(cube));
  }

  if (cubes.empty())
    return;

  // Every face's view, in one write.
  const std::vector<FaceUniforms>& views = m_plan.faces();
  std::vector<uint8_t> faces(kFaceStride * views.size());

  for (std::size_t i = 0; i < views.size(); ++i)
    std::memcpy(faces.data() + kFaceStride * i, &views[i], sizeof(views[i]));

  wgpuQueueWriteBuffer(
      m_context.queue(), m_faceUniforms.get(), 0, faces.data(), faces.size());

  // Whether any of a draw's casters reaches into a cube's face (+x, -x, +y,
  // -y, +z, -z), its bounding sphere inside the four planes around it.
  const auto reaches = [&](const Draw& draw, glm::vec3 light, int face)
  {
    const std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];

    if (!mesh)
      return false;

    const int axis = face / 2;
    const float sign = face % 2 == 0 ? 1.0f : -1.0f;

    for (uint32_t k = 0; k < draw.instanceCount; ++k)
    {
      const glm::mat4& model = m_plan.instances()[draw.firstInstance + k].model;
      const glm::vec3 offset =
          glm::vec3(model * glm::vec4(mesh->boundsCenter, 1.0f)) - light;
      const float reach = mesh->boundsRadius * 1.4143f * largestScale(model);
      const float along = sign * offset[axis];
      const float a = offset[(axis + 1) % 3], b = offset[(axis + 2) % 3];

      if (along - std::abs(a) >= -reach && along - std::abs(b) >= -reach)
        return true;
    }

    return false;
  };

  // A cube's six faces, cleared or drawn over, with those of some of its
  // casters that reach into each (a face nothing reaches into and that
  // isn't cleared isn't drawn).
  std::vector<Draw> inFace;
  const auto drawFaces = [&](const std::vector<wgpu::TextureView>& into,
                             const Cube& cube,
                             bool clear,
                             const std::vector<Draw>& draws)
  {
    const std::size_t i = cube.index;

    for (std::size_t face = 0; face < 6; ++face)
    {
      inFace.clear();

      for (const Draw& draw : draws)
        if (cube.faces[face] &&
            reaches(draw, cube.light, static_cast<int>(face)))
          inFace.push_back(draw);

      if (inFace.empty() && !clear)
        continue;

      WGPURenderPassDepthStencilAttachment depth = {};
      depth.view = into[i * 6 + face].get();
      depth.depthLoadOp = clear ? WGPULoadOp_Clear : WGPULoadOp_Load;
      depth.depthStoreOp = WGPUStoreOp_Store;
      depth.depthClearValue = 1.0f; // nothing in the way: all its reach
      WGPURenderPassDescriptor desc = {};
      desc.depthStencilAttachment = &depth;

      desc.timestampWrites = timedRenderPass();
      WGPURenderPassEncoder pass =
          wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);
      forgetBound();
      const auto offset = static_cast<uint32_t>(kFaceStride * (i * 6 + face));
      wgpuRenderPassEncoderSetBindGroup(
          pass, 0, m_pointShadowBindings.get(), 1, &offset);

      if (!inFace.empty())
        wgpuRenderPassEncoderSetVertexBuffer(
            pass, 1, m_instanceBuffer.get(), 0, WGPU_WHOLE_SIZE);

      for (const Draw& draw : inFace)
        encodeDraw(pass, draw, Sections::LightShadow);

      endPass(pass);
    }
  };

  for (const Cube& cube : cubes)
  {
    // Its still casters (when they've changed), into the lit pass's cube,
    // then those on the move over them.
    if (cube.redraw)
      drawFaces(m_pointShadowStillFaces, cube, true, cube.kept);

    WGPUTexelCopyTextureInfo from = {};
    from.texture = m_pointShadowStill.get();
    from.origin = {0, 0, static_cast<uint32_t>(cube.index * 6)};
    from.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyTextureInfo to = from;
    to.texture = m_pointShadowMap.get();
    const WGPUExtent3D size = {
        m_pointShadowResolution, m_pointShadowResolution, 6};
    wgpuCommandEncoderCopyTextureToTexture(m_encoder, &from, &to, &size);

    if (!cube.moving.empty())
      drawFaces(m_pointShadowFaces, cube, false, cube.moving);
  }
}

void WebGpuRenderer::uploadLights()
{
  // The lights and projected decals, and each cluster's lists of the ones
  // that reach it.
  const std::vector<GpuPointLight>& lights = m_plan.pointLights();
  const std::vector<GpuDecal>& decals = m_plan.decals();
  const ClusterLights& clusters = m_plan.clusters();
  ensureLightBuffers(lights.size(),
                     clusters.ranges.size(),
                     clusters.indices.size(),
                     decals.size());
  const WGPUQueue queue = m_context.queue();

  if (!lights.empty())
    wgpuQueueWriteBuffer(queue,
                         m_lightBuffer.get(),
                         0,
                         lights.data(),
                         lights.size() * sizeof(GpuPointLight));

  if (!decals.empty())
    wgpuQueueWriteBuffer(queue,
                         m_decalBuffer.get(),
                         0,
                         decals.data(),
                         decals.size() * sizeof(GpuDecal));

  wgpuQueueWriteBuffer(queue,
                       m_clusterRangeBuffer.get(),
                       0,
                       clusters.ranges.data(),
                       clusters.ranges.size() * sizeof(glm::uvec4));

  if (!clusters.indices.empty())
    wgpuQueueWriteBuffer(queue,
                         m_clusterIndexBuffer.get(),
                         0,
                         clusters.indices.data(),
                         clusters.indices.size() * sizeof(uint32_t));
}

bool WebGpuRenderer::createPostPipelines()
{
  const WGPUDevice device = m_context.device();

  // Bloom samples between texels, clamped at the edges.
  WGPUSamplerDescriptor sampler = {};
  sampler.addressModeU = WGPUAddressMode_ClampToEdge;
  sampler.addressModeV = WGPUAddressMode_ClampToEdge;
  sampler.addressModeW = WGPUAddressMode_ClampToEdge;
  sampler.magFilter = WGPUFilterMode_Linear;
  sampler.minFilter = WGPUFilterMode_Linear;
  sampler.mipmapFilter = WGPUMipmapFilterMode_Nearest;
  sampler.maxAnisotropy = 1;
  m_clampSampler.reset(wgpuDeviceCreateSampler(device, &sampler));

  std::array<WGPUBindGroupLayoutEntry, 5> entries{};
  entries[0].binding = 0;
  entries[0].visibility = WGPUShaderStage_Fragment;
  entries[0].texture.sampleType = WGPUTextureSampleType_Float;
  entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
  entries[1].binding = 1;
  entries[1].visibility = WGPUShaderStage_Fragment;
  entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
  entries[2] = wgpu::storageEntry(
      2, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
  entries[3].binding = 3;
  entries[3].visibility = WGPUShaderStage_Fragment;
  entries[3].texture.sampleType = WGPUTextureSampleType_Float;
  entries[3].texture.viewDimension = WGPUTextureViewDimension_2D;
  // Auto exposure's correction (the composite's; the others bind it too).
  entries[4] = entries[3];
  entries[4].binding = 4;
  WGPUBindGroupLayoutDescriptor layoutDesc = {};
  layoutDesc.entryCount = entries.size();
  layoutDesc.entries = entries.data();
  m_postLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &layoutDesc));

  const WGPUBindGroupLayout groups[] = {m_postLayout.get()};
  WGPUPipelineLayoutDescriptor pipelineLayoutDesc = {};
  pipelineLayoutDesc.bindGroupLayoutCount = 1;
  pipelineLayoutDesc.bindGroupLayouts = groups;
  ValidationScope scope(m_context);
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &pipelineLayoutDesc));
  const wgpu::ShaderModule module(
      wgpu::makeShader(device, std::string(shaders::postWgsl).c_str(), "post"));

  const auto build = [&](const char* entry, WGPUTextureFormat format, bool mix)
  {
    // Upsampling mixes into the level it draws into, by its alpha.
    WGPUBlendState mixing = {};
    mixing.color = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_SrcAlpha,
                    WGPUBlendFactor_OneMinusSrcAlpha};
    mixing.alpha = {
        WGPUBlendOperation_Add, WGPUBlendFactor_Zero, WGPUBlendFactor_One};
    WGPUColorTargetState color = {};
    color.format = format;
    color.writeMask = WGPUColorWriteMask_All;
    color.blend = mix ? &mixing : nullptr;

    WGPUFragmentState fragment = {};
    fragment.module = module.get();
    fragment.entryPoint = wgpu::sv(entry);
    fragment.targetCount = 1;
    fragment.targets = &color;

    WGPURenderPipelineDescriptor desc = {};
    desc.layout = layout.get();
    desc.vertex.module = module.get();
    desc.vertex.entryPoint = wgpu::sv("vs_main");
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &fragment;
    const std::string label = std::string("post: ") + entry;
    desc.label = wgpu::sv(label.c_str());
    return wgpu::RenderPipeline(wgpuDeviceCreateRenderPipeline(device, &desc));
  };
  m_prefilterPipeline = build("fs_prefilter", SCENE_FORMAT, false);
  m_downsamplePipeline = build("fs_downsample", SCENE_FORMAT, false);
  m_upsamplePipeline = build("fs_upsample", SCENE_FORMAT, true);
  m_compositePipeline = build("fs_composite", m_context.format(), false);

  if (const std::optional<std::string> error = scope.end())
  {
    LOG_ERROR("The \"post\" pipelines (bloom and the composite) don't build: " +
              *error);
    return false;
  }

  // Auto exposure: its two pixels (cleared to no correction), and the pass
  // metering into the first from the scene and the second.
  for (std::size_t i = 0; i < m_exposure.size(); ++i)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_StorageBinding |
                 WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc |
                 WGPUTextureUsage_CopyDst;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {1, 1, 1};
    desc.format = SCENE_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    m_exposure[i].reset(wgpuDeviceCreateTexture(device, &desc));
    m_exposureView[i].reset(
        wgpuTextureCreateView(m_exposure[i].get(), nullptr));
  }

  {
    std::array<WGPUBindGroupLayoutEntry, 4> meter{};
    meter[0].binding = 0;
    meter[0].visibility = WGPUShaderStage_Compute;
    meter[0].texture.sampleType = WGPUTextureSampleType_Float;
    meter[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    meter[1] = meter[0];
    meter[1].binding = 1;
    meter[2] = wgpu::storageEntry(
        2, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform);
    meter[3].binding = 3;
    meter[3].visibility = WGPUShaderStage_Compute;
    meter[3].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
    meter[3].storageTexture.format = SCENE_FORMAT;
    meter[3].storageTexture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor meterDesc = {};
    meterDesc.entryCount = meter.size();
    meterDesc.entries = meter.data();
    m_exposureLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &meterDesc));
    const WGPUBindGroupLayout meterGroups[] = {m_exposureLayout.get()};
    WGPUPipelineLayoutDescriptor meterLayoutDesc = {};
    meterLayoutDesc.bindGroupLayoutCount = 1;
    meterLayoutDesc.bindGroupLayouts = meterGroups;
    ValidationScope meterScope(m_context);
    const wgpu::PipelineLayout meterLayout(
        wgpuDeviceCreatePipelineLayout(device, &meterLayoutDesc));
    const wgpu::ShaderModule meterModule(wgpu::makeShader(
        device, std::string(shaders::exposureWgsl).c_str(), "auto exposure"));
    WGPUComputePipelineDescriptor desc = {};
    desc.layout = meterLayout.get();
    desc.compute.module = meterModule.get();
    desc.compute.entryPoint = wgpu::sv("cs_meter");
    desc.label = wgpu::sv("auto exposure");
    m_exposurePipeline.reset(wgpuDeviceCreateComputePipeline(device, &desc));

    if (const std::optional<std::string> error = meterScope.end())
    {
      LOG_ERROR("The \"auto exposure\" pipeline doesn't build: " + *error);
      return false;
    }

    m_exposureParams =
        makeBuffer(device,
                   sizeof(ExposureUniforms),
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  }

  // Temporal anti-aliasing's resolve: it reads the lit pass's depth, as
  // depth of field does, so not on OpenGL.
  if (!m_context.onOpenGL())
  {
    std::array<WGPUBindGroupLayoutEntry, 5> resolve{};
    resolve[0].binding = 0;
    resolve[0].visibility = WGPUShaderStage_Fragment;
    resolve[0].texture.sampleType = WGPUTextureSampleType_Float;
    resolve[0].texture.viewDimension = WGPUTextureViewDimension_2D;
    resolve[1] = resolve[0];
    resolve[1].binding = 1;
    resolve[2].binding = 2;
    resolve[2].visibility = WGPUShaderStage_Fragment;
    resolve[2].texture.sampleType = WGPUTextureSampleType_Depth;
    resolve[2].texture.viewDimension = WGPUTextureViewDimension_2D;
    resolve[2].texture.multisampled = m_sampleCount > 1;
    resolve[3].binding = 3;
    resolve[3].visibility = WGPUShaderStage_Fragment;
    resolve[3].sampler.type = WGPUSamplerBindingType_Filtering;
    resolve[4] = wgpu::storageEntry(
        4, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
    WGPUBindGroupLayoutDescriptor resolveDesc = {};
    resolveDesc.entryCount = resolve.size();
    resolveDesc.entries = resolve.data();
    m_taaLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &resolveDesc));
    const WGPUBindGroupLayout resolveGroups[] = {m_taaLayout.get()};
    WGPUPipelineLayoutDescriptor resolveLayoutDesc = {};
    resolveLayoutDesc.bindGroupLayoutCount = 1;
    resolveLayoutDesc.bindGroupLayouts = resolveGroups;
    ValidationScope resolveScope(m_context);
    const wgpu::PipelineLayout resolveLayout(
        wgpuDeviceCreatePipelineLayout(device, &resolveLayoutDesc));
    const wgpu::ShaderModule resolveModule(wgpu::makeShader(
        device, withSceneDepth(shaders::taaWgsl).c_str(), "temporal AA"));
    WGPUColorTargetState color = {};
    color.format = SCENE_FORMAT;
    color.writeMask = WGPUColorWriteMask_All;
    WGPUFragmentState fragment = {};
    fragment.module = resolveModule.get();
    fragment.entryPoint = wgpu::sv("fs_resolve");
    fragment.targetCount = 1;
    fragment.targets = &color;
    WGPURenderPipelineDescriptor desc = {};
    desc.layout = resolveLayout.get();
    desc.vertex.module = resolveModule.get();
    desc.vertex.entryPoint = wgpu::sv("vs_main");
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.multisample.count = 1;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &fragment;
    desc.label = wgpu::sv("temporal AA");
    m_taaPipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));

    if (const std::optional<std::string> error = resolveScope.end())
    {
      LOG_ERROR("The \"temporal AA\" pipeline doesn't build: frames draw "
                "without it: " +
                *error);
      m_taaPipeline.reset();
    }

    m_taaParams = makeBuffer(device,
                             sizeof(TaaUniforms),
                             WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  }

  // Depth of field's passes: as bloom's, with the depth buffer and the blur
  // to mix in. Not on OpenGL, whose shaders can't read a depth buffer's
  // samples.
  m_capabilities.depthOfField = !m_context.onOpenGL();

  if (m_capabilities.depthOfField)
  {
    std::array<WGPUBindGroupLayoutEntry, 6> focus{};
    focus[0] = entries[0];
    focus[1] = entries[1];
    focus[2] = entries[2];
    focus[3].binding = 3;
    focus[3].visibility = WGPUShaderStage_Fragment;
    focus[3].texture.sampleType = WGPUTextureSampleType_Depth;
    focus[3].texture.viewDimension = WGPUTextureViewDimension_2D;
    focus[3].texture.multisampled = m_sampleCount > 1;
    focus[4] = entries[3];
    focus[4].binding = 4;
    focus[5] = entries[3];
    focus[5].binding = 5;
    WGPUBindGroupLayoutDescriptor focusDesc = {};
    focusDesc.entryCount = focus.size();
    focusDesc.entries = focus.data();
    m_focusLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &focusDesc));

    const WGPUBindGroupLayout focusGroups[] = {m_focusLayout.get()};
    WGPUPipelineLayoutDescriptor focusLayoutDesc = {};
    focusLayoutDesc.bindGroupLayoutCount = 1;
    focusLayoutDesc.bindGroupLayouts = focusGroups;
    ValidationScope focusScope(m_context);
    const wgpu::PipelineLayout focusLayout(
        wgpuDeviceCreatePipelineLayout(device, &focusLayoutDesc));
    const wgpu::ShaderModule focusModule(
        wgpu::makeShader(device,
                         withSceneDepth(shaders::postFocusWgsl).c_str(),
                         "depth of field"));
    // The last is laid over the scene, the light it holds already x its alpha.
    WGPUBlendState over = {};
    over.color = {WGPUBlendOperation_Add,
                  WGPUBlendFactor_One,
                  WGPUBlendFactor_OneMinusSrcAlpha};
    over.alpha = {
        WGPUBlendOperation_Add, WGPUBlendFactor_Zero, WGPUBlendFactor_One};
    const auto focusPipeline = [&](const char* entry, bool blended)
    {
      WGPUColorTargetState color = {};
      color.format = SCENE_FORMAT;
      color.writeMask = WGPUColorWriteMask_All;
      color.blend = blended ? &over : nullptr;
      WGPUFragmentState fragment = {};
      fragment.module = focusModule.get();
      fragment.entryPoint = wgpu::sv(entry);
      fragment.targetCount = 1;
      fragment.targets = &color;
      WGPURenderPipelineDescriptor desc = {};
      desc.layout = focusLayout.get();
      desc.vertex.module = focusModule.get();
      desc.vertex.entryPoint = wgpu::sv("vs_main");
      desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
      desc.primitive.cullMode = WGPUCullMode_None;
      desc.multisample.count = 1;
      desc.multisample.mask = 0xFFFFFFFFu;
      desc.fragment = &fragment;
      const std::string label = std::string("depth of field: ") + entry;
      desc.label = wgpu::sv(label.c_str());
      return wgpu::RenderPipeline(
          wgpuDeviceCreateRenderPipeline(device, &desc));
    };
    constexpr std::array<const char*, FocusStepCount> ENTRIES = {"fs_prepare",
                                                                 "fs_tiles",
                                                                 "fs_spread",
                                                                 "fs_far",
                                                                 "fs_near",
                                                                 "fs_combine"};

    for (std::size_t i = 0; i < m_focus.size(); ++i)
      m_focus[i].pipeline = focusPipeline(ENTRIES[i], i == FocusCombine);

    if (const std::optional<std::string> error = focusScope.end())
    {
      LOG_ERROR("The \"depth of field\" pipelines don't build: frames draw "
                "without it: " +
                *error);

      for (FocusPass& pass : m_focus)
        pass.pipeline.reset();

      m_capabilities.depthOfField = false;
    }
  }

  return m_clampSampler && m_postLayout && m_prefilterPipeline &&
         m_downsamplePipeline && m_upsamplePipeline && m_compositePipeline &&
         m_exposurePipeline &&
         (!m_capabilities.depthOfField ||
          (m_focusLayout && std::ranges::all_of(m_focus,
                                                [](const FocusPass& pass) {
                                                  return bool(pass.pipeline);
                                                })));
}

void WebGpuRenderer::drawFullscreen(WGPUTextureView target,
                                    WGPURenderPipeline pipeline,
                                    WGPUBindGroup bindings,
                                    bool blend)
{
  WGPURenderPassColorAttachment color = {};
  color.view = target;
  color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  color.loadOp = blend ? WGPULoadOp_Load : WGPULoadOp_Clear;
  color.storeOp = WGPUStoreOp_Store;
  color.clearValue = WGPUColor{0.0, 0.0, 0.0, 1.0};
  WGPURenderPassDescriptor desc = {};
  desc.colorAttachmentCount = 1;
  desc.colorAttachments = &color;
  desc.timestampWrites = timedRenderPass();
  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);
  wgpuRenderPassEncoderSetPipeline(pass, pipeline);
  wgpuRenderPassEncoderSetBindGroup(pass, 0, bindings, 0, nullptr);
  ++m_drawsEncoded;
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
  endPass(pass);
}

void WebGpuRenderer::encodeBloom()
{
  const auto write = [&](const wgpu::Buffer& buffer, glm::ivec2 sourceSize)
  {
    const PostUniforms uniforms = m_plan.bloomUniforms(sourceSize);
    wgpuQueueWriteBuffer(
        m_context.queue(), buffer.get(), 0, &uniforms, sizeof(uniforms));
  };

  // Down: the blooming light halved into level 0, then each level into the
  // next.
  for (std::size_t i = 0; i < m_bloom.size(); ++i)
  {
    write(m_bloom[i].downParams, i == 0 ? m_sceneSize : m_bloom[i - 1].size);
    drawFullscreen(
        m_bloom[i].view.get(),
        i == 0 ? m_prefilterPipeline.get() : m_downsamplePipeline.get(),
        m_bloom[i].down.get(),
        false);
  }

  // Up: each level mixed into the one above, back to level 0.
  for (std::size_t i = m_bloom.size() - 1; i-- > 0;)
  {
    write(m_bloom[i].upParams, m_bloom[i + 1].size);
    drawFullscreen(m_bloom[i].view.get(),
                   m_upsamplePipeline.get(),
                   m_bloom[i].up.get(),
                   true);
  }
}

bool WebGpuRenderer::temporalAntiAliasing() const
{
  return (m_plan.frame().temporalAntiAliasing || m_taaForced) && m_taaPipeline;
}

bool WebGpuRenderer::sampleCountWorks(uint32_t samples) const
{
  // WebGPU has no query for it: the lit pass's targets are made once, and
  // the device says whether they're valid.
  ValidationScope scope(m_context);

  for (const WGPUTextureFormat format : {SCENE_FORMAT, DEPTH_FORMAT})
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_RenderAttachment;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {1, 1, 1};
    desc.format = format;
    desc.mipLevelCount = 1;
    desc.sampleCount = samples;
    const wgpu::Texture texture(
        wgpuDeviceCreateTexture(m_context.device(), &desc));
  }

  return !scope.end();
}

std::string WebGpuRenderer::withSceneDepth(std::string_view wgsl) const
{
  // A depth texture's textureLoad() takes a mip level where a multisampled
  // one's takes a sample: the first of either.
  static constexpr std::string_view MULTISAMPLED =
      "texture_depth_multisampled_2d";
  std::string out(wgsl);

  if (m_sampleCount > 1)
    return out;

  for (std::size_t at = out.find(MULTISAMPLED); at != std::string::npos;
       at = out.find(MULTISAMPLED, at))
    out.replace(at, MULTISAMPLED.size(), "texture_depth_2d");

  return out;
}

void WebGpuRenderer::encodeTaa()
{
  const FrameParams& frame = m_plan.frame();

  if (!temporalAntiAliasing())
  {
    m_taaPrevious.reset();
    return;
  }

  TaaUniforms uniforms{};
  // Not jittered, on either side: a still camera finds each pixel's history
  // just where it is (resampling it there, off by the jitter, would blur it
  // more every frame).
  uniforms.inverseViewProjection = glm::inverse(frame.viewProjection);
  uniforms.previousViewProjection =
      m_taaPrevious.value_or(frame.viewProjection);
  uniforms.params =
      glm::vec4(1.0f / glm::vec2(glm::max(m_sceneSize, glm::ivec2(1))),
                m_taaPrevious ? 1.0f : 0.0f,
                0.1f);
  wgpuQueueWriteBuffer(
      m_context.queue(), m_taaParams.get(), 0, &uniforms, sizeof(uniforms));
  drawFullscreen(m_taaView[m_taaIndex].get(),
                 m_taaPipeline.get(),
                 m_taaBindings[m_taaIndex].get(),
                 false);
  WGPUTexelCopyTextureInfo from = {};
  from.texture = m_taa[m_taaIndex].get();
  WGPUTexelCopyTextureInfo to = {};
  to.texture = m_scene.get();
  const WGPUExtent3D size = {static_cast<uint32_t>(m_sceneSize.x),
                             static_cast<uint32_t>(m_sceneSize.y),
                             1};
  wgpuCommandEncoderCopyTextureToTexture(m_encoder, &from, &to, &size);
  m_taaIndex = 1 - m_taaIndex;
  m_taaPrevious = frame.viewProjection;
}

void WebGpuRenderer::encodeExposure()
{
  // How long since the last frame's, for how far it eases (none the first).
  const auto now = std::chrono::steady_clock::now();
  const float seconds =
      m_exposureTime
          ? std::min(
                std::chrono::duration<float>(now - *m_exposureTime).count(),
                0.25f)
          : 1.0e3f;
  m_exposureTime = now;
  const ExposureUniforms uniforms =
      m_plan.exposureUniforms(m_sceneSize, seconds);
  wgpuQueueWriteBuffer(m_context.queue(),
                       m_exposureParams.get(),
                       0,
                       &uniforms,
                       sizeof(uniforms));
  WGPUComputePassDescriptor passDesc = {};
  passDesc.timestampWrites = timedComputePass();
  const WGPUComputePassEncoder pass =
      wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);
  wgpuComputePassEncoderSetPipeline(pass, m_exposurePipeline.get());
  wgpuComputePassEncoderSetBindGroup(
      pass, 0, m_exposureBindings.get(), 0, nullptr);
  wgpuComputePassEncoderDispatchWorkgroups(pass, 1, 1, 1);
  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
  WGPUTexelCopyTextureInfo from = {};
  from.texture = m_exposure[0].get();
  WGPUTexelCopyTextureInfo to = {};
  to.texture = m_exposure[1].get();
  const WGPUExtent3D one = {1, 1, 1};
  wgpuCommandEncoderCopyTextureToTexture(m_encoder, &from, &to, &one);
}

void WebGpuRenderer::encodeComposite()
{
  // The scene plus the glow (none when bloom is off), into the target.
  const PostUniforms uniforms =
      m_plan.compositeUniforms(m_sceneSize, m_viewport);
  wgpuQueueWriteBuffer(m_context.queue(),
                       m_compositeParams.get(),
                       0,
                       &uniforms,
                       sizeof(uniforms));
  drawFullscreen(
      m_target, m_compositePipeline.get(), m_compositeBindings.get(), false);
}

// --- camera feeds and GPU-drawn textures ---------------------------------

void WebGpuRenderer::beginFeed(const FeedView& view, const UiTexture& into)
{
  if (!m_plan.open() || !into.gpu || view.size.x <= 0 || view.size.y <= 0)
    return;

  m_feed = view;
  m_feedInto = into.id;

  // The frame from the feed's camera, without what it leaves out (bloom,
  // depth of field, ambient occlusion and contact shadows, anti-aliasing
  // over time, fading what's in the way).
  FrameParams frame = m_plan.frame();
  frame.view = view.view;
  frame.projection = view.projection;
  frame.viewProjection = view.viewProjection;
  frame.cameraPosition = view.cameraPosition;
  frame.grassCameraOffset = glm::vec3(0.0f);
  frame.cameraForward = view.cameraForward;
  frame.cameraTarget = view.cameraPosition + view.cameraForward * 10.0f;
  frame.lineOfSight = 0.0f;
  frame.nearPlane = view.nearPlane;
  frame.farPlane = view.farPlane;
  frame.bloom.enabled = false;
  frame.depthOfField.enabled = false;
  frame.ambientOcclusion.enabled = false;
  frame.contactShadows.enabled = false;
  frame.temporalAntiAliasing = false;
  m_feedPlan.begin(frame);
}

bool WebGpuRenderer::textureShown(uint32_t id) const
{
  const auto found = m_renderTextures.find(id);
  return found != m_renderTextures.end() && found->second.shown > 0 &&
         m_frameCount - found->second.shown <= 2;
}

WebGpuRenderer::GpuRenderTexture* WebGpuRenderer::renderTexture(uint32_t id,
                                                                glm::ivec2 size)
{
  if (size.x <= 0 || size.y <= 0)
    return nullptr;

  GpuRenderTexture& texture = m_renderTextures[id];

  if (texture.texture && texture.ui.size == size)
    return &texture;

  // In the window's format (the composite draws into it), read by the UI
  // without sRGB decoding (as its other images are).
  const WGPUDevice device = m_context.device();
  const WGPUTextureFormat format = m_context.format();
  const WGPUTextureFormat linear = format == WGPUTextureFormat_BGRA8UnormSrgb
                                       ? WGPUTextureFormat_BGRA8Unorm
                                   : format == WGPUTextureFormat_RGBA8UnormSrgb
                                       ? WGPUTextureFormat_RGBA8Unorm
                                       : format;
  WGPUTextureDescriptor desc = {};
  desc.usage =
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
  desc.format = format;
  desc.mipLevelCount = 1;
  desc.sampleCount = 1;

  if (linear != format)
  {
    desc.viewFormatCount = 1;
    desc.viewFormats = &linear;
  }

  texture.texture.reset(wgpuDeviceCreateTexture(device, &desc));
  texture.view.reset(wgpuTextureCreateView(texture.texture.get(), nullptr));
  WGPUTextureViewDescriptor viewDesc = {};
  viewDesc.format = linear;
  viewDesc.dimension = WGPUTextureViewDimension_2D;
  viewDesc.mipLevelCount = 1;
  viewDesc.arrayLayerCount = 1;
  viewDesc.aspect = WGPUTextureAspect_All;
  texture.ui.view.reset(
      wgpuTextureCreateView(texture.texture.get(), &viewDesc));
  texture.ui.size = size;
  m_uiBindings.clear(); // (some bound the one it was)

  if (!texture.texture || !texture.view || !texture.ui.view)
  {
    m_renderTextures.erase(id);
    return nullptr;
  }

  // Dark grey until it's first drawn.
  WGPURenderPassColorAttachment color = {};
  color.view = texture.view.get();
  color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  color.loadOp = WGPULoadOp_Clear;
  color.storeOp = WGPUStoreOp_Store;
  color.clearValue = WGPUColor{0.02, 0.02, 0.02, 1.0};
  WGPURenderPassDescriptor pass = {};
  pass.colorAttachmentCount = 1;
  pass.colorAttachments = &color;
  endPass(wgpuCommandEncoderBeginRenderPass(m_encoder, &pass));
  return &texture;
}

void WebGpuRenderer::prepareRenderTextures()
{
  // Those the UI shows this frame (made now if they're new: it draws from
  // them at the end), and the feed's.
  for (const FramePlan::UiBatch& batch : m_plan.uiBatches())
    if (batch.image && batch.image->gpu)
      if (GpuRenderTexture* texture =
              renderTexture(batch.image->id, batch.image->size))
        texture->shown = texture->used = m_frameCount;

  if (m_feed)
  {
    if (GpuRenderTexture* texture = renderTexture(m_feedInto, m_feed->size))
      texture->used = m_frameCount;
    else
      m_feed.reset();
  }

  // Let go of those neither shown nor drawn for a while.
  constexpr uint64_t UNUSED_FRAMES = 300;

  if (std::erase_if(m_renderTextures,
                    [&](const auto& entry) {
                      return m_frameCount - entry.second.used > UNUSED_FRAMES;
                    }) > 0)
    m_uiBindings.clear();
}

void WebGpuRenderer::ensureFeedTargets(glm::ivec2 size)
{
  if (m_feedTargets.size == size && m_feedTargets.sceneView)
    return;

  const WGPUDevice device = m_context.device();
  FeedTargets& targets = m_feedTargets;
  targets = {};
  targets.size = size;
  targets.depthView = makeDepthTexture(device,
                                       size,
                                       WGPUTextureUsage_RenderAttachment,
                                       targets.depth,
                                       m_sampleCount);
  const auto color =
      [&](wgpu::Texture& texture, uint32_t samples, WGPUTextureUsage usage)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = usage;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {
        static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
    desc.format = SCENE_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = samples;
    texture.reset(wgpuDeviceCreateTexture(device, &desc));
    return wgpu::TextureView(wgpuTextureCreateView(texture.get(), nullptr));
  };
  targets.sceneView = color(
      targets.scene,
      1,
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);

  if (m_sampleCount > 1)
    targets.samplesView = color(
        targets.samples, m_sampleCount, WGPUTextureUsage_RenderAttachment);

  if (!m_feedCompositeParams)
    m_feedCompositeParams =
        makeBuffer(device,
                   sizeof(PostUniforms),
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);

  if (!m_feedUniforms)
    m_feedUniforms =
        makeBuffer(device,
                   sizeof(FrameUniforms),
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
}

void WebGpuRenderer::growFeedGrass()
{
  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();
  std::vector<GpuGrass*> growing;

  for (const GrassBatch& batch : m_feedPlan.grassDraws())
  {
    GpuGrass& grass = *m_grass[batch.grass.id - 1];

    if (!grass.groundPlaced)
      continue;

    if (!grass.feed)
      grass.feed = std::make_unique<GpuGrass::Feed>();

    GpuGrass::Feed& feed = *grass.feed;

    if (feed.grown)
      continue; // (queued twice)

    // Out to the feed's reach, from its camera, casting nothing.
    GrassBatch near = batch;
    near.drawDistance = std::min(batch.drawDistance, m_feed->grassReach);
    near.castsShadows = false;
    GrassFieldState state = grass.state;
    state.capacity = feed.capacity;
    state.shadowCapacity = 0;
    const std::optional<GrassPlan> plan =
        planGrass(near, state, m_feedPlan.frame());

    if (!plan || !plan->grows)
      continue;

    // Its buffers, made the first time (and its blades' again when it needs
    // more room).
    if (!feed.draws)
    {
      feed.growUniforms =
          makeBuffer(device,
                     sizeof(GrassGrowUniforms),
                     WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
      feed.drawUniforms =
          makeBuffer(device,
                     sizeof(GrassUniforms),
                     WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
      feed.draws =
          makeBuffer(device,
                     GRASS_DRAWS_BYTES,
                     WGPUBufferUsage_Storage | WGPUBufferUsage_Indirect |
                         WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
      feed.casters =
          makeBuffer(device, 64 * sizeof(uint32_t), WGPUBufferUsage_Storage);
    }

    if (plan->capacity != feed.capacity || !feed.blades)
    {
      feed.capacity = plan->capacity;
      uint64_t blades = 0;

      for (const uint32_t capacity : plan->capacity)
        blades += capacity;

      feed.blades =
          makeBuffer(device,
                     std::max<uint64_t>(blades, 64) * kGrownBladeBytes,
                     WGPUBufferUsage_Storage);
    }

    if (!feed.blades || !feed.draws || !feed.casters || !feed.growUniforms ||
        !feed.drawUniforms)
      continue;

    // How it's drawn: as the view's (its ground past the maps, its
    // deformation), but for its own reach.
    GrassUniforms draw = plan->draw;
    const uint32_t groundId = batch.ground.id;
    const GpuMaterial* groundMaterial =
        groundId > 0 && groundId <= m_materials.size() &&
                m_materials[groundId - 1]
            ? &*m_materials[groundId - 1]
            : nullptr;
    grassFarGround(draw,
                   groundMaterial && groundMaterial->terrain &&
                           !groundMaterial->textures.empty()
                       ? groundMaterial->terrain.get()
                       : nullptr);
    const auto deformed = m_deformations.find(groundId);

    if (deformed != m_deformations.end() && deformed->second.map &&
        !deformed->second.settings.empty())
    {
      grassDeformation(draw, deformed->second.settings);
    }

    draw.shadow.w = 0.0f; // (not counted)
    wgpuQueueWriteBuffer(
        queue, feed.drawUniforms.get(), 0, &draw, sizeof(draw));
    GrassGrowUniforms grow = plan->grow;
    grow.detail.z = 0.0f; // casting nothing
    grow.detail.w = 0.0f; // not counted
    grow.capacity.w = 0;
    grow.tiles = glm::uvec4(0);
    grow.hidden = glm::vec4(0.0f);
    wgpuQueueWriteBuffer(
        queue, feed.growUniforms.get(), 0, &grow, sizeof(grow));
    constexpr std::size_t START = GRASS_LIST_START_BYTES / sizeof(uint32_t);
    std::array<uint32_t, GRASS_DRAWS_BYTES / sizeof(uint32_t)> draws = {
        9, 0, 0, 0, 5, 0, 0, 0, 3, 0, 0, 0, 5, 0, 0, 0};
    draws[2 * START] = feed.capacity[0];
    draws[3 * START] = feed.capacity[0] + feed.capacity[1];
    wgpuQueueWriteBuffer(
        queue, feed.draws.get(), 0, draws.data(), sizeof(draws));

    // Its bindings, made again each time it's grown (a few a second): the
    // field's maps, its own buffers.
    {
      std::array<WGPUBindGroupEntry, 12> entries{};
      entries[0].binding = 0;
      entries[0].buffer = feed.growUniforms.get();
      entries[0].size = sizeof(GrassGrowUniforms);
      entries[1].binding = 1;
      entries[1].textureView = grass.ground.view.get();
      entries[2].binding = 2;
      entries[2].textureView = grass.shape.view.get();
      entries[3].binding = 3;
      entries[3].sampler = m_clampSampler.get();
      entries[4].binding = 4;
      entries[4].buffer = feed.blades.get();
      entries[4].size = WGPU_WHOLE_SIZE;
      entries[5].binding = 5;
      entries[5].buffer = feed.draws.get();
      entries[5].size = WGPU_WHOLE_SIZE;
      entries[6].binding = 6;
      entries[6].buffer = feed.casters.get();
      entries[6].size = WGPU_WHOLE_SIZE;
      entries[7].binding = 7;
      entries[7].buffer = m_grassCounters.get();
      entries[7].size = WGPU_WHOLE_SIZE;
      growImages(grass, std::span(entries).subspan(8));
      WGPUBindGroupDescriptor desc = {};
      desc.layout = m_grassGrowLayout.get();
      desc.entryCount = entries.size();
      desc.entries = entries.data();
      feed.growBindings.reset(wgpuDeviceCreateBindGroup(device, &desc));
    }
    const std::shared_ptr<GpuTexture> farSplat =
        grass.farSplat ? grass.farSplat : solidTexture(glm::vec4(0.0f));
    const std::shared_ptr<GpuTexture> deformMap =
        grass.deformMap ? grass.deformMap : unmarked();

    for (std::size_t list = 0; list < feed.drawBindings.size(); ++list)
    {
      std::array<WGPUBindGroupEntry, 11> entries{};
      entries[0].binding = 0;
      entries[0].buffer = feed.blades.get();
      entries[0].size = WGPU_WHOLE_SIZE;
      entries[1].binding = 1;
      entries[1].buffer = feed.drawUniforms.get();
      entries[1].size = sizeof(GrassUniforms);
      entries[2].binding = 2;
      entries[2].textureView = grass.trample.view.get();
      entries[3].binding = 3;
      entries[3].sampler = m_clampSampler.get();
      entries[4].binding = 4;
      entries[4].textureView = grass.data.view.get();
      entries[5].binding = 5;
      entries[5].textureView = grass.now.view.get();
      entries[6].binding = 7;
      entries[6].buffer = feed.draws.get();
      entries[6].offset = (list + 1) * GRASS_LIST_START_BYTES;
      entries[6].size = sizeof(glm::uvec4);
      entries[7].binding = 8;
      entries[7].textureView = farSplat->view.get();
      entries[8].binding = 9;
      entries[8].textureView = deformMap->view.get();
      entries[9].binding = 10;
      entries[9].textureView = grass.vigour.view.get();
      // (The layout has the count's binding while counting: bound, never
      // written, as shadow.w is 0.)
      const bool pixels = m_grassStats && m_grassStats->pixels;

      if (pixels)
      {
        entries[10].binding = 6;
        entries[10].buffer = m_grassStats->fragments.get();
        entries[10].size = WGPU_WHOLE_SIZE;
      }

      WGPUBindGroupDescriptor desc = {};
      desc.layout = m_grassLayout.get();
      desc.entryCount = pixels ? 11 : 10;
      desc.entries = entries.data();
      feed.drawBindings[list].reset(wgpuDeviceCreateBindGroup(device, &desc));
    }

    feed.workgroups = plan->workgroups;
    feed.grown = true;
    growing.push_back(&grass);
  }

  if (growing.empty() || !m_grassGrowPipeline)
    return;

  // All of each one's blades in reach (not from tiles: those are the view's).
  WGPUComputePassDescriptor passDesc = {};
  passDesc.timestampWrites = timedComputePass();
  const WGPUComputePassEncoder pass =
      wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);
  wgpuComputePassEncoderSetPipeline(pass, m_grassGrowPipeline.get());

  for (GpuGrass* grass : growing)
  {
    wgpuComputePassEncoderSetBindGroup(
        pass, 0, grass->feed->growBindings.get(), 0, nullptr);
    const glm::uvec3& workgroups = grass->feed->workgroups;
    wgpuComputePassEncoderDispatchWorkgroups(
        pass, workgroups.x, workgroups.y, workgroups.z);
  }

  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
}

void WebGpuRenderer::encodeFeedGrass(WGPURenderPassEncoder pass)
{
  std::vector<uint32_t> drawn; // (each once, though queued twice)

  for (const GrassBatch& batch : m_feedPlan.grassDraws())
  {
    GpuGrass& grass = *m_grass[batch.grass.id - 1];

    if (!grass.groundPlaced ||
        std::find(drawn.begin(), drawn.end(), batch.grass.id) != drawn.end())
      continue;

    drawn.push_back(batch.grass.id);
    GpuGrass::Feed* feed =
        grass.feed && grass.feed->grown ? grass.feed.get() : nullptr;
    const uint32_t id = batch.material.id;
    const GpuMaterial* material =
        id > 0 && id <= m_materials.size() && m_materials[id - 1]
            ? &*m_materials[id - 1]
            : nullptr;

    if (!material || !material->surface)
      continue;

    forgetBound();
    const std::array<wgpu::BindGroup, 3>& bindings =
        feed ? feed->drawBindings : grass.drawBindings;

    // The ground, tinted where grass covers it (the view's settings, without
    // blades of its own).
    const GpuMesh* mesh = findMesh(batch.mesh);

    if (const WGPURenderPipeline ground =
            mesh ? grassPipeline(*material->surface, GrassDraw::Ground)
                 : nullptr)
    {
      wgpuRenderPassEncoderSetPipeline(pass, ground);
      wgpuRenderPassEncoderSetBindGroup(
          pass, 1, material->bindings.get(), 0, nullptr);
      wgpuRenderPassEncoderSetBindGroup(pass, 2, bindings[0].get(), 0, nullptr);
      wgpuRenderPassEncoderSetVertexBuffer(
          pass, 0, mesh->vertices.get(), 0, WGPU_WHOLE_SIZE);
      wgpuRenderPassEncoderSetIndexBuffer(pass,
                                          mesh->indices.get(),
                                          WGPUIndexFormat_Uint32,
                                          0,
                                          WGPU_WHOLE_SIZE);
      ++m_drawsEncoded;
      wgpuRenderPassEncoderDrawIndexed(pass, mesh->indexCount, 1, 0, 0, 0);
    }

    // Its blades, grown for it (CameraFeedComponent::grassBlades).
    if (!feed)
      continue;

    std::array<WGPURenderPipeline, 3> blades = {};

    for (std::size_t list = 0; list < blades.size(); ++list)
      blades[list] =
          grassPipeline(*material->surface, bladesDraw(*material, list, false));

    if (!blades[0] || !blades[1] || !blades[2])
      continue;

    wgpuRenderPassEncoderSetBindGroup(
        pass, 1, material->bindings.get(), 0, nullptr);

    for (std::size_t list = 0; list < bindings.size(); ++list)
    {
      if (list == 0 || blades[list] != blades[list - 1])
        wgpuRenderPassEncoderSetPipeline(pass, blades[list]);

      wgpuRenderPassEncoderSetBindGroup(
          pass, 2, bindings[list].get(), 0, nullptr);
      ++m_drawsEncoded;
      wgpuRenderPassEncoderDrawIndirect(
          pass, feed->draws.get(), list * 4 * sizeof(uint32_t));
    }
  }

  // (Grown again when next filmed.)
  for (const GrassBatch& batch : m_feedPlan.grassDraws())
    if (GpuGrass& grass = *m_grass[batch.grass.id - 1]; grass.feed)
      grass.feed->grown = false;
}

void WebGpuRenderer::encodeFeed()
{
  const auto found = m_renderTextures.find(m_feedInto);

  if (found == m_renderTextures.end() || !m_compositePipeline || !m_litLayout ||
      !m_lightBuffer || !m_litBindings)
    return;

  GpuRenderTexture& into = found->second;
  const glm::ivec2 size = m_feed->size;
  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();
  ensureFeedTargets(size);

  if (!m_feedTargets.sceneView || !m_feedTargets.depthView || !m_feedUniforms)
    return;

  // Its uniforms: its camera's, with the frame's sky reflections, and rain's
  // overhead map (the frame's: the feed draws no drops of its own).
  FrameUniforms uniforms = m_feedPlan.frameUniforms();
  const FrameUniforms& frame = m_plan.frameUniforms();

  if (m_plan.frame().sky.physical && m_skyReady)
  {
    uniforms.skyMode.y = 1.0f;
    uniforms.skyMode.z = static_cast<float>(SKY_REFLECTION_MIPS - 1);
  }

  uniforms.ambientOcclusion.x = 0.0f;
  uniforms.air.w = 0.0f; // (the lit air's grid is the main view's)
  uniforms.rainView = frame.rainView;
  uniforms.rainMap = frame.rainMap;

  if (!m_rained)
    uniforms.rainMap.w = 0.0f;

  uniforms.rainDepth = glm::vec4(frame.rainDepth.x, frame.rainDepth.y, 0, 0);
  uniforms.rainDrips = glm::vec4(0.0f);
  wgpuQueueWriteBuffer(
      queue, m_feedUniforms.get(), 0, &uniforms, sizeof(uniforms));

  // Its instances, and its light clusters (the frame's lights).
  const std::vector<MeshInstance>& instances = m_feedPlan.instances();

  if (instances.size() > m_feedInstanceCapacity || !m_feedInstances)
  {
    m_feedInstanceCapacity = std::max(
        {instances.size(), m_feedInstanceCapacity * 2, std::size_t{256}});
    m_feedInstances =
        makeBuffer(device,
                   m_feedInstanceCapacity * sizeof(MeshInstance),
                   WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
  }

  if (!instances.empty())
    wgpuQueueWriteBuffer(queue,
                         m_feedInstances.get(),
                         0,
                         instances.data(),
                         instances.size() * sizeof(MeshInstance));

  const ClusterLights& clusters = m_feedPlan.clusters();
  const auto grow = [&](wgpu::Buffer& buffer,
                        std::size_t& capacity,
                        std::size_t wanted,
                        std::size_t elementSize)
  {
    if (buffer && wanted <= capacity)
      return;

    capacity = std::max({wanted, capacity * 2, std::size_t{64}});
    buffer = makeBuffer(device,
                        capacity * elementSize,
                        WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
  };
  grow(m_feedRanges,
       m_feedRangeCapacity,
       clusters.ranges.size(),
       sizeof(glm::uvec4));
  grow(m_feedIndices,
       m_feedIndexCapacity,
       clusters.indices.size(),
       sizeof(uint32_t));

  if (!clusters.ranges.empty())
    wgpuQueueWriteBuffer(queue,
                         m_feedRanges.get(),
                         0,
                         clusters.ranges.data(),
                         clusters.ranges.size() * sizeof(glm::uvec4));

  if (!clusters.indices.empty())
    wgpuQueueWriteBuffer(queue,
                         m_feedIndices.get(),
                         0,
                         clusters.indices.data(),
                         clusters.indices.size() * sizeof(uint32_t));

  // (Made each time it's filmed, a few a second: the frame's may have been
  // made again since.)
  m_feedLitBindings = makeLitBindings(m_feedUniforms.get(),
                                      m_feedRanges.get(),
                                      m_feedRangeCapacity * sizeof(glm::uvec4),
                                      m_feedIndices.get(),
                                      m_feedIndexCapacity * sizeof(uint32_t),
                                      m_noOcclusionView.get());

  if (!m_feedLitBindings)
    return;

  if (m_feed->grassBlades && m_capabilities.grass)
    growFeedGrass();

  // Lit, a few samples a pixel (as the lit pass's pipelines draw), resolved
  // into its scene.
  const glm::vec3& sky = m_plan.frame().lighting.skyColor;
  WGPURenderPassColorAttachment color = {};
  color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  color.loadOp = WGPULoadOp_Clear;
  color.clearValue = WGPUColor{sky.r, sky.g, sky.b, 1.0};

  if (m_sampleCount > 1)
  {
    color.view = m_feedTargets.samplesView.get();
    color.resolveTarget = m_feedTargets.sceneView.get();
    color.storeOp = WGPUStoreOp_Discard;
  }
  else
  {
    color.view = m_feedTargets.sceneView.get();
    color.storeOp = WGPUStoreOp_Store;
  }

  WGPURenderPassDepthStencilAttachment depth = {};
  depth.view = m_feedTargets.depthView.get();
  depth.depthLoadOp = WGPULoadOp_Clear;
  depth.depthStoreOp = WGPUStoreOp_Discard;
  depth.depthClearValue = 1.0f;
  WGPURenderPassDescriptor desc = {};
  desc.colorAttachmentCount = 1;
  desc.colorAttachments = &color;
  desc.depthStencilAttachment = &depth;
  desc.timestampWrites = timedRenderPass();
  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);

  if (!instances.empty())
    wgpuRenderPassEncoderSetVertexBuffer(
        pass, 1, m_feedInstances.get(), 0, WGPU_WHOLE_SIZE);

  forgetBound();
  m_drawing = &m_feedPlan;
  wgpuRenderPassEncoderSetBindGroup(
      pass, 0, m_feedLitBindings.get(), 0, nullptr);

  for (const Draw& draw : m_feedPlan.litDraws())
    encodeDraw(pass, draw, Sections::CutOutDepth);

  for (const Draw& draw : m_feedPlan.litDraws())
    encodeDraw(pass, draw, Sections::Opaque);

  if (!instances.empty() || !m_feedPlan.grassDraws().empty())
  {
    encodeFeedGrass(pass);

    if (!instances.empty())
      wgpuRenderPassEncoderSetVertexBuffer(
          pass, 1, m_feedInstances.get(), 0, WGPU_WHOLE_SIZE);
  }

  encodeSkyBackground(pass);
  forgetBound();

  for (const Draw& draw : m_feedPlan.blendDraws())
    encodeDraw(pass, draw, Sections::SeeThrough);

  m_drawing = &m_plan;
  endPass(pass);

  // Tone mapped and graded as the frame is (its exposure), into its
  // picture; no glow (bloom's off).
  const PostUniforms post = m_feedPlan.compositeUniforms(size, size);
  wgpuQueueWriteBuffer(
      queue, m_feedCompositeParams.get(), 0, &post, sizeof(post));
  const std::shared_ptr<GpuTexture> black =
      solidTexture(glm::vec4(0.0f, 0.0f, 0.0f, 1.0f));
  std::array<WGPUBindGroupEntry, 5> entries{};
  entries[0].binding = 0;
  entries[0].textureView = m_feedTargets.sceneView.get();
  entries[1].binding = 1;
  entries[1].sampler = m_clampSampler.get();
  entries[2].binding = 2;
  entries[2].buffer = m_feedCompositeParams.get();
  entries[2].size = sizeof(PostUniforms);
  entries[3].binding = 3;
  entries[3].textureView = black->view.get();
  entries[4].binding = 4;
  entries[4].textureView = m_exposureView[0].get();
  WGPUBindGroupDescriptor bindDesc = {};
  bindDesc.layout = m_postLayout.get();
  bindDesc.entryCount = entries.size();
  bindDesc.entries = entries.data();
  const wgpu::BindGroup composite(wgpuDeviceCreateBindGroup(device, &bindDesc));

  if (composite)
    drawFullscreen(
        into.view.get(), m_compositePipeline.get(), composite.get(), false);
}

bool WebGpuRenderer::createSkyResources()
{
  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();

  // The textures first: the lit pass binds them, physical sky or not.
  const auto target = [&](uint32_t size, uint32_t mips, SkyTarget& out)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage =
        WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {size, size, 1};
    desc.format = SKY_FORMAT;
    desc.mipLevelCount = mips;
    desc.sampleCount = 1;
    out.texture.reset(wgpuDeviceCreateTexture(device, &desc));
    out.view.reset(wgpuTextureCreateView(out.texture.get(), nullptr));
    out.mips.clear();

    for (uint32_t mip = 0; mip < mips; ++mip)
    {
      WGPUTextureViewDescriptor view = {};
      view.format = SKY_FORMAT;
      view.dimension = WGPUTextureViewDimension_2D;
      view.baseMipLevel = mip;
      view.mipLevelCount = 1;
      view.arrayLayerCount = 1;
      view.aspect = WGPUTextureAspect_All;
      out.mips.emplace_back(wgpuTextureCreateView(out.texture.get(), &view));
    }
  };
  target(SKY_SIZE, 1, m_skyRadiance);
  target(SKY_SIZE, 1, m_skyCloudy);
  target(SKY_REFLECTION_SIZE, SKY_REFLECTION_MIPS, m_skyReflections);

  const auto halfTexture =
      [&](glm::ivec2 size, wgpu::Texture& texture, wgpu::TextureView& view)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage = WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {
        static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
    desc.format = SKY_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    texture.reset(wgpuDeviceCreateTexture(device, &desc));
    view.reset(wgpuTextureCreateView(texture.get(), nullptr));
  };
  halfTexture(
      {PhysicalSky::kTransmittanceAngles, PhysicalSky::kTransmittanceHeights},
      m_skyTable,
      m_skyTableView);
  halfTexture({PhysicalSky::kMultipleAngles, PhysicalSky::kMultipleHeights},
              m_skyMultiple,
              m_skyMultipleView);
  halfTexture({BRDF_TABLE_SIZE, BRDF_TABLE_SIZE}, m_brdfTable, m_brdfTableView);
  {
    const std::vector<glm::vec2> brdf = brdfTable(BRDF_TABLE_SIZE);
    std::vector<uint64_t> texels(brdf.size());

    for (std::size_t i = 0; i < brdf.size(); ++i)
      texels[i] = glm::packHalf4x16(glm::vec4(brdf[i], 0.0f, 1.0f));

    writeTexture(queue,
                 m_brdfTable.get(),
                 {0, 0},
                 {BRDF_TABLE_SIZE, BRDF_TABLE_SIZE},
                 texels.data(),
                 sizeof(uint64_t));
  }

  WGPUSamplerDescriptor sampler = {};
  sampler.addressModeU = WGPUAddressMode_ClampToEdge;
  sampler.addressModeV = WGPUAddressMode_ClampToEdge;
  sampler.addressModeW = WGPUAddressMode_ClampToEdge;
  sampler.magFilter = WGPUFilterMode_Linear;
  sampler.minFilter = WGPUFilterMode_Linear;
  sampler.mipmapFilter = WGPUMipmapFilterMode_Linear;
  sampler.lodMinClamp = 0.0f;
  sampler.lodMaxClamp = 32.0f;
  sampler.maxAnisotropy = 1;
  m_skySampler.reset(wgpuDeviceCreateSampler(device, &sampler));

  if (!m_skyRadiance.view || !m_skyCloudy.view || !m_skyReflections.view ||
      !m_skyTableView || !m_skyMultipleView || !m_brdfTableView ||
      !m_skySampler)
    return false;

  // The passes' group 0: the atmosphere, a source (the transmittance table,
  // or the sky), its sampler, the pass's own parameters, and the multiple
  // scattering table.
  std::array<WGPUBindGroupLayoutEntry, 5> entries{};
  entries[0] = wgpu::storageEntry(
      0, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
  entries[1].binding = 1;
  entries[1].visibility = WGPUShaderStage_Fragment;
  entries[1].texture.sampleType = WGPUTextureSampleType_Float;
  entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
  entries[2].binding = 2;
  entries[2].visibility = WGPUShaderStage_Fragment;
  entries[2].sampler.type = WGPUSamplerBindingType_Filtering;
  entries[3] = wgpu::storageEntry(
      3, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
  entries[4] = entries[1];
  entries[4].binding = 4;
  WGPUBindGroupLayoutDescriptor layoutDesc = {};
  layoutDesc.entryCount = entries.size();
  layoutDesc.entries = entries.data();
  m_skyLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &layoutDesc));

  m_skyUniforms = makeBuffer(device,
                             sizeof(SkyUniforms),
                             WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  m_skyPassUniforms.clear();
  m_skyPassBindings.clear();

  for (uint32_t pass = 0; pass <= SKY_REFLECTION_MIPS + 1; ++pass)
  {
    // Pass 0 renders the sky; pass 1 + k, reflection mip k (from the sky
    // with its clouds); the last, the clouds over the sky.
    const bool clouds = pass == SKY_REFLECTION_MIPS + 1;
    SkyPassUniforms params{};

    if (pass > 0 && !clouds)
      params.params =
          glm::vec4(static_cast<float>(pass - 1) / (SKY_REFLECTION_MIPS - 1),
                    static_cast<float>(SKY_SIZE),
                    SKY_REFLECTION_SAMPLES[pass - 1],
                    0.0f);

    wgpu::Buffer& buffer = m_skyPassUniforms.emplace_back(
        makeBuffer(device,
                   sizeof(SkyPassUniforms),
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst));
    wgpuQueueWriteBuffer(queue, buffer.get(), 0, &params, sizeof(params));

    std::array<WGPUBindGroupEntry, 5> bindings{};
    bindings[0].binding = 0;
    bindings[0].buffer = m_skyUniforms.get();
    bindings[0].size = sizeof(SkyUniforms);
    bindings[1].binding = 1;
    bindings[1].textureView = pass == 0 ? m_skyTableView.get()
                              : clouds  ? m_skyRadiance.view.get()
                                        : m_skyCloudy.view.get();
    bindings[2].binding = 2;
    bindings[2].sampler = m_skySampler.get();
    bindings[3].binding = 3;
    bindings[3].buffer = buffer.get();
    bindings[3].size = sizeof(SkyPassUniforms);
    bindings[4].binding = 4;
    bindings[4].textureView = m_skyMultipleView.get();
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_skyLayout.get();
    desc.entryCount = bindings.size();
    desc.entries = bindings.data();
    m_skyPassBindings.emplace_back(wgpuDeviceCreateBindGroup(device, &desc));
  }

  ValidationScope scope(m_context);
  {
    const WGPUBindGroupLayout groups[] = {m_skyLayout.get()};
    WGPUPipelineLayoutDescriptor pipelineLayout = {};
    pipelineLayout.bindGroupLayoutCount = 1;
    pipelineLayout.bindGroupLayouts = groups;
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &pipelineLayout));
    const wgpu::ShaderModule module(
        wgpu::makeShader(device, shaders::skyPasses().c_str(), "sky"));
    const auto build = [&](const char* entry)
    {
      WGPUColorTargetState color = {};
      color.format = SKY_FORMAT;
      color.writeMask = WGPUColorWriteMask_All;
      WGPUFragmentState fragment = {};
      fragment.module = module.get();
      fragment.entryPoint = wgpu::sv(entry);
      fragment.targetCount = 1;
      fragment.targets = &color;
      WGPURenderPipelineDescriptor desc = {};
      desc.layout = layout.get();
      desc.vertex.module = module.get();
      desc.vertex.entryPoint = wgpu::sv("vs_main");
      desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
      desc.primitive.cullMode = WGPUCullMode_None;
      desc.multisample.count = 1;
      desc.multisample.mask = 0xFFFFFFFFu;
      desc.fragment = &fragment;
      const std::string label = std::string("sky: ") + entry;
      desc.label = wgpu::sv(label.c_str());
      return wgpu::RenderPipeline(
          wgpuDeviceCreateRenderPipeline(device, &desc));
    };
    m_skyRadiancePipeline = build("fs_radiance");
    m_skyCloudsPipeline = build("fs_clouds");
    m_skyPrefilterPipeline = build("fs_prefilter");
  }
  // The background: in the lit pass, at the far plane, behind everything.
  {
    const WGPUBindGroupLayout groups[] = {m_litLayout.get()};
    WGPUPipelineLayoutDescriptor pipelineLayout = {};
    pipelineLayout.bindGroupLayoutCount = 1;
    pipelineLayout.bindGroupLayouts = groups;
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &pipelineLayout));
    const wgpu::ShaderModule module(wgpu::makeShader(
        device, shaders::skyBackground().c_str(), "sky background"));
    WGPUColorTargetState color = {};
    color.format = SCENE_FORMAT;
    color.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fragment = {};
    fragment.module = module.get();
    fragment.entryPoint = wgpu::sv("fs_main");
    fragment.targetCount = 1;
    fragment.targets = &color;
    const WGPUDepthStencilState depth =
        depthState(false, WGPUCompareFunction_LessEqual);
    WGPURenderPipelineDescriptor desc = {};
    desc.layout = layout.get();
    desc.vertex.module = module.get();
    desc.vertex.entryPoint = wgpu::sv("vs_main");
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.depthStencil = &depth;
    desc.multisample.count = m_sampleCount;
    desc.multisample.mask = 0xFFFFFFFFu;
    desc.fragment = &fragment;
    desc.label = wgpu::sv("sky background");
    m_skyBackgroundPipeline.reset(
        wgpuDeviceCreateRenderPipeline(device, &desc));
  }

  if (const std::optional<std::string> error = scope.end())
  {
    LOG_ERROR("The \"sky\" pipelines don't build: " + *error);
    m_skyRadiancePipeline.reset();
    m_skyCloudsPipeline.reset();
    m_skyPrefilterPipeline.reset();
    m_skyBackgroundPipeline.reset();
    return false;
  }

  return m_skyLayout && m_skyRadiancePipeline && m_skyCloudsPipeline &&
         m_skyPrefilterPipeline && m_skyBackgroundPipeline;
}

void WebGpuRenderer::encodeSky()
{
  const FrameSky& sky = m_plan.frame().sky;

  if (!sky.physical || !m_skyRadiancePipeline || !m_skyPrefilterPipeline)
    return;

  // A new atmosphere (its settings changed): its tables.
  if (sky.physical != m_skyModel)
  {
    const auto upload = [&](const std::vector<glm::vec4>& table,
                            const wgpu::Texture& texture,
                            glm::ivec2 size)
    {
      std::vector<uint64_t> texels(table.size());

      for (std::size_t i = 0; i < table.size(); ++i)
        texels[i] = glm::packHalf4x16(table[i]);

      writeTexture(m_context.queue(),
                   texture.get(),
                   {0, 0},
                   size,
                   texels.data(),
                   sizeof(uint64_t));
    };
    upload(sky.physical->transmittanceTable(),
           m_skyTable,
           {PhysicalSky::kTransmittanceAngles,
            PhysicalSky::kTransmittanceHeights});
    upload(sky.physical->multipleScatteringTable(),
           m_skyMultiple,
           {PhysicalSky::kMultipleAngles, PhysicalSky::kMultipleHeights});
    m_skyModel = sky.physical;
    m_skyReady = false;
  }

  if (m_skyReady && sky.revision == m_skyRevision)
    return;

  // The sky, the same with its clouds, then each mip of its reflections
  // from that.
  const SkyUniforms uniforms = m_plan.skyUniforms();
  wgpuQueueWriteBuffer(
      m_context.queue(), m_skyUniforms.get(), 0, &uniforms, sizeof(uniforms));
  drawFullscreen(m_skyRadiance.mips[0].get(),
                 m_skyRadiancePipeline.get(),
                 m_skyPassBindings[0].get(),
                 false);
  drawFullscreen(m_skyCloudy.mips[0].get(),
                 m_skyCloudsPipeline.get(),
                 m_skyPassBindings[SKY_REFLECTION_MIPS + 1].get(),
                 false);

  for (uint32_t mip = 0; mip < SKY_REFLECTION_MIPS; ++mip)
    drawFullscreen(m_skyReflections.mips[mip].get(),
                   m_skyPrefilterPipeline.get(),
                   m_skyPassBindings[mip + 1].get(),
                   false);

  m_skyRevision = sky.revision;
  m_skyReady = true;
}

void WebGpuRenderer::encodeSkyBackground(WGPURenderPassEncoder pass)
{
  if (!m_plan.frame().sky.physical || !m_skyReady || !m_skyBackgroundPipeline)
    return;

  wgpuRenderPassEncoderSetPipeline(pass, m_skyBackgroundPipeline.get());
  forgetBound();
  m_boundPipeline = m_skyBackgroundPipeline.get();
  ++m_drawsEncoded;
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
}

void WebGpuRenderer::drawUi(const UiDrawList& list) { m_plan.addUi(list); }

bool WebGpuRenderer::createUiPipeline()
{
  const WGPUDevice device = m_context.device();
  {
    std::array<WGPUBindGroupLayoutEntry, 2> entries{};
    entries[0] =
        wgpu::storageEntry(0,
                           WGPUShaderStage_Vertex | WGPUShaderStage_Fragment,
                           WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_uiFrameLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  {
    // A batch's glyph texture and image texture.
    std::array<WGPUBindGroupLayoutEntry, 2> entries{};

    for (uint32_t i = 0; i < entries.size(); ++i)
    {
      entries[i].binding = i;
      entries[i].visibility = WGPUShaderStage_Fragment;
      entries[i].texture.sampleType = WGPUTextureSampleType_Float;
      entries[i].texture.viewDimension = WGPUTextureViewDimension_2D;
    }

    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_uiTextureLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  const std::array<WGPUBindGroupLayout, 2> groups = {
      m_uiFrameLayout.get(), m_uiTextureLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = groups.size();
  layoutDesc.bindGroupLayouts = groups.data();
  ValidationScope scope(m_context);
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
  const wgpu::ShaderModule module(
      wgpu::makeShader(device, std::string(shaders::uiWgsl).c_str(), "ui"));

  // One instance a quad: its six vec4s.
  std::array<WGPUVertexAttribute, 6> attributes{};

  for (uint32_t i = 0; i < attributes.size(); ++i)
    attributes[i] = attribute(WGPUVertexFormat_Float32x4, i * 16u, i);

  WGPUVertexBufferLayout instances = {};
  instances.stepMode = WGPUVertexStepMode_Instance;
  instances.arrayStride = sizeof(UiInstance);
  instances.attributeCount = attributes.size();
  instances.attributes = attributes.data();

  // Over what's there, by alpha.
  WGPUBlendState blending = {};
  blending.color = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_SrcAlpha,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  blending.alpha = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_One,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  WGPUColorTargetState color = {};
  color.format = m_context.format();
  color.writeMask = WGPUColorWriteMask_All;
  color.blend = &blending;
  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_main");
  fragment.targetCount = 1;
  fragment.targets = &color;

  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_main");
  desc.vertex.bufferCount = 1;
  desc.vertex.buffers = &instances;
  desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  desc.primitive.cullMode = WGPUCullMode_None;
  desc.multisample.count = 1;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv("ui");
  m_uiPipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));

  if (const std::optional<std::string> error = scope.end())
  {
    LOG_ERROR("The \"ui\" pipeline doesn't build: " + *error);
    m_uiPipeline.reset();
  }

  m_uiUniforms = makeBuffer(device,
                            sizeof(glm::vec4),
                            WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  {
    std::array<WGPUBindGroupEntry, 2> entries{};
    entries[0].binding = 0;
    entries[0].buffer = m_uiUniforms.get();
    entries[0].size = sizeof(glm::vec4);
    entries[1].binding = 1;
    entries[1].sampler = m_clampSampler.get();
    WGPUBindGroupDescriptor bindings = {};
    bindings.layout = m_uiFrameLayout.get();
    bindings.entryCount = entries.size();
    bindings.entries = entries.data();
    m_uiFrameBindings.reset(wgpuDeviceCreateBindGroup(device, &bindings));
  }

  // White, for boxes (which don't read it).
  GpuImage white = makeImage(device, {1, 1}, WGPUTextureFormat_RGBA8Unorm);
  const uint8_t pixel[4] = {255, 255, 255, 255};
  writeImage(m_context.queue(), white, {0, 0}, {1, 1}, pixel, 4);
  m_uiWhite.texture = std::move(white.texture);
  m_uiWhite.view = std::move(white.view);
  m_uiWhite.size = {1, 1};
  return m_uiPipeline && m_uiFrameBindings && m_uiWhite.view;
}

void WebGpuRenderer::encodeUi()
{
  if (m_plan.uiInstances().empty())
    return;

  const WGPUDevice device = m_context.device();
  const WGPUQueue queue = m_context.queue();

  // Each texture drawn from, up to date on the GPU.
  for (auto& [id, texture] : m_uiTextures)
    texture.used = false;

  const auto gpuTexture = [&](const UiTexture* source) -> GpuUiTexture*
  {
    // One the GPU draws (a camera feed's): as prepareRenderTextures() made it.
    if (source && source->gpu)
    {
      const auto found = m_renderTextures.find(source->id);
      return found != m_renderTextures.end() && found->second.ui.view
                 ? &found->second.ui
                 : &m_uiWhite;
    }

    if (!source || source->size.x <= 0 || source->size.y <= 0 ||
        source->pixels.size() <
            std::size_t(source->size.x) * source->size.y * 4)
      return &m_uiWhite;

    GpuUiTexture& texture = m_uiTextures[source->id];

    if (texture.size != source->size)
    {
      GpuImage image =
          makeImage(device, source->size, WGPUTextureFormat_RGBA8Unorm);
      texture.texture = std::move(image.texture);
      texture.view = std::move(image.view);
      texture.size = source->size;
      texture.revision = source->revision + 1; // uploaded below
      m_uiBindings.clear();                    // (some bound the one it was)
    }

    if (texture.revision != source->revision)
    {
      writeTexture(queue,
                   texture.texture.get(),
                   {0, 0},
                   source->size,
                   source->pixels.data(),
                   4);
      texture.revision = source->revision;
    }

    texture.used = true;
    return &texture;
  };

  const std::vector<UiInstance>& instances = m_plan.uiInstances();

  if (instances.size() > m_uiCapacity)
  {
    m_uiCapacity = std::max(instances.size(), m_uiCapacity * 2);
    m_uiInstances =
        makeBuffer(device,
                   m_uiCapacity * sizeof(UiInstance),
                   WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
  }

  wgpuQueueWriteBuffer(queue,
                       m_uiInstances.get(),
                       0,
                       instances.data(),
                       instances.size() * sizeof(UiInstance));
  const WGPUTextureFormat format = m_context.format();
  const bool srgb = format == WGPUTextureFormat_BGRA8UnormSrgb ||
                    format == WGPUTextureFormat_RGBA8UnormSrgb;
  const glm::vec4 screen(glm::vec2(m_viewport), srgb ? 1.0f : 0.0f, 0.0f);
  wgpuQueueWriteBuffer(queue, m_uiUniforms.get(), 0, &screen, sizeof(screen));

  WGPURenderPassColorAttachment color = {};
  color.view = m_target;
  color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  color.loadOp = WGPULoadOp_Load;
  color.storeOp = WGPUStoreOp_Store;
  WGPURenderPassDescriptor desc = {};
  desc.colorAttachmentCount = 1;
  desc.colorAttachments = &color;
  desc.timestampWrites = timedRenderPass();
  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);
  wgpuRenderPassEncoderSetPipeline(pass, m_uiPipeline.get());
  wgpuRenderPassEncoderSetBindGroup(
      pass, 0, m_uiFrameBindings.get(), 0, nullptr);
  wgpuRenderPassEncoderSetVertexBuffer(
      pass, 0, m_uiInstances.get(), 0, instances.size() * sizeof(UiInstance));
  // Each batch's two textures, bound together (kept from frame to frame).
  const auto bindingsFor = [&](const FramePlan::UiBatch& batch) -> WGPUBindGroup
  {
    GpuUiTexture* glyphs = gpuTexture(batch.glyphs);
    GpuUiTexture* image = gpuTexture(batch.image);
    const uint64_t key =
        (glyphs == &m_uiWhite ? 0ull : uint64_t{batch.glyphs->id}) << 32 |
        (image == &m_uiWhite ? 0u : batch.image->id);
    wgpu::BindGroup& bound = m_uiBindings[key];

    if (!bound)
    {
      std::array<WGPUBindGroupEntry, 2> entries{};
      entries[0].binding = 0;
      entries[0].textureView = glyphs->view.get();
      entries[1].binding = 1;
      entries[1].textureView = image->view.get();
      WGPUBindGroupDescriptor desc = {};
      desc.layout = m_uiTextureLayout.get();
      desc.entryCount = entries.size();
      desc.entries = entries.data();
      bound.reset(wgpuDeviceCreateBindGroup(device, &desc));
    }

    return bound.get();
  };

  for (const FramePlan::UiBatch& batch : m_plan.uiBatches())
  {
    if (batch.count == 0)
      continue;

    wgpuRenderPassEncoderSetBindGroup(pass, 1, bindingsFor(batch), 0, nullptr);
    ++m_drawsEncoded;
    wgpuRenderPassEncoderDraw(pass, 6, batch.count, 0, batch.first);
  }

  endPass(pass);

  // Textures no longer drawn from (and what bound them).
  if (std::erase_if(m_uiTextures,
                    [](const auto& entry) { return !entry.second.used; }) > 0)
    m_uiBindings.clear();
}

void WebGpuRenderer::encodeDepthOfField()
{
  const std::optional<FocusUniforms> uniforms =
      m_plan.focusUniforms(m_sceneSize);

  if (!uniforms || !m_capabilities.depthOfField)
    return;

  wgpuQueueWriteBuffer(
      m_context.queue(), m_focusParams.get(), 0, &*uniforms, sizeof(*uniforms));

  // How far the lens blurs what's farthest, against the least worth drawing.
  const bool blursFar = uniforms->focus.y >= uniforms->texel.z;

  for (std::size_t i = 0; i < m_focus.size(); ++i)
  {
    if (i == FocusFar && !blursFar)
      continue;

    const FocusPass& pass = m_focus[i];
    const bool over = i == FocusCombine;
    drawFullscreen(over ? m_sceneView.get() : pass.view.get(),
                   pass.pipeline.get(),
                   pass.bindings.get(),
                   over);
  }
}

void WebGpuRenderer::ensureInstanceCapacity(std::size_t instanceCount)
{
  if (instanceCount <= m_instanceCapacity)
    return;

  // Grow geometrically so a scene that keeps adding objects reallocates
  // rarely.
  m_instanceCapacity =
      std::max({instanceCount, m_instanceCapacity * 2, std::size_t{256}});
  m_instanceBuffer =
      makeBuffer(m_context.device(),
                 m_instanceCapacity * sizeof(MeshInstance),
                 WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
}

void WebGpuRenderer::createSkinningPipeline()
{
  const WGPUDevice device = m_context.device();
  // Group 0: every copy's palette, and the dispatch's uniforms (at a dynamic
  // offset). Group 1: a copy's source vertices and weights, and its own.
  {
    std::array<WGPUBindGroupLayoutEntry, 2> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Compute, WGPUBufferBindingType_ReadOnlyStorage);
    entries[1] = wgpu::storageEntry(
        1, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform);
    entries[1].buffer.hasDynamicOffset = true;
    entries[1].buffer.minBindingSize = sizeof(SkinningUniforms);
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_skinningSharedLayout.reset(
        wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  {
    std::array<WGPUBindGroupLayoutEntry, 3> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Compute, WGPUBufferBindingType_ReadOnlyStorage);
    entries[1] = wgpu::storageEntry(
        1, WGPUShaderStage_Compute, WGPUBufferBindingType_ReadOnlyStorage);
    entries[2] = wgpu::storageEntry(
        2, WGPUShaderStage_Compute, WGPUBufferBindingType_Storage);
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_skinningLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }

  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(wgpu::makeShader(
      device, std::string(shaders::skinningWgsl).c_str(), "skinning"));
  const WGPUBindGroupLayout groups[] = {
      m_skinningSharedLayout.get(), m_skinningLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = 2;
  layoutDesc.bindGroupLayouts = groups;
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
  WGPUComputePipelineDescriptor pipeline = {};
  pipeline.layout = layout.get();
  pipeline.compute.module = module.get();
  pipeline.compute.entryPoint = wgpu::sv("cs_main");
  pipeline.label = wgpu::sv("skinning");
  m_skinningPipeline.reset(wgpuDeviceCreateComputePipeline(device, &pipeline));

  if (const std::optional<std::string> error = scope.end())
  {
    LOG_ERROR("The \"skinning\" pipeline doesn't build (skinned meshes draw "
              "as bound): " +
              *error);
    m_skinningPipeline.reset();
  }
}

void WebGpuRenderer::encodeSkinning()
{
  // Each copy drawn this frame that's been posed, once.
  std::vector<uint32_t> slots;
  slots.swap(m_skinsDrawn);
  std::sort(slots.begin(), slots.end());
  slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
  std::erase_if(slots,
                [&](uint32_t slot)
                {
                  return slot >= m_meshes.size() || !m_meshes[slot] ||
                         !m_meshes[slot]->skin || !m_meshes[slot]->skin->dirty;
                });

  if (slots.empty() || !m_skinningPipeline)
    return;

  // Their palettes one after another, and each dispatch's uniforms, in a
  // write each.
  std::vector<glm::mat4> palettes;
  std::vector<uint8_t> uniforms(slots.size() * SKIN_UNIFORM_STRIDE, 0);

  for (std::size_t i = 0; i < slots.size(); ++i)
  {
    const GpuSkin& skin = *m_meshes[slots[i]]->skin;
    SkinningUniforms u;
    u.vertexCount = skin.vertexCount;
    u.paletteOffset = static_cast<uint32_t>(palettes.size());
    u.joints = static_cast<uint32_t>(skin.palette.size());
    std::memcpy(uniforms.data() + i * SKIN_UNIFORM_STRIDE, &u, sizeof(u));
    palettes.insert(palettes.end(), skin.palette.begin(), skin.palette.end());
  }

  if (palettes.empty())
    palettes.emplace_back(1.0f);

  bool rebind = !m_skinningShared;

  if (palettes.size() > m_skinPaletteCapacity)
  {
    m_skinPaletteCapacity =
        std::max<uint64_t>({palettes.size(), m_skinPaletteCapacity * 2, 256});
    m_skinPalettes =
        makeBuffer(m_context.device(),
                   m_skinPaletteCapacity * sizeof(glm::mat4),
                   WGPUBufferUsage_Storage | WGPUBufferUsage_CopyDst);
    rebind = true;
  }

  if (slots.size() > m_skinUniformCapacity)
  {
    m_skinUniformCapacity =
        std::max<uint64_t>({slots.size(), m_skinUniformCapacity * 2, 16});
    m_skinUniforms =
        makeBuffer(m_context.device(),
                   m_skinUniformCapacity * SKIN_UNIFORM_STRIDE,
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    rebind = true;
  }

  if (!m_skinPalettes || !m_skinUniforms)
    return;

  if (rebind)
  {
    std::array<WGPUBindGroupEntry, 2> entries{};
    entries[0].binding = 0;
    entries[0].buffer = m_skinPalettes.get();
    entries[0].size = m_skinPaletteCapacity * sizeof(glm::mat4);
    entries[1].binding = 1;
    entries[1].buffer = m_skinUniforms.get();
    entries[1].size = sizeof(SkinningUniforms);
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_skinningSharedLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_skinningShared.reset(
        wgpuDeviceCreateBindGroup(m_context.device(), &desc));
  }

  wgpuQueueWriteBuffer(m_context.queue(),
                       m_skinPalettes.get(),
                       0,
                       palettes.data(),
                       palettes.size() * sizeof(glm::mat4));
  wgpuQueueWriteBuffer(m_context.queue(),
                       m_skinUniforms.get(),
                       0,
                       uniforms.data(),
                       uniforms.size());

  WGPUComputePassDescriptor passDesc = {};
  passDesc.timestampWrites = timedComputePass();
  const WGPUComputePassEncoder pass =
      wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);
  wgpuComputePassEncoderSetPipeline(pass, m_skinningPipeline.get());

  for (std::size_t i = 0; i < slots.size(); ++i)
  {
    GpuSkin& skin = *m_meshes[slots[i]]->skin;
    const auto offset = static_cast<uint32_t>(i * SKIN_UNIFORM_STRIDE);
    wgpuComputePassEncoderSetBindGroup(
        pass, 0, m_skinningShared.get(), 1, &offset);
    wgpuComputePassEncoderSetBindGroup(
        pass, 1, skin.bindings.get(), 0, nullptr);
    wgpuComputePassEncoderDispatchWorkgroups(
        pass, (skin.vertexCount + SKIN_WORKGROUP - 1) / SKIN_WORKGROUP, 1, 1);
    skin.dirty = false;
  }

  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
}

void WebGpuRenderer::uploadFrame()
{
  FrameUniforms uniforms = m_plan.frameUniforms();
  // Anti-aliased over time: the camera a fraction of a pixel off, by the next
  // of a Halton (2, 3) sequence's points, so the frames blended cover each
  // pixel's area.
  m_jitteredViewProjection = uniforms.viewProjection;

  if (temporalAntiAliasing())
  {
    m_taaFrame = m_taaFrame % 8 + 1;
    const glm::vec2 offset(
        halton(m_taaFrame, 2) - 0.5f, halton(m_taaFrame, 3) - 0.5f);
    glm::mat4 jitter(1.0f);
    jitter[3] = glm::vec4(
        offset * 2.0f / glm::vec2(glm::max(m_sceneSize, glm::ivec2(1))),
        0.0f,
        1.0f);
    m_jitteredViewProjection = jitter * uniforms.viewProjection;
    uniforms.viewProjection = m_jitteredViewProjection;
    uniforms.inverseViewProjection = glm::inverse(m_jitteredViewProjection);
  }

  // A physical sky's reflections, once they're rendered.
  if (m_plan.frame().sky.physical && m_skyReady)
  {
    uniforms.skyMode.y = 1.0f;
    uniforms.skyMode.z = static_cast<float>(SKY_REFLECTION_MIPS - 1);
  }

  // Ambient occlusion and contact shadows, if their passes run this frame.
  if (!m_occluded)
    uniforms.ambientOcclusion.x = 0.0f;

  // The grid of lit air, if its passes run this frame.
  if (!m_aired)
    uniforms.air.w = 0.0f;

  // Rain's overhead map, if it's drawn this frame.
  if (!m_rained)
    uniforms.rainMap.w = 0.0f;

  wgpuQueueWriteBuffer(
      m_context.queue(), m_frameUniforms.get(), 0, &uniforms, sizeof(uniforms));

  const std::vector<MeshInstance>& instances = m_plan.instances();

  if (instances.empty())
    return;

  ensureInstanceCapacity(instances.size());
  wgpuQueueWriteBuffer(m_context.queue(),
                       m_instanceBuffer.get(),
                       0,
                       instances.data(),
                       instances.size() * sizeof(MeshInstance));
}

void WebGpuRenderer::encodeShadowPass()
{
  // Each map's view-projection: the one map's, or each cascade's.
  const FrameParams& frame = m_plan.frame();
  const uint32_t cascades =
      std::min(m_plan.shadowCascades(), m_capabilities.sunShadowCascades);
  std::vector<uint8_t> matrices(kFaceStride * cascades);

  for (uint32_t c = 0; c < cascades; ++c)
  {
    const glm::mat4& matrix = cascades > 1
                                  ? frame.cascades.cascades[c].viewProjection
                                  : frame.lightViewProjection;
    std::memcpy(matrices.data() + kFaceStride * c, &matrix, sizeof(matrix));
  }

  wgpuQueueWriteBuffer(m_context.queue(),
                       m_cascadeUniforms.get(),
                       0,
                       matrices.data(),
                       matrices.size());

  WGPURenderPassDepthStencilAttachment depth = {};
  depth.view = m_shadowView.get();
  depth.depthLoadOp = WGPULoadOp_Clear;
  depth.depthStoreOp = WGPUStoreOp_Store;
  depth.depthClearValue = 1.0f;

  WGPURenderPassDescriptor desc = {};
  desc.depthStencilAttachment = &depth;
  desc.timestampWrites = timedRenderPass();

  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);
  forgetBound();

  if (!m_plan.instances().empty())
    wgpuRenderPassEncoderSetVertexBuffer(
        pass, 1, m_instanceBuffer.get(), 0, WGPU_WHOLE_SIZE);

  for (uint32_t c = 0; c < cascades; ++c)
  {
    // Cascades each draw into their tile of the atlas.
    if (cascades > 1)
    {
      const auto tile = static_cast<float>(m_shadowResolution);
      const float x = static_cast<float>(c % 2) * tile;
      const float y = static_cast<float>(c / 2) * tile;
      wgpuRenderPassEncoderSetViewport(pass, x, y, tile, tile, 0.0f, 1.0f);
      wgpuRenderPassEncoderSetScissorRect(pass,
                                          static_cast<uint32_t>(x),
                                          static_cast<uint32_t>(y),
                                          m_shadowResolution,
                                          m_shadowResolution);
    }

    const auto offset = static_cast<uint32_t>(kFaceStride * c);
    wgpuRenderPassEncoderSetBindGroup(
        pass, 0, m_shadowBindings.get(), 1, &offset);
    static constexpr const char* CASCADES[] = {"sun shadows: cascade 0",
                                               "sun shadows: cascade 1",
                                               "sun shadows: cascade 2",
                                               "sun shadows: cascade 3"};
    beginTimedSpan(pass, CASCADES[std::min(c, 3u)]);
    // The far half of the cascades leaves out what SFS_FAR_CASCADES_EXCLUDE
    // names.
    const bool far = cascades > 1 && c >= cascades / 2;

    for (const Draw& draw :
         cascades > 1 ? m_plan.cascadeDraws(c) : m_plan.shadowDraws())
    {
      const std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];

      if (far && mesh && mesh->outOfFarCascades)
        continue;

      encodeDraw(pass, draw, Sections::All);
    }

    // Grass only into the nearest: further out, a blade's shadow is less than
    // a texel.
    beginTimedSpan(pass, "sun shadows: grass");

    if (c < kGrassShadowCascades)
      encodeGrassShadows(pass, offset, c);
  }

  endTimedSpan(pass);
  endPass(pass);
}

void WebGpuRenderer::encodeLitPass()
{
  const glm::vec3& sky = m_plan.frame().lighting.skyColor;

  // The scene, cleared to the sky: drawn a few samples a pixel, and resolved
  // (averaged) into its texture.
  WGPURenderPassColorAttachment color = {};
  color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  color.loadOp = WGPULoadOp_Clear;
  color.clearValue = WGPUColor{sky.r, sky.g, sky.b, 1.0};

  if (m_sampleCount > 1)
  {
    color.view = m_sceneSamplesView.get();
    color.resolveTarget = m_sceneView.get();
    color.storeOp = WGPUStoreOp_Discard; // the resolve keeps what's needed
  }
  else
  {
    // One sample: drawn straight into the scene's texture, kept.
    color.view = m_sceneView.get();
    color.storeOp = WGPUStoreOp_Store;
  }

  WGPURenderPassDepthStencilAttachment depth = {};
  depth.view = m_depthView.get();
  depth.depthLoadOp = WGPULoadOp_Clear;
  // Kept for depth of field.
  depth.depthStoreOp = m_plan.frame().depthOfField.enabled
                           ? WGPUStoreOp_Store
                           : WGPUStoreOp_Discard;
  depth.depthClearValue = 1.0f;

  WGPURenderPassDescriptor desc = {};
  desc.colorAttachmentCount = 1;
  desc.colorAttachments = &color;
  desc.depthStencilAttachment = &depth;
  desc.timestampWrites = timedRenderPass();

  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);

  if (!m_plan.instances().empty())
    wgpuRenderPassEncoderSetVertexBuffer(
        pass, 1, m_instanceBuffer.get(), 0, WGPU_WHOLE_SIZE);

  // The frame's bindings stay set across the surfaces' pipelines (they share
  // group 0's layout).
  forgetBound();
  wgpuRenderPassEncoderSetBindGroup(pass, 0, m_litBindings.get(), 0, nullptr);
  // Timing (SFS_GPU_TIMING): each big draw on its own, the small ones
  // between them together.
  const bool timeDraws = m_timing && m_context.hasPassTimestamps();

  // Masked sections' depth first (leaves: see cutOutPipeline()); a terrain's
  // once what hides it is drawn.
  const auto drawCutOutDepth = [&](bool terrain)
  {
    if (timeDraws)
      beginTimedSpan(
          pass, terrain ? "lit: terrain depth" : "lit: cut-out depth");

    for (const Draw& draw : m_plan.litDraws())
      if (drawsTerrain(draw) == terrain)
        encodeDraw(pass, draw, Sections::CutOutDepth);
  };
  drawCutOutDepth(false);

  // Nearest first, as near as can be told: what hides the ground, then grass's
  // blades, the depth of the ground they wholly cover, the terrain under it
  // all (what's left of it to see), and last the grass's ground over that.
  const auto drawOpaque = [&](bool terrain)
  {
    bool inSmall = false;

    for (const Draw& draw : m_plan.litDraws())
    {
      if (drawsTerrain(draw) != terrain)
        continue;

      if (timeDraws)
      {
        std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];
        const uint64_t triangles =
            mesh ? uint64_t(mesh->indexCount / 3) * draw.instanceCount : 0;

        // A big draw on its own, under its mesh's label: the same every frame
        // however many instances it draws (RenderStats counts those).
        if (triangles >= 20000)
        {
          if (!mesh->litLabel)
            mesh->litLabel = litLabel(mesh->name, mesh->indexCount / 3);

          beginTimedSpan(pass, mesh->litLabel);
          inSmall = false;
        }
        else if (!inSmall)
        {
          beginTimedSpan(pass, "lit: small draws");
          inSmall = true;
        }
      }

      encodeDraw(pass, draw, Sections::Opaque);
    }
  };
  drawOpaque(false);
  encodeGrassBlades(pass);
  encodeGrassGround(pass, GrassDraw::CoveredGround);
  drawCutOutDepth(true);
  drawOpaque(true);
  encodeGrassGround(pass, GrassDraw::Ground);
  beginTimedSpan(pass, "lit: sky");
  encodeSkyBackground(pass);

  // The see-through pipelines differ from the opaque ones.
  forgetBound();
  beginTimedSpan(pass, "lit: see-through");

  for (const Draw& draw : m_plan.blendDraws())
    encodeDraw(pass, draw, Sections::SeeThrough);

  beginTimedSpan(pass, "lit: rain");
  encodeRain(pass);

  if (m_debugLineVertices > 0)
  {
    beginTimedSpan(pass, "lit: debug lines");
    encodeDebugLines(pass);
  }

  endTimedSpan(pass);
  endPass(pass);
}

bool WebGpuRenderer::ensureRainMap()
{
  if (m_rainMapFull)
    return true;

  const auto size = static_cast<int>(kRainMapResolution);

  if (size > static_cast<int>(m_context.maxTextureSize()))
    return false;

  m_rainMapView = makeDepthTexture(
      m_context.device(),
      glm::ivec2(size),
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding,
      m_rainMap);
  m_rainHeightsView =
      makeRainHeights(m_context.device(), glm::ivec2(size), m_rainHeights);
  m_rainMapFull =
      static_cast<bool>(m_rainMapView) && static_cast<bool>(m_rainHeightsView);
  rebuildLitBindings();
  return m_rainMapFull;
}

void WebGpuRenderer::encodeRainMap()
{
  // Its view-projection, after the cascades'.
  const uint64_t slot = kFaceStride * kMaxShadowCascades;
  const glm::mat4& matrix = m_plan.rainMap().viewProjection;
  wgpuQueueWriteBuffer(m_context.queue(),
                       m_cascadeUniforms.get(),
                       slot,
                       &matrix,
                       sizeof(matrix));

  WGPURenderPassDepthStencilAttachment depth = {};
  depth.view = m_rainMapView.get();
  depth.depthLoadOp = WGPULoadOp_Clear;
  depth.depthStoreOp = WGPUStoreOp_Store;
  depth.depthClearValue = 1.0f;
  // Its heights: none where nothing's drawn (see rainSurfaceHeight()).
  WGPURenderPassColorAttachment heights = {};
  heights.view = m_rainHeightsView.get();
  heights.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  heights.loadOp = WGPULoadOp_Clear;
  heights.storeOp = WGPUStoreOp_Store;
  heights.clearValue = {0.0, 0.0, 0.0, 0.0};
  WGPURenderPassDescriptor desc = {};
  desc.colorAttachmentCount = 1;
  desc.colorAttachments = &heights;
  desc.depthStencilAttachment = &depth;
  desc.timestampWrites = timedRenderPass();
  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);
  forgetBound();

  if (!m_plan.instances().empty())
    wgpuRenderPassEncoderSetVertexBuffer(
        pass, 1, m_instanceBuffer.get(), 0, WGPU_WHOLE_SIZE);

  const auto offset = static_cast<uint32_t>(slot);
  wgpuRenderPassEncoderSetBindGroup(
      pass, 0, m_shadowBindings.get(), 1, &offset);

  // The sun's shadow casters, as its shadow map draws them (grass left out:
  // rain falls through it), and the opaque things in view that don't cast
  // (the ground, often), so rain lands on them and drips find them; less
  // what SFS_RAIN_MAP_EXCLUDE names.
  for (const auto* draws : {&m_plan.shadowDraws(), &m_plan.unshadowedDraws()})
    for (const Draw& draw : *draws)
    {
      const std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];

      if (mesh && mesh->outOfRainMap)
        continue;

      encodeDraw(pass, draw, Sections::RainMap);
    }

  endPass(pass);
}

WGPURenderPipeline WebGpuRenderer::rainPipeline()
{
  if (m_rainPipeline || m_rainBroken)
    return m_rainPipeline.get();

  const WGPUDevice device = m_context.device();
  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(
      wgpu::makeShader(device, shaders::rainPass().c_str(), "rain"));
  // The lit pass's bindings (group 0) only.
  const WGPUBindGroupLayout groups[] = {m_litLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = 1;
  layoutDesc.bindGroupLayouts = groups;
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  // Over what's there by alpha; the target's alpha keeps 1 - the rain over
  // it (temporal anti-aliasing's cue: see taa.wgsl).
  WGPUBlendState blending = {};
  blending.color = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_SrcAlpha,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  blending.alpha = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_Zero,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  WGPUColorTargetState color = {};
  color.format = SCENE_FORMAT;
  color.writeMask = WGPUColorWriteMask_All;
  color.blend = &blending;

  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_rain");
  fragment.targetCount = 1;
  fragment.targets = &color;
  const WGPUDepthStencilState depth =
      depthState(false, WGPUCompareFunction_Less);
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_rain");
  desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  desc.primitive.cullMode = WGPUCullMode_None;
  desc.depthStencil = &depth;
  desc.multisample.count = m_sampleCount;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv("rain");
  m_rainPipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  const std::optional<std::string> error = scope.end();

  if (error || !m_rainPipeline)
  {
    LOG_ERROR("The \"rain\" pipeline doesn't build" +
              (error ? ": " + *error : std::string()));
    m_rainPipeline.reset();
    m_rainBroken = true;
  }

  return m_rainPipeline.get();
}

void WebGpuRenderer::encodeRain(WGPURenderPassEncoder pass)
{
  const uint32_t drops = m_plan.rainDrops();

  if (drops == 0)
    return;

  const WGPURenderPipeline pipeline = rainPipeline();

  if (!pipeline)
    return;

  wgpuRenderPassEncoderSetPipeline(pass, pipeline);
  forgetBound();
  m_boundPipeline = pipeline;
  // Six corners each: two triangles.
  ++m_drawsEncoded;
  wgpuRenderPassEncoderDraw(pass, 6, drops, 0, 0);
}

void WebGpuRenderer::drawLines(std::span<const DebugLineVertex> vertices)
{
  if (!m_plan.open())
    return;

  // Whole lines only.
  m_debugLines.insert(m_debugLines.end(),
                      vertices.begin(),
                      vertices.begin() + (vertices.size() & ~std::size_t{1}));
}

bool WebGpuRenderer::uploadDebugLines()
{
  m_debugLineVertices = 0;

  if (m_debugLines.empty() || !debugLinePipeline())
    return false;

  const WGPUDevice device = m_context.device();

  if (m_debugLines.size() > m_debugLineCapacity)
  {
    // Grown geometrically, so a frame with a few more rarely reallocates.
    m_debugLineCapacity = std::max(
        {m_debugLines.size(), m_debugLineCapacity * 2, std::size_t{4096}});
    m_debugLineBuffer =
        makeBuffer(device,
                   m_debugLineCapacity * sizeof(DebugLineVertex),
                   WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
  }

  wgpuQueueWriteBuffer(m_context.queue(),
                       m_debugLineBuffer.get(),
                       0,
                       m_debugLines.data(),
                       m_debugLines.size() * sizeof(DebugLineVertex));
  // Undone by the composite's exposure (a graded frame's), so the lines
  // show about as coloured.
  const PostUniforms post = m_plan.compositeUniforms(m_sceneSize, m_viewport);
  const bool graded = post.grade.x > 0.5f;
  const glm::vec4 params(
      graded && post.tone.y > 0.0f ? 1.0f / post.tone.y : 1.0f,
      graded ? 1.0f : 0.0f,
      0.0f,
      0.0f);
  wgpuQueueWriteBuffer(
      m_context.queue(), m_debugLineParams.get(), 0, &params, sizeof(params));
  m_debugLineVertices = static_cast<uint32_t>(m_debugLines.size());
  return true;
}

WGPURenderPipeline WebGpuRenderer::debugLinePipeline()
{
  if (m_debugLinePipeline || m_debugLineBroken)
    return m_debugLinePipeline.get();

  const WGPUDevice device = m_context.device();
  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(wgpu::makeShader(
      device, shaders::debugLinePass().c_str(), "debug lines"));

  // Group 1: auto exposure's last correction, and the grading's exposure.
  std::array<WGPUBindGroupLayoutEntry, 2> entries{};
  entries[0].binding = 0;
  entries[0].visibility = WGPUShaderStage_Fragment;
  entries[0].texture.sampleType = WGPUTextureSampleType_Float;
  entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
  entries[1] = wgpu::storageEntry(
      1, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
  WGPUBindGroupLayoutDescriptor layoutEntries = {};
  layoutEntries.entryCount = entries.size();
  layoutEntries.entries = entries.data();
  m_debugLineLayout.reset(
      wgpuDeviceCreateBindGroupLayout(device, &layoutEntries));
  m_debugLineParams =
      makeBuffer(device,
                 sizeof(glm::vec4),
                 WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  std::array<WGPUBindGroupEntry, 2> bound{};
  bound[0].binding = 0;
  bound[0].textureView = m_exposureView[1].get();
  bound[1].binding = 1;
  bound[1].buffer = m_debugLineParams.get();
  bound[1].size = sizeof(glm::vec4);
  WGPUBindGroupDescriptor boundDesc = {};
  boundDesc.layout = m_debugLineLayout.get();
  boundDesc.entryCount = bound.size();
  boundDesc.entries = bound.data();
  m_debugLineBindings.reset(wgpuDeviceCreateBindGroup(device, &boundDesc));

  // The lit pass's bindings (group 0: the frame), then the line's.
  const WGPUBindGroupLayout groups[] = {
      m_litLayout.get(), m_debugLineLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = 2;
  layoutDesc.bindGroupLayouts = groups;
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  const std::array<WGPUVertexAttribute, 2> attributes{
      attribute(
          WGPUVertexFormat_Float32x3, offsetof(DebugLineVertex, position), 0),
      attribute(WGPUVertexFormat_Unorm8x4, offsetof(DebugLineVertex, color), 1),
  };
  WGPUVertexBufferLayout vertices = {};
  vertices.stepMode = WGPUVertexStepMode_Vertex;
  vertices.arrayStride = sizeof(DebugLineVertex);
  vertices.attributeCount = attributes.size();
  vertices.attributes = attributes.data();

  // Over what's there by alpha; the target's alpha keeps 1 - the line over
  // it (temporal anti-aliasing's cue, as rain's).
  WGPUBlendState blending = {};
  blending.color = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_SrcAlpha,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  blending.alpha = {WGPUBlendOperation_Add,
                    WGPUBlendFactor_Zero,
                    WGPUBlendFactor_OneMinusSrcAlpha};
  WGPUColorTargetState color = {};
  color.format = SCENE_FORMAT;
  color.writeMask = WGPUColorWriteMask_All;
  color.blend = &blending;
  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_debugLine");
  fragment.targetCount = 1;
  fragment.targets = &color;
  const WGPUDepthStencilState depth =
      depthState(false, WGPUCompareFunction_LessEqual);
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_debugLine");
  desc.vertex.bufferCount = 1;
  desc.vertex.buffers = &vertices;
  desc.primitive.topology = WGPUPrimitiveTopology_LineList;
  desc.primitive.cullMode = WGPUCullMode_None;
  desc.depthStencil = &depth;
  desc.multisample.count = m_sampleCount;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv("debug lines");
  m_debugLinePipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  const std::optional<std::string> error = scope.end();

  if (error || !m_debugLinePipeline || !m_debugLineBindings)
  {
    LOG_ERROR("The \"debug lines\" pipeline doesn't build" +
              (error ? ": " + *error : std::string()));
    m_debugLinePipeline.reset();
    m_debugLineBroken = true;
  }

  return m_debugLinePipeline.get();
}

void WebGpuRenderer::encodeDebugLines(WGPURenderPassEncoder pass)
{
  if (m_debugLineVertices == 0 || !m_debugLinePipeline)
    return;

  wgpuRenderPassEncoderSetPipeline(pass, m_debugLinePipeline.get());
  forgetBound();
  m_boundPipeline = m_debugLinePipeline.get();
  wgpuRenderPassEncoderSetBindGroup(
      pass, 1, m_debugLineBindings.get(), 0, nullptr);
  wgpuRenderPassEncoderSetVertexBuffer(
      pass,
      0,
      m_debugLineBuffer.get(),
      0,
      m_debugLineVertices * sizeof(DebugLineVertex));
  ++m_drawsEncoded;
  wgpuRenderPassEncoderDraw(pass, m_debugLineVertices, 1, 0, 0);
}

void WebGpuRenderer::encodeDraw(WGPURenderPassEncoder pass,
                                const Draw& draw,
                                Sections which)
{
  // The mesh may have been destroyed between drawMesh() and endFrame().
  const std::optional<GpuMesh>& mesh = m_meshes[draw.meshSlot];

  if (!mesh)
    return;

  for (std::size_t i = 0; i < mesh->sections->size(); ++i)
  {
    const GpuSection& section = (*mesh->sections)[i];
    const GpuMaterial& material = materialFor(*mesh, i, draw);
    const bool blend = isSeeThrough(material.alphaMode);
    const bool opaque = which == Sections::Opaque ||
                        which == Sections::DepthNormals ||
                        which == Sections::CutOutDepth;
    const bool cutOut =
        material.alphaMode == AlphaMode::Mask || material.cutOut;

    if (which == Sections::CutOutDepth && !cutOut)
      continue;

    if (section.indexCount == 0 || (opaque && blend) ||
        (which == Sections::SeeThrough && !blend && !draw.allSections))
      continue;

    WGPURenderPipeline pipeline =
        which == Sections::DepthNormals
            ? depthNormalsPipeline(*material.surface, material.doubleSided)
        : which == Sections::RainMap ? rainMapPipeline(*material.surface)
        : which == Sections::CutOutDepth
            ? cutOutPipeline(*material.surface, true, material.doubleSided)
            : nullptr;

    if (which == Sections::Opaque && cutOut)
      pipeline = cutOutPipeline(*material.surface, false, material.doubleSided);

    if (!pipeline && which != Sections::DepthNormals &&
        which != Sections::RainMap && which != Sections::CutOutDepth)
      pipeline = pipelineFor(
          *material.surface, which, material.alphaMode, material.doubleSided);

    if (!pipeline)
      continue;

    if (pipeline != m_boundPipeline)
    {
      m_boundPipeline = pipeline;
      wgpuRenderPassEncoderSetPipeline(pass, pipeline);
    }

    // The mesh's buffers only once a section draws, and nothing the pass
    // already has set again.
    if (mesh->vertices.get() != m_boundVertices)
    {
      m_boundVertices = mesh->vertices.get();
      wgpuRenderPassEncoderSetVertexBuffer(
          pass, 0, m_boundVertices, 0, WGPU_WHOLE_SIZE);
    }

    if (mesh->indices.get() != m_boundIndices)
    {
      m_boundIndices = mesh->indices.get();
      wgpuRenderPassEncoderSetIndexBuffer(
          pass, m_boundIndices, WGPUIndexFormat_Uint32, 0, WGPU_WHOLE_SIZE);
    }

    if (material.bindings.get() != m_boundMaterial)
    {
      m_boundMaterial = material.bindings.get();
      wgpuRenderPassEncoderSetBindGroup(pass, 1, m_boundMaterial, 0, nullptr);
    }

    ++m_drawsEncoded;
    wgpuRenderPassEncoderDrawIndexed(pass,
                                     section.indexCount,
                                     draw.instanceCount,
                                     section.firstIndex,
                                     0,
                                     draw.firstInstance);
  }
}

WGPURenderPipeline WebGpuRenderer::pipelineFor(const Surface& surface,
                                               Sections which,
                                               AlphaMode mode,
                                               bool twoSided)
{
  switch (which)
  {
  case Sections::All:
    return surface.shadow.get();
  case Sections::SeeThrough:
    if (mode == AlphaMode::Additive)
      return twoSided ? surface.additiveTwoSided.get() : surface.additive.get();

    return twoSided ? surface.blendTwoSided.get() : surface.blend.get();
  case Sections::LightShadow:
    return surface.pointShadow.get();
  case Sections::DepthNormals: // (see depthNormalsPipeline())
  case Sections::RainMap:      // (see rainMapPipeline())
  case Sections::CutOutDepth:  // (see cutOutPipeline())
  case Sections::Opaque:
    break;
  }

  return twoSided ? surface.litTwoSided.get() : surface.lit.get();
}

bool WebGpuRenderer::prepareOcclusion()
{
  if (!m_plan.screenOcclusionOn() || m_occlusionBroken)
    return false;

  const WGPUDevice device = m_context.device();

  // The full-screen passes: the occlusion and its blur, reading a texture
  // texel by texel, with their parameters.
  if (!m_occlusionPipeline)
  {
    ValidationScope scope(m_context);
    std::array<WGPUBindGroupLayoutEntry, 2> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Fragment, WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    WGPUBindGroupLayoutDescriptor layoutDesc = {};
    layoutDesc.entryCount = entries.size();
    layoutDesc.entries = entries.data();
    m_occlusionLayout.reset(
        wgpuDeviceCreateBindGroupLayout(device, &layoutDesc));
    const WGPUBindGroupLayout groups[] = {m_occlusionLayout.get()};
    WGPUPipelineLayoutDescriptor pipelineLayoutDesc = {};
    pipelineLayoutDesc.bindGroupLayoutCount = 1;
    pipelineLayoutDesc.bindGroupLayouts = groups;
    const wgpu::PipelineLayout layout(
        wgpuDeviceCreatePipelineLayout(device, &pipelineLayoutDesc));
    const wgpu::ShaderModule module(wgpu::makeShader(
        device, shaders::occlusionPasses().c_str(), "ambient occlusion"));
    const auto build = [&](const char* entry)
    {
      WGPUColorTargetState color = {};
      color.format = SCENE_FORMAT;
      color.writeMask = WGPUColorWriteMask_All;
      WGPUFragmentState fragment = {};
      fragment.module = module.get();
      fragment.entryPoint = wgpu::sv(entry);
      fragment.targetCount = 1;
      fragment.targets = &color;
      WGPURenderPipelineDescriptor desc = {};
      desc.layout = layout.get();
      desc.vertex.module = module.get();
      desc.vertex.entryPoint = wgpu::sv("vs_main");
      desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
      desc.primitive.cullMode = WGPUCullMode_None;
      desc.multisample.count = 1;
      desc.multisample.mask = 0xFFFFFFFFu;
      desc.fragment = &fragment;
      const std::string label = std::string("ambient occlusion: ") + entry;
      desc.label = wgpu::sv(label.c_str());
      return wgpu::RenderPipeline(
          wgpuDeviceCreateRenderPipeline(device, &desc));
    };
    m_occlusionPipeline = build("fs_occlusion");
    m_occlusionBlurPipeline = build("fs_blur");
    const std::optional<std::string> error = scope.end();

    if (error || !m_occlusionPipeline || !m_occlusionBlurPipeline)
    {
      LOG_ERROR("The \"ambient occlusion\" pipelines don't build" +
                (error ? ": " + *error : std::string()));
      m_occlusionPipeline.reset();
      m_occlusionBlurPipeline.reset();
      m_occlusionBroken = true;
      return false;
    }
  }

  // Its targets at half the viewport's size (rounded up), and each pass's
  // bindings: the occlusion reads the normals, the blur across reads the
  // occlusion, the blur down what that blurred.
  const glm::ivec2 size = glm::max((m_sceneSize + 1) / 2, glm::ivec2(1));

  if (m_occlusion.size == size && m_occlusion.occlusionView)
    return true;

  const auto target = [&](wgpu::Texture& texture)
  {
    WGPUTextureDescriptor desc = {};
    desc.usage =
        WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
    desc.dimension = WGPUTextureDimension_2D;
    desc.size = {
        static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
    desc.format = SCENE_FORMAT;
    desc.mipLevelCount = 1;
    desc.sampleCount = 1;
    texture.reset(wgpuDeviceCreateTexture(device, &desc));
    return wgpu::TextureView(wgpuTextureCreateView(texture.get(), nullptr));
  };
  OcclusionTargets& targets = m_occlusion;
  targets.normalsView = target(targets.normals);
  targets.occlusionView = target(targets.occlusion);
  targets.blurredView = target(targets.blurred);
  targets.depthView = makeDepthTexture(
      device, size, WGPUTextureUsage_RenderAttachment, targets.depth);
  const std::array<WGPUTextureView, 3> sources = {targets.normalsView.get(),
                                                  targets.occlusionView.get(),
                                                  targets.blurredView.get()};

  for (std::size_t i = 0; i < sources.size(); ++i)
  {
    targets.params[i] =
        makeBuffer(device,
                   sizeof(OcclusionUniforms),
                   WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    std::array<WGPUBindGroupEntry, 2> entries{};
    entries[0].binding = 0;
    entries[0].buffer = targets.params[i].get();
    entries[0].size = sizeof(OcclusionUniforms);
    entries[1].binding = 1;
    entries[1].textureView = sources[i];
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_occlusionLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    targets.bindings[i].reset(wgpuDeviceCreateBindGroup(device, &desc));
  }

  targets.size = size;
  rebuildLitBindings();
  return true;
}

void WebGpuRenderer::encodeOcclusion()
{
  const glm::ivec2 size = m_occlusion.size;
  const std::array<glm::ivec2, 3> steps = {
      glm::ivec2(0, 0), glm::ivec2(1, 0), glm::ivec2(0, 1)};

  for (std::size_t i = 0; i < steps.size(); ++i)
  {
    const OcclusionUniforms uniforms = m_plan.occlusionUniforms(size, steps[i]);
    wgpuQueueWriteBuffer(m_context.queue(),
                         m_occlusion.params[i].get(),
                         0,
                         &uniforms,
                         sizeof(uniforms));
  }

  // What's drawn opaque: its normals and depth (0 where nothing is).
  WGPURenderPassColorAttachment color = {};
  color.view = m_occlusion.normalsView.get();
  color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  color.loadOp = WGPULoadOp_Clear;
  color.storeOp = WGPUStoreOp_Store;
  color.clearValue = WGPUColor{0.0, 0.0, 0.0, 0.0};
  WGPURenderPassDepthStencilAttachment depth = {};
  depth.view = m_occlusion.depthView.get();
  depth.depthLoadOp = WGPULoadOp_Clear;
  depth.depthStoreOp = WGPUStoreOp_Discard;
  depth.depthClearValue = 1.0f;
  WGPURenderPassDescriptor desc = {};
  desc.colorAttachmentCount = 1;
  desc.colorAttachments = &color;
  desc.depthStencilAttachment = &depth;
  m_passLabel = "occlusion (depth, normals)";
  desc.timestampWrites = timedRenderPass();
  WGPURenderPassEncoder pass =
      wgpuCommandEncoderBeginRenderPass(m_encoder, &desc);

  if (!m_plan.instances().empty())
    wgpuRenderPassEncoderSetVertexBuffer(
        pass, 1, m_instanceBuffer.get(), 0, WGPU_WHOLE_SIZE);

  const uint32_t offset = 0;
  wgpuRenderPassEncoderSetBindGroup(
      pass, 0, m_shadowBindings.get(), 1, &offset);
  forgetBound();

  for (const Draw& draw : m_plan.litDraws())
    encodeDraw(pass, draw, Sections::DepthNormals);

  endPass(pass);

  // The occlusion, then blurred across and back down.
  m_passLabel = "occlusion (resolve, blur)";
  drawFullscreen(m_occlusion.occlusionView.get(),
                 m_occlusionPipeline.get(),
                 m_occlusion.bindings[0].get(),
                 false);
  drawFullscreen(m_occlusion.blurredView.get(),
                 m_occlusionBlurPipeline.get(),
                 m_occlusion.bindings[1].get(),
                 false);
  drawFullscreen(m_occlusion.occlusionView.get(),
                 m_occlusionBlurPipeline.get(),
                 m_occlusion.bindings[2].get(),
                 false);
}

bool WebGpuRenderer::prepareAir()
{
  // (OpenGL has no arrays of cube shadow maps in compute.)
  if (!m_plan.airGridOn() || m_airBroken || m_context.onOpenGL())
    return false;

  if (m_airGatherPipeline)
    return true;

  const WGPUDevice device = m_context.device();
  ValidationScope scope(m_context);

  // Group 0: what lights the air, at the lit pass's numbers.
  {
    std::array<WGPUBindGroupLayoutEntry, 7> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Compute;
    entries[1].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Compute;
    entries[2].sampler.type = WGPUSamplerBindingType_Comparison;

    for (uint32_t binding = 3; binding <= 5; ++binding)
      entries[binding] =
          wgpu::storageEntry(binding,
                             WGPUShaderStage_Compute,
                             WGPUBufferBindingType_ReadOnlyStorage);

    entries[6].binding = 6;
    entries[6].visibility = WGPUShaderStage_Compute;
    entries[6].texture.sampleType = WGPUTextureSampleType_Depth;
    entries[6].texture.viewDimension = WGPUTextureViewDimension_CubeArray;
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_airLightLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }
  // Group 1: a pass's settings, the grid it reads and the one it writes.
  {
    std::array<WGPUBindGroupLayoutEntry, 4> entries{};
    entries[0] = wgpu::storageEntry(
        0, WGPUShaderStage_Compute, WGPUBufferBindingType_Uniform);
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Compute;
    entries[1].texture.sampleType = WGPUTextureSampleType_Float;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_3D;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Compute;
    entries[2].sampler.type = WGPUSamplerBindingType_Filtering;
    entries[3].binding = 3;
    entries[3].visibility = WGPUShaderStage_Compute;
    entries[3].storageTexture.access = WGPUStorageTextureAccess_WriteOnly;
    entries[3].storageTexture.format = AIR_FORMAT;
    entries[3].storageTexture.viewDimension = WGPUTextureViewDimension_3D;
    WGPUBindGroupLayoutDescriptor desc = {};
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    m_airLayout.reset(wgpuDeviceCreateBindGroupLayout(device, &desc));
  }

  AirGrid grid;
  grid.params = makeBuffer(device,
                           sizeof(AirVolumeUniforms),
                           WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
  grid.gatheredView = makeAirTexture(device, AIR_GRID, grid.gathered);

  for (std::size_t i = 0; i < grid.light.size(); ++i)
    grid.lightViews[i] = makeAirTexture(device, AIR_GRID, grid.light[i]);

  const auto bind =
      [&](const wgpu::TextureView& reads, const wgpu::TextureView& writes)
  {
    std::array<WGPUBindGroupEntry, 4> entries{};
    entries[0].binding = 0;
    entries[0].buffer = grid.params.get();
    entries[0].size = sizeof(AirVolumeUniforms);
    entries[1].binding = 1;
    entries[1].textureView = reads.get();
    entries[2].binding = 2;
    entries[2].sampler = m_skySampler.get();
    entries[3].binding = 3;
    entries[3].textureView = writes.get();
    WGPUBindGroupDescriptor desc = {};
    desc.layout = m_airLayout.get();
    desc.entryCount = entries.size();
    desc.entries = entries.data();
    return wgpu::BindGroup(wgpuDeviceCreateBindGroup(device, &desc));
  };

  for (std::size_t i = 0; i < grid.light.size(); ++i)
  {
    grid.lightPass[i] = bind(grid.lightViews[1 - i], grid.lightViews[i]);
    grid.gatherPass[i] = bind(grid.lightViews[i], grid.gatheredView);
  }

  const std::array<WGPUBindGroupLayout, 2> groups = {
      m_airLightLayout.get(), m_airLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = groups.size();
  layoutDesc.bindGroupLayouts = groups.data();
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));
  const wgpu::ShaderModule module(
      wgpu::makeShader(device, shaders::airVolumePasses().c_str(), "air"));
  const auto build = [&](const char* entry, const char* label)
  {
    WGPUComputePipelineDescriptor desc = {};
    desc.layout = layout.get();
    desc.compute.module = module.get();
    desc.compute.entryPoint = wgpu::sv(entry);
    desc.label = wgpu::sv(label);
    return wgpu::ComputePipeline(
        wgpuDeviceCreateComputePipeline(device, &desc));
  };
  m_airLightPipeline = build("cs_light", "air: light");
  m_airGatherPipeline = build("cs_gather", "air: gather");
  const std::optional<std::string> error = scope.end();

  if (error || !m_airLightPipeline || !m_airGatherPipeline)
  {
    LOG_ERROR("The \"air\" pipelines don't build: fog shows no shadows or "
              "lamps" +
              (error ? ": " + *error : std::string()));
    m_airLightPipeline.reset();
    m_airGatherPipeline.reset();
    m_airBroken = true;
    return false;
  }

  m_air = std::move(grid);
  rebuildLitBindings();
  return true;
}

void WebGpuRenderer::bindAirLight()
{
  if (!m_airLightLayout || m_airBroken)
    return;

  std::array<WGPUBindGroupEntry, 7> entries{};

  for (uint32_t binding = 0; binding < entries.size(); ++binding)
    entries[binding].binding = binding;

  entries[0].buffer = m_frameUniforms.get();
  entries[0].size = sizeof(FrameUniforms);
  entries[1].textureView = m_shadowView.get();
  entries[2].sampler = m_shadowSampler.get();
  entries[3].buffer = m_lightBuffer.get();
  entries[3].size = m_lightCapacity * sizeof(GpuPointLight);
  entries[4].buffer = m_clusterRangeBuffer.get();
  entries[4].size = m_clusterRangeCapacity * sizeof(glm::uvec4);
  entries[5].buffer = m_clusterIndexBuffer.get();
  entries[5].size = m_clusterIndexCapacity * sizeof(uint32_t);
  entries[6].textureView = m_pointShadowCubes.get();
  WGPUBindGroupDescriptor desc = {};
  desc.layout = m_airLightLayout.get();
  desc.entryCount = entries.size();
  desc.entries = entries.data();
  m_airLightBindings.reset(
      wgpuDeviceCreateBindGroup(m_context.device(), &desc));
}

void WebGpuRenderer::encodeAir()
{
  const FrameParams& frame = m_plan.frame();
  const std::size_t turn = m_airFrame % 2;
  m_airFrame = m_airFrame % (2 * AIR_JITTERS) + 1;

  AirVolumeUniforms uniforms = m_plan.airVolumeUniforms();

  // Averaged over frames: each looks somewhere else in the cells. (Not with
  // the first's, nor while lightning flashes, which would trail behind.)
  if (m_airPrevious)
  {
    const float kept = frame.lightning.active ? 0.0f : AIR_KEPT;
    uniforms.params.x = halton(m_airFrame, 2);
    uniforms.previous = m_airPrevious->viewProjection;
    uniforms.previousCamera = glm::vec4(m_airPrevious->camera, kept);
    uniforms.previousForward =
        glm::vec4(m_airPrevious->forward, m_airPrevious->reach);
  }

  m_airPrevious = {.viewProjection = frame.viewProjection,
                   .camera = frame.cameraPosition,
                   .forward = frame.cameraForward,
                   .reach = m_plan.frameUniforms().air.w};
  wgpuQueueWriteBuffer(
      m_context.queue(), m_air.params.get(), 0, &uniforms, sizeof(uniforms));

  const auto workgroups = [](uint32_t cells, uint32_t size)
  { return (cells + size - 1) / size; };
  WGPUComputePassDescriptor passDesc = {};
  passDesc.timestampWrites = timedComputePass();
  const WGPUComputePassEncoder pass =
      wgpuCommandEncoderBeginComputePass(m_encoder, &passDesc);
  wgpuComputePassEncoderSetBindGroup(
      pass, 0, m_airLightBindings.get(), 0, nullptr);
  wgpuComputePassEncoderSetPipeline(pass, m_airLightPipeline.get());
  wgpuComputePassEncoderSetBindGroup(
      pass, 1, m_air.lightPass[turn].get(), 0, nullptr);
  wgpuComputePassEncoderDispatchWorkgroups(
      pass,
      workgroups(AIR_GRID.width, AIR_LIGHT_WORKGROUP),
      workgroups(AIR_GRID.height, AIR_LIGHT_WORKGROUP),
      workgroups(AIR_GRID.depthOrArrayLayers, AIR_LIGHT_WORKGROUP));
  wgpuComputePassEncoderSetPipeline(pass, m_airGatherPipeline.get());
  wgpuComputePassEncoderSetBindGroup(
      pass, 1, m_air.gatherPass[turn].get(), 0, nullptr);
  wgpuComputePassEncoderDispatchWorkgroups(
      pass,
      workgroups(AIR_GRID.width, AIR_GATHER_WORKGROUP),
      workgroups(AIR_GRID.height, AIR_GATHER_WORKGROUP),
      1);
  wgpuComputePassEncoderEnd(pass);
  wgpuComputePassEncoderRelease(pass);
}

void WebGpuRenderer::ensureGrassCulling()
{
  // Its finest level's blocks 2 x 2 of the depths' texels; levels each half
  // the size, as far as a tile's ever tested at (a few blocks across a
  // quarter of the screen or so).
  if (m_grassCulling.from == m_occlusion.size)
    return; // (its depths made again only for a new size)

  const glm::ivec2 size = glm::max(m_occlusion.size / 2, glm::ivec2(1));
  const WGPUDevice device = m_context.device();
  uint32_t levels = 1;

  while (levels < GRASS_CULLING_LEVELS &&
         (std::max(size.x, size.y) >> levels) > 0)
    ++levels;

  WGPUTextureDescriptor desc = {};
  desc.usage =
      WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding;
  desc.dimension = WGPUTextureDimension_2D;
  desc.size = {static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y), 1};
  desc.format = GRASS_CULLING_FORMAT;
  desc.mipLevelCount = levels;
  desc.sampleCount = 1;
  GrassCulling& culling = m_grassCulling;
  culling.texture.reset(wgpuDeviceCreateTexture(device, &desc));
  culling.all.reset(wgpuTextureCreateView(culling.texture.get(), nullptr));
  culling.levels.clear();
  culling.bindings.clear();

  for (uint32_t level = 0; level < levels; ++level)
  {
    WGPUTextureViewDescriptor view = {};
    view.format = GRASS_CULLING_FORMAT;
    view.dimension = WGPUTextureViewDimension_2D;
    view.baseMipLevel = level;
    view.mipLevelCount = 1;
    view.arrayLayerCount = 1;
    view.aspect = WGPUTextureAspect_All;
    culling.levels.emplace_back(
        wgpuTextureCreateView(culling.texture.get(), &view));
    // (The first reads the depths, each next the level before.)
    std::array<WGPUBindGroupEntry, 3> entries{};
    entries[0].binding = 0;
    entries[0].buffer = culling.params.get();
    entries[0].offset = level == 0 ? 0 : kFaceStride;
    entries[0].size = sizeof(glm::ivec4);
    entries[1].binding = 1;
    entries[1].textureView = m_occlusion.normalsView.get();
    entries[2].binding = 2;
    entries[2].textureView =
        level == 0 ? culling.noneView.get() : culling.levels[level - 1].get();
    WGPUBindGroupDescriptor bindings = {};
    bindings.layout = m_grassCullingLayout.get();
    bindings.entryCount = entries.size();
    bindings.entries = entries.data();
    culling.bindings.emplace_back(wgpuDeviceCreateBindGroup(device, &bindings));
  }

  culling.size = size;
  culling.from = m_occlusion.size;

  for (std::optional<GpuGrass>& grass : m_grass)
    if (grass)
      rebuildGrassBindings(*grass);
}

void WebGpuRenderer::encodeGrassCulling()
{
  for (std::size_t level = 0; level < m_grassCulling.levels.size(); ++level)
    drawFullscreen(m_grassCulling.levels[level].get(),
                   m_grassCullingPipeline.get(),
                   m_grassCulling.bindings[level].get(),
                   false);
}

WGPURenderPipeline WebGpuRenderer::depthNormalsPipeline(const Surface& surface,
                                                        bool twoSided)
{
  wgpu::RenderPipeline& pipeline =
      twoSided ? surface.depthNormalsTwoSided : surface.depthNormals;

  if (pipeline || surface.depthNormalsBroken)
    return pipeline.get();

  const WGPUDevice device = m_context.device();
  const std::string label = surface.name + " surface: depth and normals" +
                            (twoSided ? " two-sided" : "");
  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(wgpu::makeShader(
      device,
      shaders::meshPass(surface.wgsl, shaders::meshDepthNormalsWgsl).c_str(),
      label.c_str()));
  const std::array<WGPUBindGroupLayout, 2> groups = {
      m_shadowLayout.get(), surface.materialLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = groups.size();
  layoutDesc.bindGroupLayouts = groups.data();
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  const MeshVertexLayouts layouts;
  const WGPUDepthStencilState depth =
      depthState(true, WGPUCompareFunction_Less);
  WGPUColorTargetState color = {};
  color.format = SCENE_FORMAT;
  color.writeMask = WGPUColorWriteMask_All;
  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_main");
  fragment.targetCount = 1;
  fragment.targets = &color;
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_main");
  desc.vertex.bufferCount = layouts.buffers.size();
  desc.vertex.buffers = layouts.buffers.data();
  desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  desc.primitive.frontFace = WGPUFrontFace_CCW;
  desc.primitive.cullMode = twoSided ? WGPUCullMode_None : WGPUCullMode_Back;
  desc.depthStencil = &depth;
  desc.multisample.count = 1;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv(label.c_str());
  pipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  const std::optional<std::string> error = scope.end();

  if (error || !pipeline)
  {
    LOG_ERROR("The \"" + label + "\" pipeline doesn't build" +
              (error ? ": " + *error : std::string()));
    pipeline.reset();
    surface.depthNormalsBroken = true;
  }

  return pipeline.get();
}

WGPURenderPipeline WebGpuRenderer::cutOutPipeline(const Surface& surface,
                                                  bool depthOnly,
                                                  bool twoSided)
{
  wgpu::RenderPipeline& pipeline =
      depthOnly ? (twoSided ? surface.cutOutDepthTwoSided : surface.cutOutDepth)
                : (twoSided ? surface.cutOutLitTwoSided : surface.cutOutLit);

  if (pipeline || surface.cutOutBroken)
    return pipeline.get();

  const WGPUDevice device = m_context.device();
  const std::string label = surface.name + " surface: cut-out " +
                            (depthOnly ? "depth" : "lit") +
                            (twoSided ? " two-sided" : "");
  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(wgpu::makeShader(
      device,
      (depthOnly
           ? shaders::meshPass(surface.wgsl, shaders::meshCutOutDepthWgsl)
           : shaders::meshPass(
                 surface.wgsl, shaders::litPass(shaders::meshLitVertexWgsl)))
          .c_str(),
      label.c_str()));
  const std::array<WGPUBindGroupLayout, 2> groups = {
      m_litLayout.get(), surface.materialLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = groups.size();
  layoutDesc.bindGroupLayouts = groups.data();
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  // The lit pass's targets (the scene, and the light that blooms), written
  // only when lit.
  const MeshVertexLayouts layouts;
  WGPUDepthStencilState depth =
      depthOnly ? depthState(true, WGPUCompareFunction_Less)
                : depthState(false, WGPUCompareFunction_Equal);

  // A terrain goes the least step behind its own depth, so the ground grass
  // wholly covers, drawn first at that very depth, isn't equal to it and
  // stays (see encodeGrassGround()).
  if (&surface == m_terrain.get())
    depth.depthBias = 1;

  WGPUColorTargetState color = {};
  color.format = SCENE_FORMAT;
  color.writeMask =
      depthOnly ? WGPUColorWriteMask_None : WGPUColorWriteMask_All;

  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_main");
  fragment.targetCount = 1;
  fragment.targets = &color;
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_main");
  desc.vertex.bufferCount = layouts.buffers.size();
  desc.vertex.buffers = layouts.buffers.data();
  desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  desc.primitive.frontFace = WGPUFrontFace_CCW;
  desc.primitive.cullMode = twoSided ? WGPUCullMode_None : WGPUCullMode_Back;
  desc.depthStencil = &depth;
  desc.multisample.count = m_sampleCount;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv(label.c_str());
  pipeline.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  const std::optional<std::string> error = scope.end();

  if (error || !pipeline)
  {
    LOG_ERROR("The \"" + label +
              "\" pipeline doesn't build (it's lit "
              "without)" +
              (error ? ": " + *error : std::string()));
    surface.cutOutDepth.reset();
    surface.cutOutDepthTwoSided.reset();
    surface.cutOutLit.reset();
    surface.cutOutLitTwoSided.reset();
    surface.cutOutBroken = true;
    return nullptr;
  }

  return pipeline.get();
}

WGPURenderPipeline WebGpuRenderer::rainMapPipeline(const Surface& surface)
{
  if (surface.rainMap || surface.rainMapBroken)
    return surface.rainMap.get();

  const WGPUDevice device = m_context.device();
  const std::string label = surface.name + " surface: rain map";
  ValidationScope scope(m_context);
  const wgpu::ShaderModule module(wgpu::makeShader(
      device,
      shaders::meshPass(surface.wgsl, shaders::meshShadowWgsl).c_str(),
      label.c_str()));
  const std::array<WGPUBindGroupLayout, 2> groups = {
      m_shadowLayout.get(), surface.materialLayout.get()};
  WGPUPipelineLayoutDescriptor layoutDesc = {};
  layoutDesc.bindGroupLayoutCount = groups.size();
  layoutDesc.bindGroupLayouts = groups.data();
  const wgpu::PipelineLayout layout(
      wgpuDeviceCreatePipelineLayout(device, &layoutDesc));

  // As the shadow pipeline (see buildSurface()), with the heights' target.
  const MeshVertexLayouts layouts;
  WGPUDepthStencilState depth = depthState(true, WGPUCompareFunction_Less);
  depth.depthBias = 2;
  depth.depthBiasSlopeScale = 2.0f;
  WGPUColorTargetState color = {};
  color.format = WGPUTextureFormat_R32Uint;
  color.writeMask = WGPUColorWriteMask_Red;
  WGPUFragmentState fragment = {};
  fragment.module = module.get();
  fragment.entryPoint = wgpu::sv("fs_rainMap");
  fragment.targetCount = 1;
  fragment.targets = &color;
  WGPURenderPipelineDescriptor desc = {};
  desc.layout = layout.get();
  desc.vertex.module = module.get();
  desc.vertex.entryPoint = wgpu::sv("vs_main");
  desc.vertex.bufferCount = layouts.buffers.size();
  desc.vertex.buffers = layouts.buffers.data();
  desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  desc.primitive.frontFace = WGPUFrontFace_CCW;
  desc.primitive.cullMode = WGPUCullMode_None;
  desc.depthStencil = &depth;
  desc.multisample.count = 1;
  desc.multisample.mask = 0xFFFFFFFFu;
  desc.fragment = &fragment;
  desc.label = wgpu::sv(label.c_str());
  surface.rainMap.reset(wgpuDeviceCreateRenderPipeline(device, &desc));
  const std::optional<std::string> error = scope.end();

  if (error || !surface.rainMap)
  {
    LOG_ERROR("The \"" + label + "\" pipeline doesn't build" +
              (error ? ": " + *error : std::string()));
    surface.rainMap.reset();
    surface.rainMapBroken = true;
  }

  return surface.rainMap.get();
}

const WebGpuRenderer::GpuMesh* WebGpuRenderer::findMesh(MeshHandle mesh) const
{
  if (!mesh.valid() || (mesh.id & kMeshSlotMask) == 0)
    return nullptr;

  const uint32_t index = meshSlotOf(mesh);

  if (index >= m_meshes.size() ||
      m_meshGenerations[index] != mesh.id >> kMeshSlotBits)
    return nullptr;

  const std::optional<GpuMesh>& slot = m_meshes[index];
  return slot ? &*slot : nullptr;
}

} // namespace sfs
