#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/jobs/asyncResult.h"
#include "engine/core/rendering/grass.h"
#include "engine/core/rendering/mesh.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/frame.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/matrix_float3x3.hpp>
#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_int2.hpp>
#include <glm/glm/ext/vector_int4.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace sfs
{

class IRenderer;
struct GrassComponent;
struct TerrainMaterial;
class MeshLibrary;
class Registry;

/**
 * Paints a grass's new maps before anything grows on them (say, none on a
 * road): given the maps, and the grass's placement (its maps' space to
 * world). It may be called on any thread, so it reads only what never
 * changes.
 */
using GrassPainter = void (*)(GrassMaps& maps, const glm::mat4& model);

/**
 * Render module that grows grass (GrassComponent) on entities' meshes
 * (MeshRendererComponent), and flattens it where things move through it.
 *
 * Each entity's ground (GrassGround) is built from its mesh and how it's
 * turned and scaled, and uploaded once; the renderer grows the blades on it
 * (keeping them in tiles until what they grow from changes: see
 * GrassTileCache). Each update, its trample map springs back and is pressed
 * by the frame's benders: rigid bodies that bend grass (sized by their
 * colliders) and GrassBenderComponent entities.
 *
 * A big mesh (much wider than twice its grass's draw distance: the land out
 * to the horizon, say) grows grass only in a window around the camera, a
 * little wider than twice the draw distance: its ground and maps are over
 * that window alone, kept small. As the camera moves on, the window is built
 * again around it as a background job (the scene's `jobs()`) and swapped in
 * when it's ready, so there's no hitch; in a deterministic run that's the
 * frame after it was started. Its blades stay where they were (they're placed
 * from the mesh's own origin, not the window's). Its maps start from `paint`
 * in each new window, painted by the game's painter if it has one
 * (setPainter()); a game's changes to them (stamp() and the rest) last only as
 * long as the window does. Where two meshes meet (a smaller mesh set
 * into a hole in a bigger one), their windows' texels line up, so the two
 * grasses meet without a seam.
 *
 * On a terrain (the mesh's first material, as drawn: a visual style's variant
 * may be one) whose layers keep grass off (TerrainLayer::grass), it grows
 * only as much as they let it, x its maps: bare where dirt is painted. The
 * maps themselves aren't changed by that.
 *
 * Its maps (GrassMaps: where it grows, how long, and data for its material)
 * start as the component's `paint`, and a game changes them as it plays
 * through maps(), stamp() and the rest, in world space: only what changed goes
 * up to the GPU, and only the blades over where coverage or length changed
 * are grown again. Change grass only through these (and terrainPainted()):
 * anything else isn't seen. Those changes aren't saved in the scene (it holds
 * where grass starts): a game saves them itself (GrassMaps::toJson()) if it
 * wants them kept. Setting the component's `paint` starts them over from it.
 */
class GrassModule : public CommandModule<RenderContext, GrassDrawCommand>
{
public:
  /** @param renderer what the grass is drawn and uploaded through */
  explicit GrassModule(IRenderer& renderer);

  GrassModule(const GrassModule&) = delete;

  /** Lets go of every grass's GPU data. */
  ~GrassModule() override;

  GrassModule& operator=(const GrassModule&) = delete;

  /**
   * The benders pressing grass this update (for tests and tools).
   * @return them
   */
  inline std::span<const GrassBender> benders() const { return m_benders; }

  void computeCommands(const RenderContext& context) override;

  /**
   * Mow a strip (GrassCut, in world space: `a` to `b` world XY, `width` world
   * units across): its blades cut to the line of its edges.
   * @param entity the grass's entity
   * @param cut the strip
   */
  void cut(const Entity& entity, GrassCut cut);

  /**
   * A channel to `value` everywhere.
   * @param entity the grass's entity
   * @param channel the channel
   * @param value its value
   */
  void fill(const Entity& entity, GrassMaps::Channel channel, float value);

  /**
   * Waits for any window being built in the background, and uses it (for
   * tests and tools).
   */
  void finishWindows();

  /**
   * Lay grass flat over a world circle (GrassMaps::flatten()): no longer than
   * `to` of its length, standing up again over time.
   * @param entity the grass's entity
   * @param center the circle's middle, in world space
   * @param radius its radius, in world units
   * @param to how much of its length it's laid down to
   * @param softness how soft its edge is
   */
  void flatten(const Entity& entity,
               glm::vec3 center,
               float radius,
               float to,
               float softness = 0.5f);

  /**
   * How flattened an entity's grass is at a world XY point (for tests and
   * tools).
   * @param entity the grass's entity
   * @param point the point
   * @return 0 (standing) to 1 (flat)
   */
  float flattened(const Entity& entity, glm::vec2 point) const;

  /**
   * An entity's grass's ground (for tests and tools).
   * @param entity the grass's entity
   * @return it; null if it has none
   */
  const GrassGround* ground(const Entity& entity) const;

  void init(const ModuleInit& m) override;

  /**
   * How long an entity's blades are at a world point now, of their full
   * height (GrassComponent::height): as grown, and by its vigour.
   * @param entity the grass's entity
   * @param point the point
   * @return the share of their full height
   */
  float lengthAt(const Entity& entity, glm::vec3 point) const;

  /**
   * An entity's grass's maps as they are now, to read or change (changes show
   * from the next frame). Unpainted grass gets maps over all its ground here,
   * full.
   * @param entity the grass's entity
   * @return them; null if it has no grass, or its mesh isn't loaded yet, or
   *         nothing on it faces up enough to grow any
   */
  GrassMaps* maps(const Entity& entity);

  /**
   * Grows each grass entity's patch (its maps, and its window around the
   * camera, made as the camera moves) and lets go of those whose entity's
   * gone: what game code reads, kept current whether or not it's drawn.
   * @param context the frame's camera and meshes
   */
  void prepare(const RenderContext& context) override;

  /**
   * Lay cut grass over the way it was rolled (GrassRoll, in world space, as
   * cut()'s): its blades leaning that way (a striping roller's stripes).
   * @param entity the grass's entity
   * @param roll the strip
   */
  void roll(const Entity& entity, GrassRoll roll);

  /**
   * A channel at a world point (straight down onto the grass's mesh).
   * @param entity the grass's entity
   * @param channel the channel
   * @param point the point
   * @return its value there; the channel's default with no grass
   */
  float sample(const Entity& entity,
               GrassMaps::Channel channel,
               glm::vec3 point) const;

  /**
   * The clock grass grows by: days of growth (GrassMaps::setClock()), for all
   * its maps, from the next frame (a game runs it slower in a drought).
   * @param growthDays the growth clock
   */
  void setClock(double growthDays);

  /**
   * What paints an entity's grass's maps each time they're made: a big mesh's
   * windows as they're built (in the background job, so what it keeps bare is
   * never grown, nor drawn), a small one's as they start from `paint`. Set it
   * each frame, as setVigour(): only another painter costs anything (the maps
   * are made again by it).
   * @param entity the grass's entity
   * @param painter the painter; null for none
   */
  void setPainter(const Entity& entity, GrassPainter painter);

  /**
   * How an entity's grass grows by a field over the world (how wet the
   * ground is, say): its field (null: none; shared, so several grasses can
   * take one) and how (GrassVigourSettings). Set it as often as it changes
   * (its settings each frame, if they do: they cost nothing); the field goes
   * up to the GPU when it's another one.
   * @param entity the grass's entity
   * @param field the field
   * @param settings how it grows by it
   */
  void setVigour(const Entity& entity,
                 std::shared_ptr<const GrassVigourField> field,
                 const GrassVigourSettings& settings);

  /**
   * Brush a value into a channel over a world circle (see GrassMaps::stamp()),
   * `radius` world units: e.g. lower Coverage where wheels go, a little each
   * time, to wear a path.
   * @param entity the grass's entity
   * @param channel the channel
   * @param center the circle's middle, in world space
   * @param radius its radius, in world units
   * @param value the value brushed toward
   * @param blend how it's brushed
   * @param strength how much of the way it goes
   * @param softness how soft its edge is
   */
  void stamp(const Entity& entity,
             GrassMaps::Channel channel,
             glm::vec3 center,
             float radius,
             float value,
             GrassMaps::Blend blend = GrassMaps::Blend::Toward,
             float strength = 1.0f,
             float softness = 0.5f);

  /**
   * The terrain under an entity's grass was painted (its splat map changed):
   * how much grows where, again, from the next frame.
   * @param entity the grass's entity
   */
  void terrainPainted(const Entity& entity);

  void update(double deltaTime) override;

  /**
   * Whether an entity's grass grows in a window around the camera.
   * @param entity the grass's entity
   * @return whether it does
   */
  bool windowed(const Entity& entity) const;

  /**
   * How far a big mesh's grass window reaches either side of the camera, for
   * grass drawn to `drawDistance`: a little past it, and by the slack the
   * camera moves before it's built again. (Past the window, the grass's
   * ground carries on over its terrain's meadow layers, see
   * grassFarGround().)
   * @param drawDistance the grass's draw distance
   * @return the reach, in world units
   */
  static float windowReach(float drawDistance);

protected:
  /** @return true: its commands are built afresh each frame */
  inline bool rebuildsEveryFrame() const override { return true; }

private:
  // A big mesh's triangles, kept to build its windows from in the
  // background.
  struct Source
  {
    std::vector<glm::vec3> positions;
    std::vector<uint32_t> indices;
    std::vector<glm::vec2> uvs;
    // Its own XY's bounds.
    glm::vec2 min{0.0f};
    glm::vec2 max{0.0f};
  };

  // All of a grid's maps as sent up (GrassMapsImage's shape, data, now and
  // cut), worked out with a window in the background so a new window costs
  // the frame that puts it in place only the upload.
  struct MapImages
  {
    GrassGrid grid;
    std::vector<uint8_t> shape;
    std::vector<uint8_t> data;
    std::vector<uint8_t> now;
    std::vector<uint8_t> cut;
  };

  // A window of it, built.
  struct Window
  {
    // Its middle, in the mesh's own XY.
    glm::vec2 center{0.0f};
    float half = 0.0f;
    glm::mat4 model{1.0f};
    float trampleHeight = 0.0f;
    GrassGround ground;
    GrassTrample trample;
    GrassMaps maps;
    // With a terrain under it.
    std::vector<uint8_t> cover;
    // Its maps', all of them.
    MapImages images;
  };

  // One entity's grass.
  struct Patch
  {
    uint32_t mesh = 0;
    // The placement's turn and scale, the ground's.
    glm::mat3 turn{1.0f};
    glm::mat4 model{1.0f};
    // The model's inverse: world to the mesh's own space.
    glm::mat4 toOwn{1.0f};
    GrassGround ground;
    GrassHandle gpu;

    // The component's, as last read into `maps`.
    nlohmann::json paint;
    // Paints its maps as they're made (setPainter()).
    GrassPainter painter = nullptr;
    // Another painter: its maps start over.
    bool paintStale = false;
    GrassMaps maps;
    // The maps' grid the GPU has.
    GrassGrid uploadedGrid;
    // All of them, next upload.
    bool sendMaps = true;

    GrassTrample trample;
    // The size of the trample map the GPU has.
    glm::ivec2 uploadedTrample{0, 0};
    // What `trample` was made for, with `model`.
    float trampleHeight = 0.0f;
    // A terrain under it keeping grass off some layers: how much grows on
    // each of the maps' texels (255 all), worked out for `coverGrid`.
    std::shared_ptr<const TerrainMaterial> terrain;
    std::vector<uint8_t> cover;
    GrassGrid coverGrid;
    // The maps were made (full) for it.
    bool coverMadeMaps = false;
    // Its terrain was painted: worked out again.
    bool coverStale = false;
    // Where it changed since the maps were last sent up (texels), and the
    // blades to grow again for it.
    glm::ivec2 coverFrom{0, 0};
    glm::ivec2 coverTo{0, 0};
    std::vector<glm::ivec4> coverRegrow;
    float recovery = 3.0f;
    // Drawn this frame.
    bool seen = false;

    // How it grows by a field over the world (setVigour()), and the field the
    // GPU has (for its handle `vigourGpu`).
    std::shared_ptr<const GrassVigourField> vigourField;
    GrassVigourSettings vigour;
    const GrassVigourField* vigourSent = nullptr;
    uint32_t vigourGpu = 0;
    // SFS_GRASS_GROWTH's count of frames and tiles sent.
    int framesLogged = 0;
    std::size_t tilesSent = 0;

    // A big mesh's grass: in a window around the camera (its middle and
    // reach, the mesh's own XY), built again as the camera moves on.
    bool windowed = false;
    // Its paint, terrain or placement changed.
    bool windowStale = false;
    glm::vec2 windowCenter{0.0f};
    // 0: none built yet.
    float windowHalf = 0.0f;
    std::shared_ptr<const Source> source;
    // `paint`, over all of it.
    std::shared_ptr<const GrassMaps> painted;
    // The next window, being built.
    AsyncResult<Window> nextWindow;
    // The window's maps' images, till they're sent up.
    MapImages ready;
  };

  // A window of a big mesh's ground (any thread).
  static Window buildWindow(const Source& source,
                            const glm::mat4& model,
                            glm::vec2 center,
                            float half,
                            float trampleHeight,
                            const GrassMaps* painted,
                            GrassPainter painter,
                            const TerrainMaterial* terrain,
                            std::optional<double> clock);
  // A coverage texel as much as the terrain under it lets grow (cover: 255
  // all).
  static uint8_t coveredBy(uint8_t coverage, uint8_t cover);
  // The cover a patch's maps are drawn with (empty: none).
  static const std::vector<uint8_t>& coverFor(const Patch& patch);
  static std::vector<uint8_t> coverOf(const GrassGround& ground,
                                      const GrassGrid& grid,
                                      const TerrainMaterial& terrain);
  // Again, after its terrain was painted: only where it changed is sent up,
  // and its blades grown again.
  static void coverRepainted(Patch& patch);
  const Patch* find(const Entity& entity) const;
  void gatherBenders(float seconds);
  // All of the maps' images (MapImages), their band kept (keepBand()).
  static MapImages imagesOf(GrassMaps& maps, const std::vector<uint8_t>& cover);
  // How it's now, of a rectangle of its maps (GrassMaps::nowPixels()), as
  // much as the terrain under it lets grow.
  static void nowOf(const GrassMaps& maps,
                    const std::vector<uint8_t>& cover,
                    glm::ivec2 from,
                    glm::ivec2 to,
                    std::vector<uint8_t>& now,
                    std::vector<uint8_t>& cut);
  // A world point in a patch's mesh's own space.
  static glm::vec3 ownPoint(const Patch& patch, glm::vec3 point);
  // A world strip (cut(), roll()) in a patch's mesh's own XY.
  static void
  ownStrip(const Patch& patch, glm::vec2& a, glm::vec2& b, float& width);
  // The entity's patch with its maps there to change (maps()); null as
  // maps() says.
  Patch* paintable(const Entity& entity);
  // The entity's patch, made or brought up to date (null if it can't have
  // one); and its maps sent up if they changed.
  Patch* refresh(const Entity& entity);
  // How far a world unit across the ground is in its mesh's own XY.
  static float sidewaysScale(const glm::mat4& model);
  // The tallest a grass's blades grow (its trampling reaches that high).
  static float tallest(const GrassComponent& grass);
  // The terrain under a patch (null if none keeps grass off).
  std::shared_ptr<const TerrainMaterial> terrainUnder(const Entity& entity);
  // Widens a rectangle (from, to; empty when to <= from) to take in another.
  static void
  unite(glm::ivec2& from, glm::ivec2& to, glm::ivec2 addFrom, glm::ivec2 addTo);
  void uploadMaps(Patch& patch);
  // What changed of its trample map sent up (all of it, for a new one).
  void uploadTrample(Patch& patch);
  void uploadVigour(Patch& patch);
  void useWindow(Patch& patch, Window window);
  // A windowed patch's window: built around the camera if it's moved on (in
  // the background, but for the first), and put in place once it's ready.
  void windowAround(Patch& patch, const GrassComponent& grass);
  // How far the camera moves from the window's middle before it's built
  // again around it (world units).
  static float windowSlack(float drawDistance);
  // How much of the maps' grid grows by the terrain under it, afresh.
  static void workOutCover(Patch& patch);

  std::vector<GrassBender> m_benders;
  // The last frame's camera, for windows.
  std::optional<glm::vec3> m_camera;
  // setClock()'s.
  std::optional<double> m_clock;
  // Plain green, for grass without a material of its own.
  MaterialHandle m_defaultMaterial;
  // A debug feature: how grass grows, logged now and then (SFS_GRASS_GROWTH).
  // Read as it's set up (init()).
  bool m_growthLog = false;
  // Each bender shape's last position, for its velocity.
  std::unordered_map<uint64_t, glm::vec3> m_lastPositions;
  // The last frame's.
  MeshLibrary* m_meshes = nullptr;
  // A measuring switch (a debug feature): nothing tramples grass
  // (SFS_GRASS_NO_TRAMPLE). Read as it's set up (init()).
  bool m_noTrample = false;
  std::unordered_map<uint64_t, Patch> m_patches;
  // This frame's bender positions, swapped into m_lastPositions after; its
  // room kept.
  std::unordered_map<uint64_t, glm::vec3> m_positions;
  Registry* m_registry = nullptr;
  IRenderer& m_renderer;
  // uploadMaps()' and uploadTrample()'s images, their room kept from frame to
  // frame.
  std::vector<uint8_t> m_scratchCut;
  std::vector<uint8_t> m_scratchData;
  std::vector<uint8_t> m_scratchNow;
  std::vector<uint8_t> m_scratchPixels;
  std::vector<uint8_t> m_scratchShape;
  std::vector<std::vector<uint8_t>> m_scratchTileCut;
  std::vector<std::vector<uint8_t>> m_scratchTileNow;
  std::vector<GrassMapsTileImage> m_scratchTiles;
};

} // namespace sfs
