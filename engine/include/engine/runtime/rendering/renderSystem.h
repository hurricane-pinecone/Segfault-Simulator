#pragma once

#include "engine/core/ecs/ecs.h"
#include "engine/core/ecs/moduleSettings.h"
#include "engine/core/rendering/ambientOcclusion.h"
#include "engine/core/rendering/camera.h"
#include "engine/core/rendering/colorGrading.h"
#include "engine/core/rendering/contactShadows.h"
#include "engine/core/rendering/debugLines.h"
#include "engine/core/rendering/emissionLights.h"
#include "engine/core/rendering/fog.h"
#include "engine/core/rendering/lighting.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/projectedDecal.h"
#include "engine/core/rendering/rain.h"
#include "engine/core/rendering/sky.h"
#include "engine/core/rendering/sunShadow.h"
#include "engine/core/rendering/visualStyle.h"
#include "engine/core/sceneData/clouds.h"
#include "engine/core/sceneData/rain.h"
#include "engine/core/sceneData/wind.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/meshLibrary.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/modules/renderModuleHost.h"
#include "engine/runtime/rendering/renderContext.h"
#include "engine/runtime/rendering/renderStats.h"
#include "engine/runtime/rendering/renderTexture.h"
#include "engine/runtime/rendering/space2D.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>

#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace sfs
{

class WorkerPool;
struct LightningComponent;

class IRenderer;

/**
 * The render system, for every style of game: owns the scene's camera and
 * meshes, hosts the render modules (sprites, particles, decals, voxels,
 * grass, UI...), and drives an IRenderer each frame. A flat or isometric game
 * gives it a Space2D (setSpace2D()).
 *
 * What the scene shows it reads live each frame, where it lives: the scene's
 * DirectionalLighting, AmbientLighting, Clouds, Rain, Wind, ShaderGlobals
 * and, under a physical sky, CelestialBodies (scene data), and its lights and
 * lightning strikes (PointLightComponent and LightningComponent entities). A
 * game changes them there, never through this system.
 *
 * Each frame it builds a RenderContext (camera, frusta, lighting, the point
 * lights gathered from PointLightComponent entities), lets every module emit
 * commands, sorts them, and submits them to the renderer. Features are modules
 * (registration is the enable); MeshModule draws MeshRendererComponent
 * entities.
 *
 * Game code uses it through the facilities (docs/runtime/facilities):
 * graphics() for its modules, stats and textures, meshes() for its meshes,
 * cameras() for its camera and screen rays, debugDraw() for its debug lines.
 */
class RenderSystem : public System, public RenderModuleHost<RenderContext>
{
public:
  explicit RenderSystem(IRenderer& renderer);
  ~RenderSystem() override;

  RenderSystem(const RenderSystem&) = delete;
  RenderSystem& operator=(const RenderSystem&) = delete;

  /**
   * The camera the scene renders through. While following the scene camera
   * (below) and the scene has a camera entity, each frame overwrites it from
   * that entity, so move the entity instead; otherwise game code drives it.
   */
  Camera& camera() { return m_camera; }
  const Camera& camera() const { return m_camera; }

  /**
   * Render through the scene's camera entity (sceneCamera()) when it has one.
   * On by default; an editor turns it off to look around freely while editing.
   */
  void setFollowSceneCamera(bool follow) { m_followSceneCamera = follow; }
  bool followsSceneCamera() const { return m_followSceneCamera; }

  /**
   * The first entity with an active CameraComponent and a
   * TransformComponent, in id order; invalid if there is none.
   */
  Entity sceneCamera() const;

  /**
   * The world-space ray through a pixel of the scene's view (e.g. the mouse
   * position, which is measured in the same pixels), from the camera as last
   * rendered.
   */
  Ray screenRay(const glm::vec2& pixel) const;

  /**
   * The pixel of the scene's view a world point shows at, from the camera as
   * last rendered (Camera::worldToScreen()).
   * @param point the point, in world space
   * @return the pixel; none for a point level with or behind the eye
   */
  std::optional<glm::vec2> worldToScreen(const glm::vec3& point) const;

  /** The scene's uploaded meshes. Freed with this system. */
  MeshLibrary& meshes() { return m_meshes; }

  /**
   * Make this a 2D game's render system: its entities' positions are on the
   * game's plane, placed in the world by `space` -- sprites, particles and
   * decals (their modules), and the camera entity (looking straight at the
   * plane) and point lights. An entity's height above the plane is its
   * transform's z (a light's offset z adds to it); a flat game's lights shine
   * from in front of the plane (offset z: how far; at least a quarter of
   * their reach).
   */
  void setSpace2D(const Space2D& space) { m_space2D = space; }
  /** Back to a 3D game's: no Space2D. */
  void clearSpace2D() { m_space2D.reset(); }
  const std::optional<Space2D>& space2D() const { return m_space2D; }

  /**
   * How far the clouds have drifted on the scene's Wind (km in the world's
   * XY, within kCloudPeriod), as the next frame draws them. They drift while
   * the clock runs (see setAnimating()).
   */
  const glm::vec2& cloudDrift() const { return m_cloudDrift; }

  /** This frame's lightning, as the renderer is given it (for tests). */
  const FrameLightning& frameLightning() const { return m_lightning; }

  void setShadowSettings(const ShadowSettings& settings)
  {
    m_shadows = settings;
  }
  const ShadowSettings& shadowSettings() const { return m_shadows; }

  /**
   * The scene's sky (see SkySettings): flat (its sky colour, the classic
   * lighting; the default) or physical (an atmosphere that lights the scene).
   * A 3D scene's only: a 2D game's sky is always flat.
   */
  void setSkySettings(const SkySettings& settings) { m_sky = settings; }
  const SkySettings& skySettings() const { return m_sky; }

  /**
   * Wait for a physical sky's diffuse light being worked out in the
   * background (as the sun moves), so the next frame has it (not easing
   * toward it). For tests.
   */
  void finishSkyWork();

  /** The scene's haze (see HazeSettings); a 3D scene's only. */
  void setHazeSettings(const HazeSettings& settings) { m_haze = settings; }
  const HazeSettings& hazeSettings() const { return m_haze; }

  /**
   * The scene's height fog (see FogSettings; on, it takes haze's place) and
   * ambient occlusion (see AmbientOcclusionSettings) and contact shadows (see
   * ContactShadowSettings); all off by default, and a 3D scene's only.
   */
  void setFogSettings(const FogSettings& settings) { m_fog = settings; }
  const FogSettings& fogSettings() const { return m_fog; }
  void setAmbientOcclusionSettings(const AmbientOcclusionSettings& settings)
  {
    m_ambientOcclusion = settings;
  }
  const AmbientOcclusionSettings& ambientOcclusionSettings() const
  {
    return m_ambientOcclusion;
  }
  /**
   * Temporal anti-aliasing (a 3D scene's; off by default): the camera moves
   * a fraction of a pixel each frame and the frames are blended, smoothing
   * edges and the shimmer of fine detail (grass, fences) as it moves.
   */
  void setTemporalAntiAliasing(bool on) { m_temporalAntiAliasing = on; }
  bool temporalAntiAliasing() const { return m_temporalAntiAliasing; }
  /** The scene's, or its visual style's (or what's forced). */
  bool effectiveTemporalAntiAliasing() const;
  /** Over the scene's and its style's, to compare (a development key). */
  void forceTemporalAntiAliasing(std::optional<bool> on)
  {
    m_forcedTemporalAntiAliasing = on;
  }

  void setContactShadowSettings(const ContactShadowSettings& settings)
  {
    m_contactShadows = settings;
  }
  const ContactShadowSettings& contactShadowSettings() const
  {
    return m_contactShadows;
  }

  /**
   * How rain looks while it rains (see RainSettings; a 3D scene's only). How
   * hard it rains is the scene's Rain's.
   */
  void setRainSettings(const RainSettings& settings) { m_rain = settings; }
  const RainSettings& rainSettings() const { return m_rain; }

  /**
   * Bloom (see BloomSettings) is the scene camera's (sceneCamera(), its
   * CameraComponent's settings), even while not following it, so the
   * editor shows what the game camera sees. These are for a scene without a
   * camera entity.
   */
  void setBloomSettings(const BloomSettings& settings) { m_bloom = settings; }
  const BloomSettings& bloomSettings() const { return m_bloom; }

  /**
   * The scene's own colour grading and tone mapping (see ColorGrading): the
   * look's last step, while no visual style is active. None by default: the
   * picture as the engine always drew it.
   */
  void setColorGrading(const ColorGrading& grading) { m_grading = grading; }
  const ColorGrading& colorGrading() const { return m_grading; }

  // --- visual style ----------------------------------------------------------

  /**
   * Where visual styles come from by name ("asset:<id>" of a .style asset):
   * a StandardScene reads them from its asset store.
   */
  using StyleSource =
      std::function<std::optional<VisualStyle>(std::string_view name)>;
  void setStyleSource(StyleSource source) { m_styleSource = std::move(source); }

  /**
   * Make the scene look as a visual style says (see VisualStyle for what it
   * overrides and what it multiplies); "" for none: the scene's own settings.
   * Live: the next frame draws with it (materials switch to its variants).
   * The name is kept (and saved with the scene) even if the style can't be
   * loaded; the scene then looks as with none.
   *
   * @return whether the style is active (true for "")
   */
  bool setVisualStyle(std::string_view name);

  /**
   * Use `style` as the visual style `name` without loading it (e.g. one being
   * edited, not saved yet).
   */
  void setVisualStyle(std::string_view name, const VisualStyle& style);

  /** Load the current style again (its file changed). */
  void reloadVisualStyle() { setVisualStyle(std::string(m_styleName)); }

  /** The visual style's name ("" for none) and, if loaded, the style. */
  const std::string& visualStyleName() const { return m_styleName; }
  const VisualStyle* visualStyle() const
  {
    return m_style ? &*m_style : nullptr;
  }

  /**
   * What the scene looks like this frame: the scene's own settings with the
   * visual style (if any) applied. Bloom is the scene camera's, as the frame
   * uses it.
   */
  ColorGrading effectiveGrading() const;
  BloomSettings effectiveBloom() const;
  HazeSettings effectiveHaze() const;
  ShadowSettings effectiveShadows() const;
  SkySettings effectiveSky() const;
  FogSettings effectiveFog() const;
  AmbientOcclusionSettings effectiveAmbientOcclusion() const;
  ContactShadowSettings effectiveContactShadows() const;
  RainSettings effectiveRain() const;

  // --- debug drawing (debug features: see debugFeatures.h) -----------------

  /**
   * Lines to draw over the next frame (see DebugLines), for debugging: add
   * to it while updating; the frame draws them and empties it. Drawn only
   * while debug features are enabled (the editor, a Debug build, a
   * development export); otherwise emptied undrawn.
   */
  DebugLines& debugLines() { return m_debugLines; }

  /**
   * The scene's "Draw Colliders" debug setting (saved with it): every
   * collider drawn as lines in the game and the editor's viewport (see
   * colliderLines.h). Off by default.
   */
  void setDrawColliders(bool on) { m_drawColliders = on; }
  bool drawColliders() const { return m_drawColliders; }
  /**
   * Over the scene's setting while the game runs (game code, a development
   * key); none: the scene's (the default). SFS_DRAW_COLLIDERS=1 (or 0) in
   * the environment forces it too, below this.
   */
  void forceDrawColliders(std::optional<bool> on)
  {
    m_forcedDrawColliders = on;
  }
  /**
   * Whether this frame draws colliders: forced, else SFS_DRAW_COLLIDERS,
   * else the scene's setting; always false while debug features are off (a
   * release export), whatever those say.
   */
  bool effectiveDrawColliders() const;

  const RenderStats& stats() const { return m_stats; }

  /**
   * The picture an entity's camera feed (CameraFeedComponent) films (null
   * without one), made now if update() hasn't made it yet: show it with
   * ui::Image. It's filmed only while it's shown, at the feed's rate, one feed
   * a frame. Prefer reading CameraFeedComponent::picture, which update()
   * makes for every feed.
   */
  std::shared_ptr<const RenderTexture> cameraFeed(Entity entity);

  /** Shadow, haze and camera knobs for the debug UI. */
  std::vector<ModuleSetting> settings() override;

  /**
   * Visit each registered module with its type and the last frame's context,
   * for debug/editor UIs that read module settings().
   */
  void forEachModule(
      const std::function<void(std::type_index, Module&, const RenderContext&)>&
          fn);

  /**
   * Whether its clock runs: what animated materials and grass's wind move by
   * (FrameParams::time), and clouds, rain and lightning strikes with them.
   * Off, they hold still (the editor's Animate toggle, while editing).
   */
  void setAnimating(bool animating) { m_animating = animating; }

  /** The renderer it draws through (e.g. to update a texture being painted). */
  IRenderer& renderer() { return m_renderer; }
  bool animating() const { return m_animating; }

protected:
  void create() override;
  void update(double deltaTime) override;
  void render() override;

  ModuleInit moduleInit() override { return {registry, nullptr}; }

private:
  // The size in pixels the scene was last drawn at (at least 1 x 1).
  glm::vec2 drawnViewportSize() const;

  // Set each MeshRendererComponent's bounds from the library when its mesh
  // has changed since they were taken (a handle compare each).
  void refreshMeshBounds();

  // Give every CameraFeedComponent without a picture its picture.
  void makeFeedPictures();

  // The scene's T, or null with no scene (the system isn't in a registry).
  template <typename T>
  const T* sceneDataOf() const
  {
    return registry ? &registry->requireSceneData<const T>() : nullptr;
  }

  // The scene's Wind, or still air with no scene.
  const Wind& sceneWind() const;

  // The scene's Clouds and Rain, or a clear, dry sky with no scene.
  const Clouds& sceneClouds() const;
  const Rain& sceneRain() const;

  // Shape the strikes (LightningComponent) seen for the first time (their
  // channel's meshes, facing the camera), age them `seconds` unless held,
  // and finish those that have gone dark, and the oldest past the few that
  // flash at once (freeing their meshes). A 2D scene finishes them at once.
  void updateLightning(float seconds);

  // Free a strike's channel meshes.
  void releaseStrike(LightningComponent& strike);

  // Work out this frame's lightning (m_lightning) from the strikes: its
  // brightest's light, before the lights are gathered (its shadow's light
  // is one of them).
  void placeLightning();

  // The strikes' channels, glowing as they flicker.
  void emitLightning();

  // Fill m_context for a viewport; false if there is nothing to draw into.
  bool buildContext(const glm::ivec2& viewport);

  // Point m_camera through the scene camera's lens, as it is now (a 2D
  // game's straight at its plane), when the view follows it.
  void followSceneCamera();

  // Fit the sun's shadow (its one map, or its cascades) for this frame.
  void fitShadows(const ShadowSettings& shadows, float aspect);

  // Bring m_frameSky up to date: a physical sky's model (rebuilt when its
  // settings change), its sun's (or moon's) light, and its diffuse light
  // (worked out again, in the background, when the sun has moved or the
  // moon's glow changed far enough to show).
  void updateSky();

  // Rebuild m_pointLights from PointLightComponent entities and glowing
  // meshes (gatherEmissionLights), keeping the kMaxPointLights nearest the
  // camera target.
  void gatherPointLights();

  // Append the lights standing in for MeshRendererComponent entities' glow
  // (see emissionLights.h).
  void gatherEmissionLights();

  // Pick the frame's shadowed point lights (ShadowSettings::pointLights of
  // them) into m_shadowedLights, clearing castsShadow on the rest.
  void chooseShadowedLights();

  // The camera feed to film this frame (shown, due, the most overdue), if
  // any: its view, and its frustum in m_context for the modules.
  std::optional<FeedView> chooseFeed();

  void submit(const MeshDrawCommand& command);
  void submit(const GrassDrawCommand& command);
  void submit(const UiDrawCommand& command);

  IRenderer& m_renderer;
  MeshLibrary m_meshes;

  Camera m_camera;
  // Stepping the view for a screenshot sequence (SFS_CAMERA_STEP, see
  // stepCamera(); it gives how far grass's camera is past the view's): the
  // frames rendered so far.
  glm::vec3 stepCamera();
  int m_renderedFrames = 0;
  std::optional<Space2D> m_space2D;
  bool m_followSceneCamera = true;
  // This frame's light, from the scene's light scene data: the sun in the
  // world's space (or, under a physical sky, the moon in its place).
  SceneLighting m_worldLighting;
  ShadowSettings m_shadows;
  BloomSettings m_bloom;
  HazeSettings m_haze;
  glm::vec2 m_cloudDrift{0.0f}; // km (driftClouds())
  RainDrift m_rainDrift;
  FrameLightning m_lightning;
  float m_lightningLight = 0.0f; // the brightest strike's, this frame
  FogSettings m_fog;
  AmbientOcclusionSettings m_ambientOcclusion;
  ContactShadowSettings m_contactShadows;
  RainSettings m_rain;
  bool m_temporalAntiAliasing = false;
  std::optional<bool> m_forcedTemporalAntiAliasing;
  DebugLines m_debugLines;
  bool m_drawColliders = false;
  std::optional<bool> m_forcedDrawColliders;
  SkySettings m_sky;
  ColorGrading m_grading;
  StyleSource m_styleSource;
  std::string m_styleName;
  std::optional<VisualStyle> m_style;

  // Emission per surface sample, for one frame: per (samples, material) for
  // materials whose emission doesn't depend on where the object is (shared
  // by every object using the pair), so each is worked out once a frame.
  struct SampleKey
  {
    bool operator==(const SampleKey&) const = default;

    const SurfaceSample* samples;
    const MeshMaterial* material;
  };
  struct SampleKeyHash
  {
    std::size_t operator()(const SampleKey& key) const
    {
      return std::hash<const void*>()(key.samples) * 31u ^
             std::hash<const void*>()(key.material);
    }
  };
  std::unordered_map<SampleKey, std::vector<glm::vec3>, SampleKeyHash>
      m_sharedEmission;
  std::vector<GlowPoint> m_glow;

  RenderContext m_context;
  // The camera feed being filmed this frame.
  const RenderTexture* m_feedFilming = nullptr;
  glm::mat4 m_lightViewProjection{1.0f};
  SunCascades m_cascades;
  // A physical sky: its model (for the settings it was built from), the sun
  // its diffuse light was worked out for, and what the frame gets.
  std::shared_ptr<const PhysicalSky> m_physicalSky;
  SkySettings m_physicalSkySettings;
  glm::vec3 m_skySun{0.0f};
  float m_skyNight = 1.0f; // the night glow's scale it was worked out for
  SkyClouds m_skyClouds;   // the clouds it was worked out under
  glm::vec3 m_clearSkyLight{0.0f}; // its light from above, without them
  // Where the clouds were (the camera's place in their pattern, km) when the
  // sky's textures last drew them: they're drawn again once that has moved
  // far enough to show in reflections.
  glm::vec2 m_skyCloudOrigin{0.0f};
  FrameSky m_frameSky;
  // This frame's real sun (m_worldLighting's is the moon's once it takes
  // over), and the moon's share of the light (moonlight()).
  glm::vec3 m_toSun{0.0f, 0.0f, 1.0f};
  float m_moonShare = 0.0f;
  bool m_moonLit = false; // the moon is the frame's directional light
  // The sky's diffuse light for a sun and night glow, worked out on
  // m_skyWorker.
  struct SkyLight
  {
    std::shared_ptr<const PhysicalSky> model;
    glm::vec3 toSun{0.0f};
    float night = 1.0f;
    SkyClouds clouds;
    SkyIrradiance irradiance;
    glm::vec3 groundLight{0.0f};
    // The light on the ground from the sky above, and on the clouds' tops
    // from it, clear of clouds.
    glm::vec3 clearSkyLight{0.0f};
    double asked = 0.0; // when it was asked for (seconds, see m_skyCame)
  };
  std::future<SkyLight> m_skyJob;
  // What the frame shows of it: eased from what it showed to the latest
  // worked out (m_skyTo) over about as long as the sun took to get from the
  // last's to its (so it keeps up without a step as each comes), from when
  // it came (seconds of a steady clock).
  SkyLight m_skyFrom;
  SkyLight m_skyTo;
  double m_skyCame = 0.0;
  double m_skyEasing = 0.0;
  bool m_skyFinished = false; // finishSkyWork(): the next frame shows it all
  // What the sky's textures were last drawn for: drawn again as the sun
  // moves a little, or the light they hold changes a little.
  glm::vec3 m_skyDrawnSun{0.0f};
  float m_skyDrawnGround = 0.0f;
  float m_skyDrawnNight = 1.0f;
  float m_skyDrawnCover = 0.0f;
  std::vector<PointLight> m_pointLights;
  std::vector<PointLight> m_shadowedLights; // those casting shadows
  std::vector<std::size_t> m_shadowCandidates;
  std::vector<AnyRenderCommand> m_commands;
  // The frame's projected decals, from the modules (RenderContext::decals).
  std::vector<ProjectedDecal> m_decals;
  double m_time = 0.0; // seconds of update() (while animating)
  bool m_animating = true;
  RenderStats m_stats;
  std::unique_ptr<WorkerPool> m_skyWorker; // last: stopped before the rest goes
};

} // namespace sfs
