#include "engine/runtime/rendering/renderSystem.h"

#include "engine/core/components/cameraComponent.h"
#include "engine/core/components/cameraFeedComponent.h"
#include "engine/core/components/cameraFollowComponent.h"
#include "engine/core/components/lightningComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/pointLightComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/ecs/query.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/jobs/workerPool.h"
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/ambientOcclusion.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/colorGrading.h"
#include "engine/core/rendering/emissionLights.h"
#include "engine/core/rendering/fog.h"
#include "engine/core/rendering/lighting.h"
#include "engine/core/rendering/lightning.h"
#include "engine/core/rendering/materialGraphCompiler.h"
#include "engine/core/rendering/materialNodes.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/sky.h"
#include "engine/core/rendering/sunShadow.h"
#include "engine/core/sceneData/ambientLighting.h"
#include "engine/core/sceneData/celestialBodies.h"
#include "engine/core/sceneData/clouds.h"
#include "engine/core/sceneData/directionalLighting.h"
#include "engine/core/sceneData/rain.h"
#include "engine/core/sceneData/shaderGlobals.h"
#include "engine/core/sceneData/wind.h"
#include "engine/core/util/clamp.h"
#include "engine/core/util/debugFeatures.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/debug/colliderLines.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/iRenderer.h"
#include "engine/runtime/rendering/util/activeCamera.h"

#include <glm/glm/common.hpp>
#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_transform.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>
#include <glm/glm/geometric.hpp>
#include <glm/glm/matrix.hpp>
#include <glm/glm/trigonometric.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <typeindex>
#include <typeinfo>
#include <utility>
#include <variant>
#include <vector>

namespace
{

// Lightning (see placeLightning()): a strike's channel's light per metre
// (x its brightness), its cloud glow's, how bright its drawn channel is, how
// far from what the camera looks at a strike casts a shadow, and the most
// strikes flashing at once.
constexpr float LIGHTNING_CHANNEL_LIGHT = 60.0f;
constexpr float LIGHTNING_CLOUD_GLOW = 0.18f;
constexpr float LIGHTNING_CHANNEL_GLOW = 40.0f;
constexpr float LIGHTNING_SHADOW_REACH = 1200.0f;
constexpr std::size_t MOST_LIGHTNING_STRIKES = 4;

// The air of a scene without a Wind, and the sky of one without Clouds or
// Rain.
const sfs::Wind kStillAir{.speed = 0.0f, .gustiness = 0.0f};
const sfs::Clouds kClearSky{};
const sfs::Rain kDry{};

// A strike as the lightning functions take it: where it strikes (its
// entity's place in the world) and its settings.
sfs::LightningStrike strikeOf(const sfs::Entity& entity,
                              const sfs::LightningComponent& strike)
{
  sfs::LightningStrike out;
  out.position = sfs::hierarchy::cachedWorldTransform(entity).position;
  out.intensity = strike.intensity;
  out.inCloud = strike.inCloud;
  out.seed = strike.seed;
  return out;
}

// When in its strokes a strike is shown: its hold, or its age.
float shownAge(const sfs::LightningComponent& strike)
{
  return strike.hold >= 0.0f ? strike.hold : strike.age;
}

} // namespace

namespace sfs
{

RenderSystem::RenderSystem(IRenderer& renderer)
    : m_renderer(renderer), m_meshes(renderer)
{
}

RenderSystem::~RenderSystem() = default;

void RenderSystem::create()
{
  // What's on screen moves on in real time, however fast the game's going
  // (its particles keep the game's time with their own time scale).
  setTimeStep(TimeStep::Real);
  // A strike destroyed before it finished frees its channel's meshes.
  observe<LightningComponent>(
      {},
      [this](const Entity& entity)
      {
        if (auto* strike = entity.getComponent<LightningComponent>())
          releaseStrike(*strike);
      });
}

void RenderSystem::update(double deltaTime)
{
  float seconds = 0.0f;

  if (m_animating)
  {
    m_time += deltaTime;
    seconds = static_cast<float>(deltaTime);
    const glm::vec2 velocity = windVelocity(sceneWind());
    m_cloudDrift = driftClouds(m_cloudDrift, velocity, seconds);
    m_rainDrift.advance(velocity, seconds);
  }

  updateLightning(seconds);
  refreshMeshBounds();
  makeFeedPictures();

  // What the modules animate is only seen.
  if (m_renderer.presents())
    updateModules(deltaTime);
}

AmbientOcclusionSettings RenderSystem::effectiveAmbientOcclusion() const
{
  return m_style && m_style->ambientOcclusion ? *m_style->ambientOcclusion
                                              : m_ambientOcclusion;
}

BloomSettings RenderSystem::effectiveBloom() const
{
  if (m_style && m_style->bloom)
    return *m_style->bloom;

  const CameraComponent* camera =
      sceneCamera().getComponent<const CameraComponent>();
  return camera ? bloomOf(*camera) : m_bloom;
}

FogSettings RenderSystem::effectiveFog() const
{
  return m_style && m_style->fog ? *m_style->fog : m_fog;
}

ColorGrading RenderSystem::effectiveGrading() const
{
  return m_style ? m_style->grading : m_grading;
}

HazeSettings RenderSystem::effectiveHaze() const
{
  return m_style && m_style->haze ? *m_style->haze : m_haze;
}

ShadowSettings RenderSystem::effectiveShadows() const
{
  return m_style ? m_style->shadows(m_shadows) : m_shadows;
}

SkySettings RenderSystem::effectiveSky() const
{
  return m_style && m_style->sky ? *m_style->sky : m_sky;
}

Entity RenderSystem::sceneCamera() const
{
  return registry ? findActiveCamera(*registry) : Entity{};
}

bool RenderSystem::setVisualStyle(std::string_view name)
{
  std::string chosen(name); // `name` may be m_styleName itself
  m_style.reset();

  if (!chosen.empty())
  {
    if (m_styleSource)
      m_style = m_styleSource(chosen);
    else
      LOG_ERROR("No visual styles to load '" + chosen + "' from");
  }

  m_styleName = std::move(chosen);
  m_meshes.setMaterialVariant(m_style ? m_style->materialVariant : "");
  m_meshes.setMaterialOverrides(m_style ? m_style->materials
                                        : std::map<std::string, std::string>{});
  return m_styleName.empty() || m_style.has_value();
}

void RenderSystem::setVisualStyle(std::string_view name,
                                  const VisualStyle& style)
{
  m_styleName = std::string(name);
  m_style = style;
  m_meshes.setMaterialVariant(style.materialVariant);
  m_meshes.setMaterialOverrides(style.materials);
}

const Clouds& RenderSystem::sceneClouds() const
{
  const Clouds* clouds =
      registry ? registry->sceneData<const Clouds>() : nullptr;
  return clouds ? *clouds : kClearSky;
}

const Rain& RenderSystem::sceneRain() const
{
  const Rain* rain = registry ? registry->sceneData<const Rain>() : nullptr;
  return rain ? *rain : kDry;
}

const Wind& RenderSystem::sceneWind() const
{
  const Wind* wind = registry ? registry->sceneData<const Wind>() : nullptr;
  return wind ? *wind : kStillAir;
}

glm::vec3 RenderSystem::stepCamera()
{
  // For checking how a view changes as the camera moves (a 3D one): with
  // SFS_CAMERA_STEP="forward,right,up,pan,orbit" (metres along the ground,
  // and degrees: turning where it stands, or round what it looks at), the
  // view steps that far again for each of a screenshot sequence's shots
  // (SFS_SCREENSHOT_FRAME, _EVERY, _COUNT; see WebGpuRenderBackend), half
  // way between them, so it's settled by each. With a sixth value of 1,
  // only grass's camera moves (where it's grown and thinned from), the view
  // held still: what changes is only how grass changes as the camera moves.
  //
  // Or with SFS_CAMERA_TOUR="eye x,y,z,target x,y,z;..." (or '|' between) the
  // view for each shot of the sequence, from each eye looking at its target
  // (the last held), likewise half way between them.
  static const char* const kStep =
      debugFeatures::environment("SFS_CAMERA_STEP");
  static const char* const kTour =
      debugFeatures::environment("SFS_CAMERA_TOUR");
  ++m_renderedFrames;

  if ((!kStep && !kTour) || m_space2D)
    return glm::vec3(0.0f);

  static const auto setting = [](const char* name, int fallback)
  {
    const char* value = debugFeatures::environment(name);
    return value ? std::atoi(value) : fallback;
  };
  static const int first = setting("SFS_SCREENSHOT_FRAME", 60);
  static const int every = std::max(setting("SFS_SCREENSHOT_EVERY", 0), 1);
  static const int count = std::max(setting("SFS_SCREENSHOT_COUNT", 1), 1);

  if (kTour)
  {
    static const std::vector<std::pair<glm::vec3, glm::vec3>> tour = []
    {
      std::vector<std::pair<glm::vec3, glm::vec3>> views;
      std::string text(kTour);
      std::size_t at = 0;

      while (at <= text.size())
      {
        const std::size_t end =
            std::min(text.find_first_of(";|", at), text.size());
        glm::vec3 eye(0.0f), target(0.0f);

        if (std::sscanf(text.substr(at, end - at).c_str(),
                        "%f,%f,%f,%f,%f,%f",
                        &eye.x,
                        &eye.y,
                        &eye.z,
                        &target.x,
                        &target.y,
                        &target.z) == 6)
          views.emplace_back(eye, target);

        at = end + 1;
      }

      return views;
    }();

    if (tour.empty())
      return glm::vec3(0.0f);

    const int shot = std::clamp((m_renderedFrames - first + every / 2) / every,
                                0,
                                static_cast<int>(tour.size()) - 1);
    const auto& [eye, target] = tour[std::size_t(shot)];
    m_camera.setPose(
        eye, target - eye, glm::max(glm::distance(eye, target), 0.1f));
    return glm::vec3(0.0f);
  }

  float step[6] = {};
  std::sscanf(kStep,
              "%f,%f,%f,%f,%f,%f",
              &step[0],
              &step[1],
              &step[2],
              &step[3],
              &step[4],
              &step[5]);
  const Camera held = m_camera;
  const int steps =
      std::clamp((m_renderedFrames - first + every / 2) / every, 0, count - 1);
  const float n = static_cast<float>(steps);
  // Moved, then orbited round what it looks at, then turned where it stands.
  m_camera.target += m_camera.groundForward() * (step[0] * n) +
                     m_camera.groundRight() * (step[1] * n) +
                     glm::vec3(0.0f, 0.0f, step[2] * n);
  m_camera.yaw += glm::radians(step[4] * n);
  const glm::vec3 eye = m_camera.position();
  m_camera.yaw += glm::radians(step[3] * n);
  m_camera.target = eye + m_camera.viewDirection() * m_camera.distance;

  if (step[5] != 1.0f)
    return glm::vec3(0.0f);

  const glm::vec3 offset = m_camera.position() - held.position();
  m_camera = held;
  return offset;
}

namespace
{
// SFS_DRAW_COLLIDERS=1 (or 0): over the scene's setting, for test runs.
// Read once; a release export ignores it, and says so once.
std::optional<bool> drawCollidersFromEnvironment()
{
  static const std::optional<bool> value = []() -> std::optional<bool>
  {
    const char* text = std::getenv("SFS_DRAW_COLLIDERS");

    if (!text || !*text)
      return std::nullopt;

    return std::string_view(text) != "0";
  }();
  return value;
}
} // namespace

void RenderSystem::render()
{
  m_stats = {};
  followSceneCamera();
  const glm::vec3 grassCameraOffset = stepCamera();

  // Nothing's seen (a headless run): only what game code reads from the
  // modules is kept current, from the camera as it is.
  if (!m_renderer.presents())
  {
    m_context.viewportSize = m_renderer.viewportSize();
    m_context.space2D = m_space2D ? &*m_space2D : nullptr;
    m_context.camera = &m_camera;
    m_context.meshes = &m_meshes;
    prepareModules(m_context);
    m_debugLines.clear();
    return;
  }

  if (!buildContext(m_renderer.viewportSize()))
  {
    m_debugLines.clear();
    return;
  }

  const std::optional<FeedView> feed = chooseFeed();

  prepareModules(m_context);
  m_commands.clear();

  for (auto& [type, module] : m_modules)
  {
    const profiling::Scope timed("render/emit ", typeid(*module));
    module->emit(m_context, m_commands);
  }

  emitLightning();

  // Opaque before transparent; within a pass, group by mesh so a backend can
  // keep its bindings between neighbouring draws.
  // Grass is opaque, after the meshes.
  const auto order = [](const AnyRenderCommand& command)
  {
    if (const auto* mesh = std::get_if<MeshDrawCommand>(&command))
      return std::tuple(static_cast<int>(mesh->pass), 0, mesh->mesh.id);

    if (const auto* grass = std::get_if<GrassDrawCommand>(&command))
      return std::tuple(
          static_cast<int>(RenderPass::Opaque), 1, grass->grass.id);

    // UI last (it's drawn over the finished frame anyway).
    return std::tuple(std::numeric_limits<int>::max(), 0, 0u);
  };
  {
    SFS_PROFILE_SCOPE("render/sort commands");
    std::stable_sort(m_commands.begin(),
                     m_commands.end(),
                     [&](const AnyRenderCommand& a, const AnyRenderCommand& b)
                     { return order(a) < order(b); });
  }

  FrameParams frame;
  frame.view = m_camera.viewMatrix();
  frame.projection =
      m_camera.projectionMatrix(static_cast<float>(m_context.viewportSize.x) /
                                static_cast<float>(m_context.viewportSize.y));
  frame.viewProjection = m_context.viewProjection;
  frame.cameraPosition = m_camera.position();
  frame.grassCameraOffset = grassCameraOffset;
  frame.cameraForward = m_camera.viewDirection();
  frame.cameraTarget = m_camera.target;
  frame.nearPlane = m_camera.nearPlane;
  frame.farPlane = m_camera.farPlane;
  const Entity camera = sceneCamera();
  // The look: the scene's own, or its visual style's.
  frame.bloom = effectiveBloom();
  frame.grading = effectiveGrading();

  if (m_style)
    frame.lightBalance = m_style->lightBalance();

  frame.lighting = m_worldLighting;
  frame.wind = sceneWind();
  frame.sway = registry && registry->sceneData<const Wind>()
                   ? windSway(frame.wind)
                   : 0.0f;
  frame.rainfall = unitInterval(sceneRain().intensity);
  frame.cloudDrift = m_cloudDrift;
  gatherShaderGlobals(
      registry ? registry->sceneData<const ShaderGlobals>() : nullptr,
      frame.globals);

  for (const std::size_t slot : {kShaderGlobalWetness, kShaderGlobalPuddles})
    frame.globals[slot].x = unitInterval(frame.globals[slot].x);

  frame.rainDrift = m_rainDrift.drift;
  frame.rainWind =
      m_rainDrift.started ? m_rainDrift.wind : windVelocity(frame.wind);
  frame.lightning = m_lightning;
  // Haze is distance from the camera, which in a 2D game is the same for
  // everything on its plane: there it would only fog the whole picture.
  const HazeSettings haze = effectiveHaze();
  frame.haze = m_space2D ? HazeSettings{0.0f, haze.distance} : haze;
  // So are height fog, ambient occlusion, contact shadows and rain: a 3D
  // world's.
  frame.rain.enabled = false;

  if (!m_space2D)
  {
    frame.fog = effectiveFog();
    frame.ambientOcclusion = effectiveAmbientOcclusion();
    frame.contactShadows = effectiveContactShadows();
    frame.rain = effectiveRain();
    frame.temporalAntiAliasing = effectiveTemporalAntiAliasing();
  }

  // Depth of field, like bloom, is the scene camera's; focused where the view
  // is (the editor's orbit target, while it looks around freely).
  if (const CameraComponent* lens =
          camera.getComponent<const CameraComponent>())
    frame.depthOfField = depthOfFieldOf(*lens);

  frame.focusDistance = m_camera.distance;
  frame.pointLights = m_pointLights;
  frame.decals = m_decals;
  frame.shadows = effectiveShadows();
  frame.shadows.enabled = m_context.shadowsEnabled;
  frame.lightViewProjection = m_lightViewProjection;
  frame.cascades = m_cascades;
  frame.time = static_cast<float>(m_time);
  // Held at a moment (SFS_HOLD_TIME=<seconds>), so the wind's still from
  // frame to frame: for comparing screenshots.
  static const char* const kHoldTime =
      debugFeatures::environment("SFS_HOLD_TIME");

  if (kHoldTime)
    frame.time = static_cast<float>(std::atof(kHoldTime));

  frame.sky = m_frameSky;

  m_renderer.beginFrame(frame);

  if (feed && m_feedFilming)
    m_renderer.beginFeed(*feed, m_feedFilming->texture());

  {
    SFS_PROFILE_SCOPE("render/submit commands");

    for (const AnyRenderCommand& command : m_commands)
      std::visit([this](const auto& concrete) { submit(concrete); }, command);
  }

  // Debug lines (debug features only): the game's, and the colliders.
  if (debugFeatures::enabled())
  {
    SFS_PROFILE_SCOPE("render/debug lines");

    if (effectiveDrawColliders() && registry)
      m_stats.colliders =
          colliderLines::appendAll(*registry, m_space2D, m_debugLines);

    m_stats.debugLines = m_debugLines.lineCount();

    if (!m_debugLines.empty())
      m_renderer.drawLines(m_debugLines.vertices());
  }
  else
    effectiveDrawColliders(); // says once that it's ignored, if it's asked for

  m_debugLines.clear();
  {
    SFS_PROFILE_SCOPE("render/renderer end frame");
    m_renderer.endFrame();
  }

  m_stats.pointLights = m_pointLights.size();
}

ContactShadowSettings RenderSystem::effectiveContactShadows() const
{
  return m_style && m_style->contactShadows ? *m_style->contactShadows
                                            : m_contactShadows;
}

bool RenderSystem::effectiveDrawColliders() const
{
  if (!debugFeatures::enabled())
  {
    static bool told = false;

    if (!told && (drawCollidersFromEnvironment().value_or(false) ||
                  m_forcedDrawColliders.value_or(false) || m_drawColliders))
    {
      told = true;
      LOG_INFO("Draw colliders ignored: debug features are off in a release "
               "build");
    }

    return false;
  }

  if (m_forcedDrawColliders)
    return *m_forcedDrawColliders;

  if (const std::optional<bool> environment = drawCollidersFromEnvironment())
    return *environment;

  return m_drawColliders;
}

RainSettings RenderSystem::effectiveRain() const
{
  return m_style && m_style->rain ? *m_style->rain : m_rain;
}

bool RenderSystem::effectiveTemporalAntiAliasing() const
{
  if (m_forcedTemporalAntiAliasing)
    return *m_forcedTemporalAntiAliasing;

  return m_style && m_style->temporalAntiAliasing
             ? *m_style->temporalAntiAliasing
             : m_temporalAntiAliasing;
}

Ray RenderSystem::screenRay(const glm::vec2& pixel) const
{
  return m_camera.screenRay(pixel, drawnViewportSize());
}

std::optional<glm::vec2>
RenderSystem::worldToScreen(const glm::vec3& point) const
{
  return m_camera.worldToScreen(point, drawnViewportSize());
}

glm::vec2 RenderSystem::drawnViewportSize() const
{
  // The size the scene was last drawn at: between frames a backend may report
  // another (the window, while the scene draws into an editor viewport).
  glm::ivec2 size = m_context.viewportSize;

  if (size.x <= 0 || size.y <= 0)
    size = m_renderer.viewportSize();

  return glm::vec2(std::max(size.x, 1), std::max(size.y, 1));
}

namespace
{
// A camera feed's picture, at its size.
std::shared_ptr<RenderTexture> pictureFor(const CameraFeedComponent& feed)
{
  return std::make_shared<RenderTexture>(glm::ivec2(feed.width, feed.height));
}
} // namespace

std::shared_ptr<const RenderTexture> RenderSystem::cameraFeed(Entity entity)
{
  CameraFeedComponent* lens = entity.getComponent<CameraFeedComponent>();

  if (!lens)
    return nullptr;

  if (!lens->picture)
    lens->picture = pictureFor(*lens);

  return lens->picture;
}

void RenderSystem::finishSkyWork()
{
  if (m_skyJob.valid())
    m_skyJob.wait();

  m_skyFinished = true;
}

bool RenderSystem::buildContext(const glm::ivec2& viewport)
{
  if (viewport.x <= 0 || viewport.y <= 0)
    return false;

  const float aspect =
      static_cast<float>(viewport.x) / static_cast<float>(viewport.y);

  m_context.viewportSize = viewport;
  m_context.space2D = m_space2D ? &*m_space2D : nullptr;
  m_context.camera = &m_camera;
  m_context.viewProjection = m_camera.viewProjection(aspect);
  m_context.frustum = Frustum::fromViewProjection(m_context.viewProjection);

  // The scene's light; a physical sky's sun and moon where its celestial
  // bodies are.
  const bool physicalSky = !m_space2D && effectiveSky().physical();
  m_worldLighting =
      sceneLighting(sceneDataOf<DirectionalLighting>(),
                    sceneDataOf<AmbientLighting>(),
                    sceneDataOf<Clouds>(),
                    physicalSky ? sceneDataOf<CelestialBodies>() : nullptr);

  // A visual style tints the sky (its sun and ambient light are re-balanced
  // as they light each surface: FrameParams::lightBalance).
  if (m_style)
    m_worldLighting.skyColor *= m_style->skyScale();

  // A 2D game's sun shines from a direction of its own space (its plane's x
  // and y, and z up from it): into the world's.
  if (m_space2D)
  {
    const glm::vec3 sun = m_space2D->direction(m_worldLighting.sun.direction);

    if (glm::dot(sun, sun) > 0.0f)
      m_worldLighting.sun.direction = glm::normalize(sun);
  }

  const glm::vec3 sun = m_worldLighting.sun.direction;
  m_toSun = glm::dot(sun, sun) > 1e-12f ? glm::normalize(sun)
                                        : glm::vec3(0.0f, 0.0f, 1.0f);

  // Clouds dim the sun. Once it has set, the moon (a 3D world's) is the
  // light that shines and casts shadows, fading in through twilight.
  const float clear = clearSky(m_worldLighting.cloudCover);
  m_worldLighting.sun.diffuseStrength *= clear;
  m_moonShare = m_space2D ? 0.0f : moonlight(m_worldLighting);
  m_moonLit = m_moonShare > 0.0f && m_toSun.z <= 0.0f;

  if (m_moonLit)
  {
    const MoonLight& moon = m_worldLighting.moon;
    m_worldLighting.sun.direction = glm::normalize(moon.direction);
    m_worldLighting.sun.color = moon.color;
    m_worldLighting.sun.diffuseStrength = moon.diffuseStrength * m_moonShare;
  }

  // A sun (or moon) below the horizon casts nothing, so skip the shadow pass
  // entirely.
  m_context.shadowsEnabled =
      m_shadows.enabled && m_worldLighting.sun.direction.z > 0.0f;
  m_cascades = {};

  if (m_context.shadowsEnabled)
    fitShadows(effectiveShadows(), aspect);

  updateSky();

  placeLightning();
  gatherPointLights();
  m_context.lighting = &m_worldLighting;
  m_context.pointLights = &m_pointLights;
  m_decals.clear();
  m_context.decals = &m_decals;
  m_context.shadowedLights = &m_shadowedLights;
  m_context.meshes = &m_meshes;
  return true;
}

std::optional<FeedView> RenderSystem::chooseFeed()
{
  m_context.feedOn = false;
  m_feedFilming = nullptr;

  if (!registry)
    return std::nullopt;

  if (m_space2D)
    return std::nullopt;

  SFS_PROFILE_SCOPE("render/camera feed");
  const double now = std::chrono::duration<double>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();

  // The one most overdue of those shown (each due `rate` times a second).
  Entity chosen;
  CameraFeedComponent* chosenFeed = nullptr;
  double mostLate = -1.0;

  for (auto [entity, feed] :
       registry->query<With<TransformComponent>, CameraFeedComponent>())
  {
    if (!feed.picture)
      continue;

    const auto& lens = feed;
    const glm::ivec2 size = glm::max(glm::ivec2(lens.width, lens.height), 1);

    if (feed.picture->size() != size)
      feed.picture->resize(size);

    if (!lens.enabled || !m_renderer.textureShown(feed.picture->texture().id))
      continue;

    const double late =
        now - feed.filmed - 1.0 / std::max(double(lens.rate), 0.1);

    if (late >= 0.0 && late > mostLate)
    {
      mostLate = late;
      chosen = entity;
      chosenFeed = &feed;
    }
  }

  if (!chosenFeed)
    return std::nullopt;

  // (Not let fall behind further than a frame: a feed shown again after a
  // while starts its beat afresh.)
  const CameraFeedComponent* lens = chosenFeed;
  const double period = 1.0 / std::max(double(lens->rate), 0.1);
  chosenFeed->filmed = mostLate > period ? now : now - mostLate;
  m_feedFilming = chosenFeed->picture.get();

  // Its view: along the entity's +X, +Z up, as a camera entity's.
  const glm::mat4 world = hierarchy::cachedWorldMatrix(chosen);
  Camera camera;
  camera.setPose(
      glm::vec3(world[3]), glm::vec3(world[0]), 10.0f, glm::vec3(world[2]));
  camera.projection = Camera::Projection::Perspective;
  camera.fieldOfView =
      glm::radians(std::clamp(lens->fieldOfView, 1.0f, 170.0f));
  camera.nearPlane = std::max(lens->nearPlane, 0.001f);
  camera.farPlane = std::max(lens->farPlane, camera.nearPlane * 2.0f);
  const glm::ivec2 size = m_feedFilming->size();
  const float aspect = static_cast<float>(size.x) / static_cast<float>(size.y);

  FeedView view;
  view.view = camera.viewMatrix();
  view.projection = camera.projectionMatrix(aspect);
  view.viewProjection = camera.viewProjection(aspect);
  view.cameraPosition = camera.position();
  view.cameraForward = camera.viewDirection();
  view.nearPlane = camera.nearPlane;
  view.farPlane = camera.farPlane;
  view.size = size;
  view.grassBlades = lens->grassBlades;
  view.grassReach = std::max(lens->grassReach, 1.0f);
  m_context.feedOn = true;
  m_context.feedFrustum = Frustum::fromViewProjection(view.viewProjection);
  return view;
}

void RenderSystem::fitShadows(const ShadowSettings& shadows, float aspect)
{
  const uint32_t resolution = m_renderer.shadowMapResolution();
  // Cascades are a 3D world's, and only as many as the renderer can hold.
  const uint32_t cascades =
      m_space2D ? 1u
                : std::min({shadows.cascades,
                            m_renderer.capabilities().sunShadowCascades,
                            kMaxShadowCascades});

  if (cascades <= 1)
  {
    m_lightViewProjection = fitSunShadow(m_worldLighting.sun.direction,
                                         m_camera.target,
                                         shadows.distance,
                                         resolution);
    m_context.shadowFrustum =
        Frustum::fromViewProjection(m_lightViewProjection);
    return;
  }

  CascadeView view;
  view.position = m_camera.position();
  view.forward = m_camera.viewDirection();
  view.perspective = m_camera.projection == Camera::Projection::Perspective;

  if (view.perspective)
  {
    const float up = std::tan(m_camera.fieldOfView * 0.5f);
    view.halfExtent = {up * aspect, up};
  }
  else
    view.halfExtent = glm::vec2(aspect, 1.0f) * (m_camera.orthoHeight * 0.5f);

  view.nearPlane = m_camera.nearPlane;
  view.farPlane = m_camera.farPlane;
  m_cascades = fitSunCascades(m_worldLighting.sun.direction,
                              view,
                              cascades,
                              shadows.cascadeDistance,
                              shadows.cascadeSplit,
                              resolution);
  m_lightViewProjection = m_cascades.cascades[0].viewProjection;
  m_context.shadowFrustum = Frustum::fromViewProjection(
      cascadeBounds(m_worldLighting.sun.direction, m_cascades));
}

void RenderSystem::followSceneCamera()
{
  // Late as possible, so this frame's moves of the camera entity are seen.
  if (!m_followSceneCamera)
    return;

  const Entity camera = sceneCamera();
  const CameraComponent* lens = camera.getComponent<const CameraComponent>();
  const CameraFollowComponent* cameraFollow =
      camera.getComponent<const CameraFollowComponent>();

  if (!m_space2D)
  {
    if (!lens)
      return;

    viewThrough(*lens, hierarchy::cachedWorldMatrix(camera), m_camera);

    // A follow's shake moves the view across itself (as it moves a flat
    // or isometric camera across the ground).
    if (cameraFollow)
    {
      const glm::vec2 shake = cameraFollow->shakeOffset;
      const glm::vec3 right = m_camera.groundRight();
      const glm::vec3 up = glm::cross(right, m_camera.viewDirection());
      m_camera.target += right * shake.x + up * shake.y;
    }

    return;
  }

  if (!lens)
  {
    // No camera entity: the view the scene was saved with, over the same
    // point and as zoomed in, but always straight at the plane.
    constexpr float BACK = 50000.0f;
    m_camera.setPose(glm::vec3(m_camera.target.x, m_camera.target.y, BACK),
                     glm::vec3(0.0f, 0.0f, -1.0f),
                     BACK,
                     glm::vec3(0.0f, 1.0f, 0.0f));
    m_camera.projection = Camera::Projection::Orthographic;
    m_camera.nearPlane = 1.0f;
    m_camera.farPlane = BACK * 2.0f;
    return;
  }

  // A 2D game's camera: over its point of the plane, looking straight at it
  // (up the screen: the plane's up), shaken across it.
  glm::vec2 point = hierarchy::cachedWorldTransform(camera).position2D();

  if (cameraFollow)
    point += cameraFollow->shakeOffset * glm::vec2(1.0f, m_space2D->ySign());

  const glm::vec3 centre = m_space2D->place(point);
  const float back = std::max(lens->farPlane * 0.5f, 1.0f);
  m_camera.setPose(glm::vec3(centre.x, centre.y, back),
                   glm::vec3(0.0f, 0.0f, -1.0f),
                   back,
                   glm::vec3(0.0f, 1.0f, 0.0f));
  m_camera.projection = lens->orthographic ? Camera::Projection::Orthographic
                                           : Camera::Projection::Perspective;
  const float magnify = std::max(lens->zoom, 0.01f);
  m_camera.orthoHeight = lens->orthoHeight / magnify;
  m_camera.fieldOfView = glm::radians(lens->fieldOfView);
  m_camera.nearPlane = lens->nearPlane;
  m_camera.farPlane = lens->farPlane;
}

void RenderSystem::makeFeedPictures()
{
  if (!registry)
    return;

  for (CameraFeedComponent& feed : registry->query<CameraFeedComponent>())
  {
    if (!feed.picture)
      feed.picture = pictureFor(feed);
  }
}

void RenderSystem::refreshMeshBounds()
{
  if (!registry)
    return;

  for (MeshRendererComponent& renderer :
       registry->query<MeshRendererComponent>())
  {
    if (renderer.mesh == renderer.boundsOf)
      continue;

    if (const Aabb* bounds = m_meshes.bounds(renderer.mesh))
    {
      renderer.bounds = *bounds;
      renderer.boundsOf = renderer.mesh;
    }
    else
    {
      // Not loaded yet: tried again next update.
      renderer.bounds = Aabb{};
      renderer.boundsOf = MeshHandle{};
    }
  }
}

void RenderSystem::updateSky()
{
  const SkySettings settings = effectiveSky();

  if (!settings.physical() || m_space2D)
  {
    m_frameSky.physical.reset();
    return;
  }

  const bool rebuilt = !m_physicalSky || settings != m_physicalSkySettings;

  if (rebuilt)
  {
    m_physicalSky = std::make_shared<const PhysicalSky>(settings);
    m_physicalSkySettings = settings;
  }

  const glm::vec3 toSun = m_toSun;
  const float night = PhysicalSky::nightScale(m_moonShare);
  const SkyClouds clouds{std::clamp(m_worldLighting.cloudCover, 0.0f, 1.0f),
                         unitInterval(sceneClouds().darkness)};

  // The sky's diffuse light and reflections change slowly with the sun (and
  // the moon's glow, and the clouds): work them out again once it's moved a
  // quarter of a degree (a tenth near the horizon, where the light changes
  // fastest; a day/night cycle moves it every frame), the glow changed a few
  // percent or the clouds a little. That takes a couple of milliseconds
  // (twice that under clouds), so it's done in the background, the frame
  // easing toward each as it comes (see m_skyFrom); but a new sky has none
  // to ease from.
  auto workOut = [](std::shared_ptr<const PhysicalSky> model,
                    glm::vec3 sun,
                    float glow,
                    SkyClouds clouds)
  {
    SkyLight light;
    light.irradiance = model->irradiance(sun, glow, clouds);
    light.groundLight = model->groundRadiance(sun, glow, clouds);
    const glm::vec3 up(0.0f, 0.0f, 1.0f);
    light.clearSkyLight = clouds.cover > 0.0f
                              ? model->irradiance(sun, glow).at(up)
                              : light.irradiance.at(up);
    light.model = std::move(model);
    light.toSun = sun;
    light.night = glow;
    light.clouds = clouds;
    return light;
  };
  const double now = std::chrono::duration<double>(
                         std::chrono::steady_clock::now().time_since_epoch())
                         .count();
  // What's shown now: between the two, as far as the easing's got.
  auto shown = [this](double at)
  {
    const float t = m_skyEasing > 0.0
                        ? static_cast<float>(std::clamp(
                              (at - m_skyCame) / m_skyEasing, 0.0, 1.0))
                        : 1.0f;
    SkyLight light = m_skyTo;

    for (std::size_t i = 0; i < light.irradiance.coefficients.size(); ++i)
      light.irradiance.coefficients[i] =
          glm::mix(m_skyFrom.irradiance.coefficients[i],
                   m_skyTo.irradiance.coefficients[i],
                   t);

    light.groundLight = glm::mix(m_skyFrom.groundLight, m_skyTo.groundLight, t);
    light.clearSkyLight =
        glm::mix(m_skyFrom.clearSkyLight, m_skyTo.clearSkyLight, t);
    light.night = glm::mix(m_skyFrom.night, m_skyTo.night, t);
    return light;
  };
  auto use = [&](const SkyLight& light, bool ease)
  {
    m_skySun = light.toSun;
    m_skyNight = light.night;
    m_skyClouds = light.clouds;

    if (ease)
    {
      // Over a little longer than it was since the last was asked for (the
      // sun moved as far as it did over that), so it's still easing when
      // the next comes (at most half a second: a sudden change, e.g. the
      // weather forced, goes quickly).
      m_skyFrom = shown(now);
      m_skyEasing =
          std::clamp(1.25 * (light.asked - m_skyTo.asked), 1.0 / 120.0, 0.5);
    }
    else
    {
      m_skyFrom = light;
      m_skyEasing = 0.0;
    }

    m_skyTo = light;
    m_skyCame = now;
  };

  if (m_skyJob.valid() &&
      m_skyJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
  {
    const SkyLight light = m_skyJob.get();

    // (Unless the sky it was for has gone since.)
    if (light.model == m_physicalSky)
      use(light, m_frameSky.physical != nullptr);
  }

  // (Waited for: shown at once.)
  if (m_skyFinished)
  {
    m_skyFrom = m_skyTo;
    m_skyEasing = 0.0;
    m_skyFinished = false;
  }

  const bool fresh = rebuilt || !m_frameSky.physical;

  if (fresh)
  {
    SkyLight light = workOut(m_physicalSky, toSun, night, clouds);
    light.asked = now;
    use(light, false);
  }
  else
  {
    constexpr float RESKY = 0.99999048f;      // cos(0.25 degrees)
    constexpr float RESSKY_LOW = 0.99999848f; // cos(0.1 degrees)
    const bool low = std::min(std::abs(toSun.z), std::abs(m_skySun.z)) < 0.17f;
    const bool moved = glm::dot(toSun, m_skySun) < (low ? RESSKY_LOW : RESKY) ||
                       std::abs(night - m_skyNight) > 0.03f * m_skyNight ||
                       std::abs(clouds.cover - m_skyClouds.cover) > 0.01f ||
                       std::abs(clouds.darkness - m_skyClouds.darkness) > 0.01f;

    if (moved && !m_skyJob.valid())
    {
      if (!m_skyWorker)
        m_skyWorker = std::make_unique<WorkerPool>(1);

      auto job = std::make_shared<std::packaged_task<SkyLight()>>(
          [workOut, model = m_physicalSky, toSun, night, clouds, now]
          {
            SkyLight light = workOut(model, toSun, night, clouds);
            light.asked = now;
            return light;
          });
      m_skyJob = job->get_future();
      m_skyWorker->submit([job] { (*job)(); });
    }
  }

  const SkyLight light = shown(now);
  m_clearSkyLight = light.clearSkyLight;
  m_frameSky.toSun = toSun;
  m_frameSky.irradiance = light.irradiance;
  m_frameSky.groundLight = light.groundLight;
  m_frameSky.night = light.night;
  // The sky's textures, drawn again (on the GPU: a fraction of a
  // millisecond) once the sun's moved a twentieth of a degree, or their
  // light or the clouds changed a little: often enough not to step.
  constexpr float REDRAW = 0.99999962f; // cos(0.05 degrees)
  auto luminance = [](glm::vec3 c)
  { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; };
  const float ground = luminance(light.groundLight);

  if (fresh || glm::dot(toSun, m_skyDrawnSun) < REDRAW ||
      std::abs(ground - m_skyDrawnGround) > 0.02f * m_skyDrawnGround ||
      std::abs(light.night - m_skyDrawnNight) > 0.01f * m_skyDrawnNight ||
      std::abs(clouds.cover - m_skyDrawnCover) > 0.005f)
  {
    m_skyDrawnSun = toSun;
    m_skyDrawnGround = ground;
    m_skyDrawnNight = light.night;
    m_skyDrawnCover = clouds.cover;
    ++m_frameSky.revision;
  }

  m_frameSky.physical = m_physicalSky;
  // The sun itself, every frame (it's cheap), so it sets smoothly; once it
  // has, the moon. Then what eyes adapt to: the light as it would be without
  // the clouds (eyes adapt to the dusk, not the weather: an overcast day
  // stays dull, a cloudy night darker than a clear one).
  const float clear = clearSky(m_worldLighting.cloudCover);
  const glm::vec3 toLight =
      m_moonLit ? glm::normalize(m_worldLighting.sun.direction) : toSun;
  m_frameSky.sunLight = m_moonLit
                            ? m_physicalSky->moonLight(toLight, m_moonShare)
                            : m_physicalSky->sunLight(toSun) * clear;
  m_frameSky.adaptation = m_physicalSky->adaptation(
      toLight, m_frameSky.sunLight / clear, m_clearSkyLight);
  m_frameSky.lampScale = m_physicalSky->lampScale(m_frameSky.adaptation);
  m_frameSky.scale = m_style ? m_style->skyScale() : glm::vec3(1.0f);
  // The moon's disk, unless it's below the horizon or behind clouds.
  const MoonLight& moon = m_worldLighting.moon;
  m_frameSky.toMoon = glm::dot(moon.direction, moon.direction) > 1e-12f
                          ? glm::normalize(moon.direction)
                          : glm::vec3(0.0f, 0.0f, -1.0f);
  m_frameSky.moonPhase = std::clamp(moon.phase, 0.0f, 1.0f);
  m_frameSky.cloudCover = clouds.cover;
  m_frameSky.moonLit = m_moonLit;

  // The clouds' light: the sun's at their height (it lights them a little
  // after it has set), or once the moon has taken over, the moon's (above
  // them: not dimmed by them).
  m_frameSky.cloudDarkness = clouds.darkness;
  // (The sun's lights them still for a moment after the moon takes over,
  // from where it is: they don't go dark at once.)
  const glm::vec3 cloudSun = m_physicalSky->cloudSunLight(toSun);

  if (m_moonLit)
  {
    const glm::vec3 cloudMoon =
        m_physicalSky->moonLight(toLight, m_moonShare / clear);
    m_frameSky.cloudLight = cloudMoon + cloudSun;
    m_frameSky.cloudBase =
        PhysicalSky::cloudBase(cloudMoon, toLight, m_clearSkyLight, clouds) +
        PhysicalSky::cloudBase(cloudSun, toSun, glm::vec3(0.0f), clouds);
  }
  else
  {
    m_frameSky.cloudLight = cloudSun;
    m_frameSky.cloudBase =
        PhysicalSky::cloudBase(cloudSun, toSun, m_clearSkyLight, clouds);
  }

  // The sky's textures draw the clouds as they are where the camera is: again
  // once they've drifted (or it's moved) 30 m.
  if (clouds.cover > 0.0f)
  {
    const glm::vec2 origin =
        glm::vec2(m_camera.position()) * 0.001f + m_cloudDrift;

    if (glm::length(origin - m_skyCloudOrigin) > 0.03f)
    {
      m_skyCloudOrigin = origin;
      ++m_frameSky.revision;
    }
  }
}

namespace
{

// The light a point of a graph material's surface gives off, as it's drawn:
// its emission, gone where the material cuts the point out, and faded with it
// where it's see-through.
glm::vec3 glowAt(const MeshMaterial& material,
                 const materialGraph::SurfacePoint& point)
{
  const materialGraph::SurfaceValues surface = material.shader->evaluate(
      point, material.shaderParameters, material.shaderTextures);
  const glm::vec3 emission = glm::max(surface.emission, glm::vec3(0.0f));

  switch (material.alphaMode)
  {
  case AlphaMode::Opaque:
    return emission;
  case AlphaMode::Mask:
    return surface.alpha < surface.alphaClip ? glm::vec3(0.0f) : emission;
  case AlphaMode::Blend:
  case AlphaMode::Additive:
    return emission * std::clamp(surface.alpha, 0.0f, 1.0f);
  }

  return emission;
}

// The light leaving a point in every direction (what lights its
// surroundings), for a material whose glow depends on where it's seen from (a
// glowing rim): its glow seen from eight directions spread as light leaves a
// surface (more straight out than sideways: two rings, at 30 and 60 degrees
// from the normal, of four each), averaged. Others' glow is the same from
// anywhere, and is worked out once.
glm::vec3 glowLeaving(const MeshMaterial& material,
                      materialGraph::SurfacePoint point,
                      bool viewDependent)
{
  if (!viewDependent)
    return glowAt(material, point);

  const glm::vec3 normal = point.normal;
  glm::vec3 sum(0.0f);

  for (int ring = 0; ring < 2; ++ring)
  {
    const float out = ring == 0 ? 0.8660254f : 0.5f;  // cos 30, cos 60
    const float side = ring == 0 ? 0.5f : 0.8660254f; // sin

    for (int k = 0; k < 4; ++k)
    {
      const float angle = 1.5707963f * (static_cast<float>(k) + 0.5f * ring);
      point.toView = normal * out + (point.tangent * std::cos(angle) +
                                     point.bitangent * std::sin(angle)) *
                                        side;
      sum += glowAt(material, point);
    }
  }

  return sum / 8.0f;
}

// What of the point a material's glow depends on (glowAt()).
materialGraph::PointInputs glowReads(const MeshMaterial& material)
{
  using namespace materialGraph;
  PointInputs reads = material.shader->reads(kEmission);

  if (material.alphaMode != AlphaMode::Opaque)
    reads |= material.shader->reads(kAlpha);

  if (material.alphaMode == AlphaMode::Mask)
    reads |= material.shader->reads(kAlphaClip);

  return reads;
}

} // namespace

namespace
{

// The point-shadow choices settings() offers.
constexpr std::array<uint32_t, 5> POINT_SHADOW_COUNTS{0, 4, 8, 16, 32};
constexpr std::array<uint32_t, 4> POINT_SHADOW_RESOLUTIONS{128, 256, 512, 1024};

// The choice nearest `value` (it may have been set from code to another).
template <std::size_t N>
int choiceOf(const std::array<uint32_t, N>& choices, uint32_t value)
{
  int best = 0;

  for (std::size_t i = 1; i < N; ++i)
    if (std::abs(int64_t(choices[i]) - int64_t(value)) <
        std::abs(int64_t(choices[best]) - int64_t(value)))
      best = static_cast<int>(i);

  return best;
}

} // namespace

std::vector<ModuleSetting> RenderSystem::settings()
{
  std::vector<ModuleSetting> out = {
      settings::boolean(
          "Sun shadows",
          [this] { return m_shadows.enabled; },
          [this](bool v) { m_shadows.enabled = v; }),
      settings::boolean(
          "Temporal anti-aliasing",
          [this] { return m_temporalAntiAliasing; },
          [this](bool v) { m_temporalAntiAliasing = v; }),
      settings::floatRange(
          "Shadow softness",
          0.0f,
          4.0f,
          [this] { return m_shadows.softness; },
          [this](float v) { m_shadows.softness = v; }),
      settings::floatRange(
          "Shadow bias",
          0.0f,
          0.01f,
          [this] { return m_shadows.depthBias; },
          [this](float v) { m_shadows.depthBias = v; }),
      settings::enumChoice(
          "Point light shadows",
          {"None", "4", "8", "16", "32"},
          [this]
          { return choiceOf(POINT_SHADOW_COUNTS, m_shadows.pointLights); },
          [this](int v) { m_shadows.pointLights = POINT_SHADOW_COUNTS[v]; }),
      settings::enumChoice(
          "Point shadow detail",
          {"128", "256", "512", "1024"},
          [this] {
            return choiceOf(
                POINT_SHADOW_RESOLUTIONS, m_shadows.pointResolution);
          },
          [this](int v)
          { m_shadows.pointResolution = POINT_SHADOW_RESOLUTIONS[v]; }),
  };

  // One shadow map covers a distance around what the camera looks at;
  // cascades (Scene Settings' Sky & Shadows) reach along the view instead.
  if (m_shadows.cascades <= 1 || m_space2D)
    out.insert(out.begin() + 1,
               settings::floatRange(
                   "Shadow distance",
                   5.0f,
                   200.0f,
                   [this] { return m_shadows.distance; },
                   [this](float v) { m_shadows.distance = v; }));

  // Haze is a 3D world's.
  if (!m_space2D)
    out.insert(out.end(),
               {
                   settings::floatRange(
                       "Haze",
                       0.0f,
                       1.0f,
                       [this] { return m_haze.strength; },
                       [this](float v) { m_haze.strength = v; }),
                   settings::floatRange(
                       "Haze distance",
                       5.0f,
                       1000.0f,
                       [this] { return m_haze.distance; },
                       [this](float v) { m_haze.distance = v; }),
               });

  out.push_back(settings::enumChoice(
      "Projection",
      {"Perspective", "Orthographic"},
      [this] { return static_cast<int>(m_camera.projection); },
      [this](int v)
      { m_camera.projection = static_cast<Camera::Projection>(v); }));
  return out;
}

void RenderSystem::forEachModule(
    const std::function<void(std::type_index, Module&, const RenderContext&)>&
        fn)
{
  for (auto& [type, module] : m_modules)
    fn(type, *module, m_context);
}

void RenderSystem::chooseShadowedLights()
{
  // Of the lights that cast shadows and reach into view, the ones nearest
  // what the camera looks at (nearer the more they reach), up to the budget.
  // The rest cast none this frame.
  m_shadowedLights.clear();
  std::vector<std::size_t>& candidates = m_shadowCandidates;
  candidates.clear();

  for (std::size_t i = 0; i < m_pointLights.size(); ++i)
  {
    PointLight& light = m_pointLights[i];

    if (!light.castsShadow)
      continue;

    // An unlit light (a flash between flashes) casts nothing to see, so it
    // spends no shadow map.
    if (light.intensity <= 0.0f)
    {
      light.castsShadow = false;
      continue;
    }

    // By day, under a physical sky, a lamp too dim to see casts nothing
    // either.
    if (m_frameSky.physical &&
        PhysicalSky::lampShadow(light.intensity, m_frameSky.lampScale) <= 0.0f)
    {
      light.castsShadow = false;
      continue;
    }

    const glm::vec4 bounds = lightBounds(light);
    const glm::vec3 reach(bounds.w);

    if (!m_context.frustum.intersects(
            Aabb{glm::vec3(bounds) - reach, glm::vec3(bounds) + reach}))
    {
      light.castsShadow = false;
      continue;
    }

    candidates.push_back(i);
  }

  const std::size_t budget = m_shadows.pointLights;

  if (candidates.size() > budget)
  {
    const glm::vec3 focus = m_camera.target;
    const auto score = [&](std::size_t i)
    {
      const PointLight& light = m_pointLights[i];
      return glm::distance(light.position, focus) - light.radius;
    };
    std::nth_element(candidates.begin(),
                     candidates.begin() + static_cast<std::ptrdiff_t>(budget),
                     candidates.end(),
                     [&](std::size_t a, std::size_t b)
                     { return score(a) < score(b); });

    for (std::size_t k = budget; k < candidates.size(); ++k)
      m_pointLights[candidates[k]].castsShadow = false;

    candidates.resize(budget);
  }

  for (const std::size_t i : candidates)
    m_shadowedLights.push_back(m_pointLights[i]);

  m_stats.shadowedLights = m_shadowedLights.size();
}

void RenderSystem::emitLightning()
{
  if (m_space2D || !registry)
    return;

  // As bright to the eye by day as at night (emission is drawn x the
  // lamps' scale): far brighter than anything else in view, so it blooms.
  const float lamp =
      m_frameSky.physical ? std::max(m_frameSky.lampScale, 0.1f) : 1.0f;

  for (auto [entity, strike] :
       registry->query<LightningComponent, With<TransformComponent>>())
  {
    if (strike.finished || !strike.shaped)
      continue;

    const LightningStrike shape = strikeOf(entity, strike);
    const float age = shownAge(strike);
    const float light = lightningChannelBrightness(shape, age) *
                        std::max(strike.intensity, 0.0f) *
                        (LIGHTNING_CHANNEL_GLOW / lamp);

    if (light <= 0.0f)
      continue;

    // One striking further off than the camera sees is drawn nearer,
    // smaller: the same on the screen (over everything nearer than it, as
    // it would be). (A near one's top may reach past it, into the cloud.)
    glm::mat4 model(1.0f);
    const glm::vec3 eye = m_camera.position();
    const float within = m_camera.farPlane * 0.8f;
    const float farthest = glm::distance(eye, shape.position);

    if (farthest > within)
    {
      const float shrink = within / farthest;
      model = glm::translate(glm::mat4(1.0f), eye) *
              glm::scale(glm::mat4(1.0f), glm::vec3(shrink)) *
              glm::translate(glm::mat4(1.0f), -eye);
    }

    // Branches are lit by the first stroke; the later ones mostly follow
    // the main channel.
    const float branches =
        light * (1.0f - 0.8f * std::clamp((age - 0.03f) / 0.07f, 0.0f, 1.0f));

    for (const auto& [mesh, glow] : {std::pair(strike.channel, light),
                                     std::pair(strike.branches, branches)})
    {
      if (!mesh.valid())
        continue;

      MeshDrawCommand command;
      command.pass = RenderPass::Transparent;
      command.mesh = mesh;
      command.instances.push_back(
          MeshInstance{model, glm::vec4(glm::vec3(glow), 1.0f)});
      m_commands.push_back(std::move(command));
    }
  }
}

void RenderSystem::gatherEmissionLights()
{
  using materialGraph::PointInputs;
  m_sharedEmission.clear();

  if (!registry)
    return;

  const float time = static_cast<float>(m_time);
  // A sample as a point of the surface, in the mesh's space or (with `model`)
  // placed in the world.
  const auto pointOf = [time](const SurfaceSample& sample,
                              const glm::mat4* model,
                              const glm::mat3* normals)
  {
    materialGraph::SurfacePoint point;
    point.uv = sample.uv;
    point.vertexColor = sample.vertexColor;
    point.time = time;
    point.position = model
                         ? glm::vec3(*model * glm::vec4(sample.position, 1.0f))
                         : sample.position;
    point.normal =
        normals ? glm::normalize(*normals * sample.normal) : sample.normal;
    const glm::vec3 alongU =
        model ? glm::mat3(*model) * sample.alongU : sample.alongU;
    const glm::vec3 upImage =
        model ? glm::mat3(*model) * sample.upImage : sample.upImage;
    materialGraph::tangentFrame(
        point.normal, alongU, upImage, point.tangent, point.bitangent);
    point.toView = point.normal; // glowLeaving() looks from around it
    return point;
  };

  for (auto [entity, renderer] :
       registry->query<With<TransformComponent>, MeshRendererComponent>())
  {
    if (!renderer.emitsLight || renderer.tint.a <= 0.0f ||
        renderer.lightStrength <= 0.0f || renderer.lightRange <= 0.0f)
      continue;

    const std::size_t sections = m_meshes.sectionCount(renderer.mesh);

    m_glow.clear();
    bool placed = false;
    glm::mat4 model(1.0f);
    glm::mat3 normals(1.0f);
    float areaScale =
        1.0f; // |det|: a sample's area scales by this x |normals x n|

    for (std::size_t s = 0; s < sections; ++s)
    {
      // The slot's material, as MeshModule draws it.
      const MeshMaterial* material = nullptr;

      if (s < renderer.materials.size())
        material =
            m_meshes.materialData(m_meshes.material(renderer.materials[s]));

      if (!material)
        material = m_meshes.sectionMaterial(renderer.mesh, s);

      if (!material || !material->shader)
        continue; // the standard surface gives off no light

      const std::span<const SurfaceSample> samples =
          m_meshes.surfaceSamples(renderer.mesh, s);

      if (samples.empty())
        continue;

      const PointInputs reads = glowReads(*material);
      const bool viewDependent = any(reads & PointInputs::ToView);
      const bool shared = !any(reads & materialGraph::kPlacedInputs);
      const std::vector<glm::vec3>* sharedGlow = nullptr;

      if (shared)
      {
        // Worked out once a frame for every object with these samples and
        // material; empty if none of it glows.
        auto [it, added] =
            m_sharedEmission.try_emplace(SampleKey{samples.data(), material});

        if (added)
        {
          std::vector<glm::vec3>& glow = it->second;

          if (!any(reads))
            glow.assign(
                samples.size(),
                glowAt(*material, pointOf(samples[0], nullptr, nullptr)));
          else
            for (const SurfaceSample& sample : samples)
              glow.push_back(glowLeaving(
                  *material, pointOf(sample, nullptr, nullptr), viewDependent));

          if (std::all_of(glow.begin(),
                          glow.end(),
                          [](const glm::vec3& g)
                          { return g == glm::vec3(0.0f); }))
            glow.clear();
        }

        if (it->second.empty())
          continue;

        sharedGlow = &it->second;
      }

      if (!placed)
      {
        placed = true;
        model = hierarchy::cachedWorldMatrix(entity);
        normals = glm::transpose(glm::inverse(glm::mat3(model)));
        areaScale = std::abs(glm::determinant(glm::mat3(model)));
      }

      for (std::size_t i = 0; i < samples.size(); ++i)
      {
        const SurfaceSample& sample = samples[i];
        const glm::vec3 glow =
            sharedGlow ? (*sharedGlow)[i]
                       : glowLeaving(*material,
                                     pointOf(sample, &model, &normals),
                                     viewDependent);

        if (glow == glm::vec3(0.0f))
          continue;

        m_glow.push_back(GlowPoint{
            glm::vec3(model * glm::vec4(sample.position, 1.0f)),
            sample.area * areaScale * glm::length(normals * sample.normal),
            glow * renderer.tint.a,
        });
      }
    }

    const std::size_t first = m_pointLights.size();
    emissionLights(
        m_glow, renderer.lightStrength, renderer.lightRange, m_pointLights);

    if (!renderer.lightCastsShadows)
      for (std::size_t i = first; i < m_pointLights.size(); ++i)
        m_pointLights[i].castsShadow = false;
  }
}

void RenderSystem::gatherPointLights()
{
  m_pointLights.clear();

  if (!registry)
    return;

  for (auto [entity, light] :
       registry->query<With<TransformComponent>, PointLightComponent>())
  {
    if (light.intensity <= 0.0f || light.radius <= 0.0f)
      continue;

    // A 2D game's lights are where they are on its plane, at their height
    // above it (offset z). A flat game's shine from in front of the plane.
    float radius = light.radius;
    glm::vec3 position;

    if (m_space2D)
    {
      radius *= m_space2D->scale();
      const TransformComponent transform =
          hierarchy::cachedWorldTransform(entity);
      const glm::vec2 offset(light.offset.x, light.offset.y);

      if (m_space2D->projection == Space2D::Projection::Isometric)
        position = m_space2D->place(transform.position2D() + offset,
                                    transform.position.z + light.offset.z);
      else
      {
        position = m_space2D->place(transform.position2D() + offset);
        position.z += std::max(light.offset.z, radius * 0.25f);
      }
    }

    // A 3D game's spots shine along their entity's +x.
    glm::vec3 spotDirection(0.0f);

    if (!m_space2D)
    {
      const glm::mat4 world = hierarchy::cachedWorldMatrix(entity);
      position = glm::vec3(world * glm::vec4(light.offset, 1.0f));

      if (light.spot)
        spotDirection = glm::vec3(world[0]);
    }

    PointLight gathered{
        position,
        light.color,
        light.intensity,
        radius,
        light.castsShadow,
        PointLight{}.shadowNear,
        light.sourceRadius,
    };

    if (light.spot)
      setSpot(gathered, spotDirection, light.innerAngle, light.outerAngle);

    m_pointLights.push_back(gathered);
  }

  const std::size_t placed = m_pointLights.size();
  gatherEmissionLights();
  m_stats.emissionLights = m_pointLights.size() - placed;

  if (m_pointLights.size() > kMaxPointLights)
  {
    // Keep the lights nearest what the camera is looking at.
    const glm::vec3 focus = m_camera.target;
    const auto nearer = [&focus](const PointLight& a, const PointLight& b)
    {
      const glm::vec3 da = a.position - focus;
      const glm::vec3 db = b.position - focus;
      return glm::dot(da, da) < glm::dot(db, db);
    };
    std::partial_sort(m_pointLights.begin(),
                      m_pointLights.begin() + kMaxPointLights,
                      m_pointLights.end(),
                      nearer);
    m_pointLights.resize(kMaxPointLights);
  }

  // A near strike's shadow: a light (lighting nothing itself: the lit
  // shader lights by the channel) where its channel's light comes from, as
  // seen from what the camera looks at, reaching a little past it. Last, so
  // the frame keeps it out of the clusters.
  if (m_lightning.channel && m_frameSky.physical && m_lightningLight > 0.02f)
  {
    const glm::vec3 focus = m_camera.target;
    const glm::vec3 centre =
        lightningLightCentre(m_lightning.low, m_lightning.high, focus);
    const float away = glm::distance(centre, focus);

    if (away < LIGHTNING_SHADOW_REACH)
    {
      if (m_pointLights.size() >= kMaxPointLights)
        m_pointLights.resize(kMaxPointLights - 1);

      PointLight light;
      light.position = centre;
      light.color = glm::vec3(1.0f);
      light.intensity = 1000.0f; // (its shadow always shows)
      light.radius = away + 250.0f;
      light.castsShadow = true;
      light.shadowNear = 2.0f;
      m_lightning.shadowLight = static_cast<int>(m_pointLights.size());
      m_pointLights.push_back(light);
    }
  }

  chooseShadowedLights();

  if (m_lightning.shadowLight >= 0 &&
      !m_pointLights[static_cast<std::size_t>(m_lightning.shadowLight)]
           .castsShadow)
    m_lightning.shadowLight = -1;
}

void RenderSystem::placeLightning()
{
  m_lightning = {};
  m_lightningLight = 0.0f;

  if (m_space2D || !registry)
    return;

  // The brightest strike now lights the scene (they rarely overlap).
  Entity brightestEntity;
  const LightningComponent* brightest = nullptr;

  for (auto [entity, strike] :
       registry->query<LightningComponent, With<TransformComponent>>())
  {
    if (strike.finished || !strike.shaped)
      continue;

    m_lightning.active = true;
    const float light =
        lightningBrightness(strikeOf(entity, strike), shownAge(strike)) *
        std::max(strike.intensity, 0.0f);

    if (light > m_lightningLight)
    {
      m_lightningLight = light;
      brightest = &strike;
      brightestEntity = entity;
    }
  }

  if (!brightest)
    return;

  // A strike's light, bluish white: its channel's, a metre of it (about
  // the sun's light at noon on what faces it from a kilometre off), and the
  // cloud base glowing around it (dimmer the less cloud there is to light).
  const glm::vec3 color(0.82f, 0.86f, 1.0f);
  const float cloud =
      0.15f + 0.85f * std::clamp(m_worldLighting.cloudCover, 0.0f, 1.0f);
  m_lightning.channel = !brightest->inCloud;
  m_lightning.low = strikeOf(brightestEntity, *brightest).position;
  m_lightning.high = brightest->top;

  if (m_lightning.channel)
    m_lightning.channelLight =
        color * (LIGHTNING_CHANNEL_LIGHT * m_lightningLight);

  m_lightning.cloudGlow = color * (LIGHTNING_CLOUD_GLOW * m_lightningLight *
                                   cloud * (brightest->inCloud ? 0.8f : 1.0f));
  m_lightning.glowRadius = brightest->inCloud ? 2500.0f : 1800.0f;
}

void RenderSystem::releaseStrike(LightningComponent& strike)
{
  for (MeshHandle* mesh : {&strike.channel, &strike.branches})
  {
    if (mesh->valid())
      m_meshes.remove(*mesh);

    *mesh = {};
  }
}

void RenderSystem::submit(const UiDrawCommand& command)
{
  if (command.list &&
      (!command.list->quads.empty() || !command.list->parts.empty()))
    m_renderer.drawUi(*command.list);
}

void RenderSystem::submit(const GrassDrawCommand& command)
{
  if (!m_renderer.capabilities().grass)
    return;

  m_renderer.drawGrass(GrassBatch{command.grass,
                                  command.material,
                                  command.mesh,
                                  command.model,
                                  command.shape,
                                  command.stiffness,
                                  command.drawDistance,
                                  command.castsShadows,
                                  command.selfShadow,
                                  command.ground,
                                  command.vigour});
  m_stats.grassFields += 1;
}

void RenderSystem::submit(const MeshDrawCommand& command)
{
  if (command.instances.empty() && command.shadowInstances.empty() &&
      command.lightShadowInstances.empty() && command.feedInstances.empty())
    return;

  // Commands name meshes by library handle; a stand-in that has loaded since
  // is a different renderer mesh.
  m_renderer.drawMesh(MeshBatch{m_meshes.gpuHandle(command.mesh),
                                command.pass == RenderPass::Transparent,
                                command.materials,
                                command.instances,
                                command.shadowInstances,
                                command.lightShadowInstances,
                                command.feedInstances});

  m_stats.drawCalls += 1;
  m_stats.instances += command.instances.size();
  m_stats.largestBatch =
      std::max(m_stats.largestBatch, command.instances.size());
  m_stats.shadowInstances += command.shadowInstances.size();
  m_stats.lightShadowInstances += command.lightShadowInstances.size();
}

void RenderSystem::updateLightning(float seconds)
{
  if (!registry)
    return;

  std::size_t flashing = 0;

  for (auto [entity, strike] :
       registry->query<LightningComponent, With<TransformComponent>>())
  {
    if (strike.finished)
      continue;

    // Lightning is a 3D world's.
    if (m_space2D)
    {
      strike.finished = true;
      continue;
    }

    if (!strike.shaped)
    {
      const LightningStrike shape = strikeOf(entity, strike);
      strike.shaped = true;
      strike.age = 0.0f;
      strike.duration = lightningDuration(shape);
      const float cloudBase = PhysicalSky::kCloudAltitude * 1000.0f;
      strike.top = shape.inCloud
                       ? glm::vec3(glm::vec2(shape.position), cloudBase)
                       : lightningTop(shape, cloudBase);

      if (!shape.inCloud)
      {
        // Its ribbons face the camera (where it was last drawn from: a
        // strike's over before it can move far), a few pixels wide however
        // far off.
        const glm::vec3 eye = m_camera.position();
        const glm::vec3 nearest =
            lightningLightCentre(shape.position, strike.top, eye);
        strike.width = std::max(0.8f, glm::distance(eye, nearest) * 0.0013f);
        const std::vector<LightningSegment> segments =
            lightningChannel(shape, strike.top);
        const MeshData channel =
            lightningMesh(segments, eye, strike.width, false);
        const MeshData branches =
            lightningMesh(segments, eye, strike.width, true);

        if (!channel.empty())
          strike.channel = m_meshes.add(channel);

        if (!branches.empty())
          strike.branches = m_meshes.add(branches);
      }
    }

    if (strike.hold < 0.0f)
      strike.age += seconds;

    if (strike.hold < 0.0f && strike.age > strike.duration)
    {
      releaseStrike(strike);
      strike.finished = true;
      continue;
    }

    ++flashing;
  }

  // One with nowhere to strike (no TransformComponent) is finished at once.
  for (auto [entity, strike] :
       registry->query<LightningComponent, Excluding<TransformComponent>>())
  {
    if (strike.finished)
      continue;

    strike.finished = true;
    LOG_WARN("A lightning strike (entity " + std::to_string(entity.getId()) +
             ") has no TransformComponent to strike at; finished it");
  }

  // A few at once: the oldest give way.
  for (; flashing > MOST_LIGHTNING_STRIKES; --flashing)
  {
    LightningComponent* oldest = nullptr;

    for (LightningComponent& strike : registry->query<LightningComponent>())
      if (!strike.finished && (!oldest || strike.age > oldest->age))
        oldest = &strike;

    if (!oldest)
      break;

    releaseStrike(*oldest);
    oldest->finished = true;
  }
}

} // namespace sfs
