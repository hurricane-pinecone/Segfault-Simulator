#pragma once

#include "engine/core/ecs/entity.h"
#include "engine/core/particles/decal.h"
#include "engine/core/rendering/decalAtlas.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/rendering/stains.h"
#include "engine/runtime/rendering/commands.h"
#include "engine/runtime/rendering/modules/renderModule.h"
#include "engine/runtime/rendering/renderContext.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/vector_float2.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sfs
{

class AssetStore;
class IRenderer;
class Registry;
struct TextureData;

/**
 * Marks left on a game's surfaces (blood, scorches, paint): what particles
 * that stain stamp (ParticleModule::enableStains), or anything that calls
 * addDecal(). Each lies flat on the game's plane where it landed (a 3D
 * world's ground, or placed by a 2D game's Space2D, see
 * RenderSystem::setSpace2D), a tinted image (soft round, or crisp for
 * streaks, or the effect's own) drawn see-through on the layer it's given,
 * lit as its surface says: a normal map and a roughness (wet blood glints,
 * dust doesn't). A mark can fade away, run (a drip growing down), and be cut
 * to the surface it landed on.
 *
 * Marks are bounded twice, since each is drawn every frame: at most
 * setMaxDecals() in all, and at most a few lasting ones on any spot
 * (setCoverage()), so a spot hit again and again keeps its newest marks
 * rather than piling them up to be drawn over each other.
 *
 * In a 3D scene a mark can instead be projected (DecalSpawn::depth): laid
 * over whatever surfaces its box covers (a wall, a car, a body), and moved
 * with the entity it's on (DecalSpawn::follow). DecalProjectorComponents are
 * projected the same way, from their entities, each frame. Projected marks'
 * images share the decal atlas (setAtlasSize()); the renderer lays them on
 * the surfaces as it lights them (see ProjectedDecal). Where it can't (no
 * decal atlas), a projected mark lies flat on the plane instead.
 *
 * Marks spawned to merge (DecalSpawn::merge) aren't drawn one by one: they're
 * stamped on the GPU into the stain layer (see stains.h), one surface on the
 * ground where overlapping marks become one shape with one wet edge, drawn
 * only where it's stained (a quad for each run of stained cells, an eighth of
 * a tile across) however many marks lie there. A spreading one is stamped
 * again a few times a second as it grows. Its tiles lie on the plane at
 * elevation 0. Where the renderer has no stain layers, or a flat 2D game's
 * plane is the screen, they're drawn as other marks are.
 *
 * Memory: the marks are one ring of plain records, oldest overwritten first,
 * and the spots one open-addressed table, each allocated as it first fills
 * and then reused; looks (image, normal map, roughness) are interned, a
 * few, a material each. Adding or losing a mark is
 * O(1); per frame, one pass over the marks to age them and one to lay out
 * their instances. Projected marks are a second ring (setMaxProjected()),
 * aged and handed to the frame (RenderContext::decals) in one pass; atlas
 * images are interned by name, placed once. Marks to merge wait in a list until
 * stamped (spreading ones until grown), and the layer's tiles are a dense list
 * of at most its most tiles, found by a scan; the stamps a frame sends are a
 * reused buffer.
 */
class DecalModule : public CommandModule<RenderContext, MeshDrawCommand>,
                    public IDecalSink
{
public:
  /**
   * @param assets the images marks are drawn with
   * @param renderer what stamps the stain layer; null: marks to merge are
   *        drawn as other marks are
   */
  explicit DecalModule(AssetStore& assets, IRenderer* renderer = nullptr);
  DecalModule(const DecalModule&) = delete;
  ~DecalModule() override;
  DecalModule& operator=(const DecalModule&) = delete;
  void addDecal(const DecalSpawn& spawn) override;
  void computeCommands(const RenderContext& context) override;
  /** @return how many marks are kept, projected ones included */
  std::size_t count() const { return m_live + m_projectedLive; }
  void init(const ModuleInit& init) override;
  /** @return how many projected marks are kept */
  std::size_t projectedCount() const { return m_projectedLive; }
  /**
   * How big the decal atlas is, the texture projected marks' images share
   * (2048 texels square by default): more room for more, bigger images, at
   * its size squared times 8 bytes of GPU memory. Each image is fitted to a
   * quarter of it. Changed once made, it's made again and its images laid in
   * again as they're next used.
   * @param size its width and height, in texels (64 to 8192)
   */
  void setAtlasSize(uint32_t size);
  /**
   * How many lasting marks a spot keeps, its oldest going as more land on
   * it; marks that fade aren't counted.
   * @param cellSize the spots' size, in the plane's units; 0 (the default):
   *        each mark's spot is twice its own size, so marks of any size, in
   *        any game's units, are kept to about `perCell` deep
   * @param perCell the most marks a spot keeps (4 by default); 0: no limit.
   *        Marks already laid stay, uncounted.
   */
  void setCoverage(float cellSize, int perCell);
  /** The RenderLayerComponent layer marks lie on (in front of layer 0's). */
  void setLayer(int layer) { m_layer = layer; }
  /**
   * The most marks kept, the oldest going first (20000 by default). Marks
   * already laid are cleared.
   * @param count the most marks
   */
  void setMaxDecals(std::size_t count);
  /**
   * The most projected marks kept, the oldest going first (2048 by
   * default). Marks already laid are cleared.
   * @param count the most marks
   */
  void setMaxProjected(std::size_t count);
  /**
   * How the stain layer that marks merge into looks, and how much of the
   * ground it keeps (the defaults until set). Changed once it holds stains,
   * it's cleared.
   * @param settings its look and most tiles
   */
  void setStainLayer(const StainLayerSettings& settings);
  /** @return how many of the stain layer's tiles hold stains */
  std::size_t stainTiles() const;
  void update(double deltaTime) override;

protected:
  bool rebuildsEveryFrame() const override { return true; }

private:
  static constexpr uint32_t NONE = 0xffffffffu;

  struct Decal
  {
    glm::vec2 position{0.0f};
    glm::vec2 size{1.0f};
    glm::vec2 anchor{0.5f}; // its image's point at `position` (y down)
    glm::vec2 growTo{0.0f}; // > 0: that size eases toward it
    glm::vec2 clipMin{0.0f};
    glm::vec2 clipMax{0.0f};
    glm::vec4 color{1.0f};
    float height = 0.0f;
    float growRate = 0.0f;
    float rotation = 0.0f;
    float lifetime = -1.0f; // < 0: lasting
    float age = 0.0f;
    uint64_t spot = 0;    // its spot's key; 0: on none (it fades)
    uint32_t next = NONE; // the next newer mark on its spot
    uint16_t look = 0;    // into m_looks
    bool clipped = false;
    bool live = false;
  };

  // A projected mark.
  struct Projected
  {
    glm::mat4 box{1.0f}; // places its box in the world, or on `follow`
    glm::vec4 color{1.0f};
    float lifetime = -1.0f; // < 0: lasting
    float age = 0.0f;
    EntityView follow;      // what it's on; none: the world
    uint16_t look = 0;      // into m_looks
    bool following = false; // on `follow` (which going takes it)
    bool live = false;
  };

  // An image in the decal atlas.
  struct AtlasImage
  {
    std::string image;
    std::string normalImage;
    glm::vec4 rect{0.0f}; // in the atlas, 0 to 1
    bool normalMap = false;
    bool placed = false;   // in the atlas as it is now
    bool unplaced = false; // tried, and there's no room (or no image)
  };

  // A mark to merge, waiting to be stamped (or, spreading, stamped again as
  // it grows).
  struct Merging
  {
    glm::vec2 position{0.0f};
    glm::vec2 size{1.0f};
    glm::vec2 growTo{0.0f}; // > 0: spreading toward it
    glm::vec4 color{1.0f};
    float growRate = 0.0f;
    float rotation = 0.0f;
    float sinceStamped = 0.0f;
    uint16_t look = 0;
    bool stamped = false; // at least once
  };

  // A tile of the stain layer, by its slot (the layer's tile index).
  struct StainTile
  {
    int32_t x = 0; // its place on the plane, in tiles
    int32_t y = 0;
    uint64_t stamped = 0; // the frame it was last stamped
    uint64_t cells =
        0; // stained cells, 8 x 8 (bit row * 8 + column; row 0 its top)
    bool live = false;
  };

  // A spot's lasting marks, oldest first, linked through Decal::next.
  struct Spot
  {
    uint64_t key = 0; // 0: an empty slot of the table
    uint32_t oldest = NONE;
    uint32_t newest = NONE;
    uint32_t count = 0;
  };

  // How marks look, and the material drawing them once it's made.
  struct Look
  {
    std::string image;
    std::string normalImage;
    float roughness = 1.0f;
    MaterialHandle material;
    std::shared_ptr<const TextureData> shape; // its image, for stamping
    int32_t atlasImage = -1; // its projected marks' (into m_atlasImages)
  };

  // Lays a projected mark down: false if it can't be (no decal atlas).
  bool addProjected(const DecalSpawn& spawn);
  // The atlas image holding (image, normal), interned; -1 if there's none.
  int32_t atlasImage(const std::string& image, const std::string& normal);
  // Whether the decal atlas is made (made now if it isn't, and can be).
  bool ensureAtlas();
  // Hands the frame the projected marks and projectors (RenderContext::decals).
  void project(const RenderContext& context);
  // Puts an atlas image in the atlas: false if there's no room or image.
  bool placeImage(AtlasImage& image);

  // A mark to merge drawn as other marks are (no stain layer to merge into).
  void addUnmerged(const Merging& mark);
  // The slot of the spot table holding `key`, or the empty one it would go.
  std::size_t findSpot(uint64_t key) const;
  // Drops the mark in `slot`, and takes it off its spot.
  void kill(uint32_t slot);
  // The look a spawn asks for, interned.
  uint16_t lookOf(const DecalSpawn& spawn);
  // Stamps the marks due into the stain layer and lays out its tiles' quads;
  // false if there's no stain layer to (its marks then drawn one by one).
  bool mergeStains(const RenderContext& context);
  // Takes the spot table's entry in `slot` out, keeping the rest findable.
  void removeSpot(std::size_t slot);
  // The key of the spot a lasting mark lies on.
  uint64_t spotOf(const Decal& decal) const;
  // The slot of the stain tile at (x, y), made (or the stalest reused) if
  // it's not kept.
  uint32_t stainTile(int32_t x, int32_t y);
  // Stamps one mark into every tile it reaches.
  void stamp(const Merging& mark);

  AssetStore& m_assets;
  DecalAtlasLayout m_atlas;
  std::vector<AtlasImage> m_atlasImages;
  bool m_atlasMade = false;
  uint32_t m_atlasSize = 2048;
  bool m_atlasUnsupported = false;      // the renderer has no decal atlas
  std::vector<uint32_t> m_cleared;      // stain tiles to empty, a frame's
  std::vector<std::size_t> m_commandOf; // by look, scratch for a frame
  float m_cellSize = 0.0f;
  std::vector<Decal> m_decals; // a ring once full; m_next its oldest
  int m_layer = 1;
  std::size_t m_live = 0;
  std::vector<Look> m_looks;
  std::size_t m_max = 20000;
  std::size_t m_maxProjected = 2048;
  std::vector<Merging> m_merging;
  uint32_t m_next = 0;
  int m_perCell = 4;
  std::vector<Projected> m_projected; // a ring once full
  std::size_t m_projectedLive = 0;
  uint32_t m_projectedNext = 0; // its oldest, once full
  MeshHandle m_quad;
  Registry* m_registry = nullptr;
  IRenderer* m_renderer = nullptr;
  // By look, a frame's.
  std::vector<std::shared_ptr<const TextureData>> m_shapes;
  uint64_t m_stainFrame = 0;
  uint32_t m_stainLayer = 0; // the renderer's; 0 not made yet
  MaterialHandle m_stainMaterial;
  StainLayerSettings m_stainSettings;
  std::vector<StainTile> m_stainTiles; // by slot
  bool m_stainsUnsupported = false;    // the renderer has no stain layers
  std::vector<StainStamp> m_stamps;    // a frame's
  std::vector<Spot> m_spots;           // open-addressed, a power of two long
  std::size_t m_spotsUsed = 0;
};

} // namespace sfs
