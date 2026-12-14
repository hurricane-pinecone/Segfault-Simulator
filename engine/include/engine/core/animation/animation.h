#pragma once

// Skeletal animation's data and math, the same on every backend and testable
// without a GPU: clips (keyframed channels moving a model's nodes, as glTF
// stores them), sampling them, blending poses (a cross-fade), and the joint
// palettes a skinned mesh deforms by.

#include "engine/core/animation/animationName.h"
#include "engine/core/rendering/aabb.h"
#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/ext/quaternion_float.hpp>
#include <glm/glm/ext/vector_float3.hpp>
#include <glm/glm/ext/vector_float4.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

/** What a channel moves: a node's translation, rotation or scale. */
enum class AnimationPath : uint8_t
{
  Translation,
  Rotation,
  Scale,
};

/** How a channel's values run between its keys (glTF's samplers). */
enum class AnimationInterpolation : uint8_t
{
  Linear,      // straight (rotations along the shortest arc: slerp)
  Step,        // each key's value until the next
  CubicSpline, // a Hermite curve through the keys, with their tangents
};

/**
 * One keyframed property of one node: its keys' times (seconds, ascending)
 * and values. A translation's or scale's value is xyz (w unused), a
 * rotation's a quaternion as x, y, z, w. A CubicSpline channel has three
 * values a key, as glTF has them: the in-tangent, the value, the out-tangent.
 */
struct AnimationChannel
{
  std::string node; // the node (entity) it moves, by name
  AnimationPath path = AnimationPath::Translation;
  AnimationInterpolation interpolation = AnimationInterpolation::Linear;
  std::vector<float> times;
  std::vector<glm::vec4> values;
};

/**
 * A named point in a clip (Unity's animation event, Unreal's notify): a foot
 * landing, a swing connecting. An animator playing the clip sends an
 * AnimationMarkerEvent as it passes one. A model's markers are written in its
 * import settings (its `.meta`), per clip.
 */
struct ClipMarker
{
  /** Seconds into the clip. */
  float time = 0.0f;
  /** Its name, hashed (what the event carries). */
  AnimationName id;
  /** Its name, as written. */
  std::string name;
};

/**
 * A named animation (a glTF animation, a Blender action): channels moving
 * some of a model's nodes over `duration` seconds.
 */
struct AnimationClip
{
  std::string name;
  float duration = 0.0f;
  std::vector<AnimationChannel> channels;
  /** Its markers, by time (from its model's import settings). */
  std::vector<ClipMarker> markers;
};

/**
 * Calls `reached` for each of a clip's markers passed by moving its time on
 * by `seconds` (backwards when negative) from `from`, in the order they're
 * passed: one at the time it starts from only when `fromStart` (a clip that
 * starts there: played, or a transition into it). A looping clip passes its
 * end into its start (and its markers again, each pass); one that doesn't
 * loop stops at its ends. A seek isn't a move: don't call it for one.
 * @param clip the clip
 * @param from its time before the move, seconds
 * @param seconds how far it moves
 * @param loop whether it loops
 * @param fromStart whether a marker at `from` counts
 * @param reached called with each marker passed (a const ClipMarker&)
 */
template <typename Reached>
void forEachMarkerPassed(const AnimationClip& clip,
                         float from,
                         float seconds,
                         bool loop,
                         bool fromStart,
                         Reached&& reached)
{
  const float duration = clip.duration;

  if (clip.markers.empty() || duration <= 0.0f || seconds == 0.0f)
    return;

  // At most a few passes of the clip in one move: a long hitch doesn't fire
  // a marker dozens of times.
  constexpr int MOST_PASSES = 4;
  float at = from;
  float left = seconds > 0.0f ? seconds : -seconds;
  bool inclusive = fromStart;

  for (int pass = 0; pass < MOST_PASSES && left > 0.0f; ++pass)
  {
    if (seconds > 0.0f)
    {
      const float end = std::min(at + left, duration);

      for (const ClipMarker& marker : clip.markers)
        if ((inclusive ? marker.time >= at : marker.time > at) &&
            marker.time <= end)
          reached(marker);

      left -= end - at;
      at = 0.0f;
    }
    else
    {
      const float end = std::max(at - left, 0.0f);

      for (auto it = clip.markers.rbegin(); it != clip.markers.rend(); ++it)
        if ((inclusive ? it->time <= at : it->time < at) && it->time >= end)
          reached(*it);

      left -= at - end;
      at = duration;
    }

    if (!loop)
      return;

    inclusive = true;
  }
}

/** A model's clips. */
struct AnimationSet
{
  /** Every node any of the clips moves, each once, in the order first met. */
  std::vector<std::string> animatedNodes() const;

  /** The clip with this name, or null. */
  const AnimationClip* find(std::string_view name) const;

  std::vector<AnimationClip> clips;
};

/**
 * A channel's value at `time` (clamped to its keys): interpolated as it
 * says, a rotation normalised.
 */
glm::vec4 sampleChannel(const AnimationChannel& channel, float time);

/** A node's local placement, taken apart. */
struct JointPose
{
  /** translate * rotate * scale, as TransformComponent::matrix(). */
  glm::mat4 matrix() const;

  glm::vec3 translation{0.0f};
  glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
  glm::vec3 scale{1.0f};
};

/**
 * Set the poses a clip moves to where it has them at `time`: channel i moves
 * poses[targets[i]] (a target of -1, or past the poses, is skipped).
 */
void applyClip(const AnimationClip& clip,
               float time,
               std::span<const int> targets,
               std::span<JointPose> poses);

/**
 * Poses mixed by weight: translations and scales averaged, rotations too
 * (each turned to the same hemisphere as the first, then normalised: a
 * weighted nlerp, which two poses' slerp barely differs from). The weights
 * needn't sum to 1; none at all gives the first pose.
 */
JointPose blendPoses(std::span<const JointPose> poses,
                     std::span<const float> weights);

/**
 * What an animator plays: its motions (an animator's states: a clip, or a
 * blend of clips), each with its own time, and how much each counts. The
 * newest is the one playing; the others fade out as it fades in over the
 * cross-fade's duration, so two (or a few, when one play() follows another
 * quickly) blend at once. Plain data: it allocates only as its first few
 * layers are added.
 */
class AnimationPlayback
{
public:
  struct Layer
  {
    /** Whether it has yet to move since it started at its time. */
    bool fresh = true;
    /** How many times a looping motion has come round to its start. */
    int32_t loops = 0;
    /** The motion it plays (its animator's state), by index. */
    uint16_t motion = 0;
    /** How much of the motion has played: 0 at its start, 1 at its end. */
    float time = 0.0f;
    /** How much it counts (the layers' weights sum to 1). */
    float weight = 1.0f;
  };

  /** Forget every layer. */
  void clear();

  /** The newest layer (the motion playing), or null. */
  const Layer* current() const
  {
    return m_layers.empty() ? nullptr : &m_layers.back();
  }
  Layer* current() { return m_layers.empty() ? nullptr : &m_layers.back(); }

  /**
   * Move the fade on by `seconds`: the newest layer's weight up, the rest's
   * down (layers' times are moved by their owner: see advanceLayer()).
   */
  void fade(float seconds);

  /** Whether a cross-fade is under way (more than one layer counts). */
  bool fading() const { return m_layers.size() > 1; }

  const std::vector<Layer>& layers() const { return m_layers; }
  std::vector<Layer>& layers() { return m_layers; }

  /**
   * Start a motion from `time` (its share played, 0 to 1), fading it in over
   * `fadeSeconds` seconds (0: at once, dropping the rest). Playing the motion
   * already newest changes nothing, unless `again`: then it starts over
   * from `time` in a layer of its own, fading in over the one playing.
   */
  void play(uint16_t motion,
            float fadeSeconds = 0.0f,
            float time = 0.0f,
            bool again = false);

  /** The most layers kept: the oldest goes when another would be one more. */
  static constexpr std::size_t kMostLayers = 4;

private:
  std::vector<Layer> m_layers; // oldest first
  float m_fadeRate = 0.0f;     // how fast the newest fades in (1 / seconds)
};

/**
 * A skinned mesh's palette: for each of its joints, inverse(mesh) * joint *
 * inverseBind, `jointModels` and `meshModel` being placed in the same space
 * (any: relative to the model's root, say). A vertex the joint moves on its
 * own lands at palette * its position, in the mesh's own space.
 */
void skinPalette(const MeshSkin& skin,
                 std::span<const glm::mat4> jointModels,
                 const glm::mat4& meshModel,
                 std::vector<glm::mat4>& out);

/**
 * Bounds around a mesh posed by a palette, in its own space, from each
 * joint's (MeshSkin::jointBounds): never smaller than what it draws (a vertex
 * is a weighted mix of where its joints would put it, each of those within
 * its joint's box moved by its palette matrix).
 */
Aabb skinnedBounds(const MeshSkin& skin, std::span<const glm::mat4> palette);

/**
 * Where a palette moves positions (as the GPU does): each a weighted sum of
 * its joints' matrices times it. A vertex without weights stays put.
 */
void skinPositions(std::span<const glm::vec3> positions,
                   std::span<const SkinWeights> weights,
                   std::span<const glm::mat4> palette,
                   std::vector<glm::vec3>& out);

/**
 * Fill a skin's jointBounds from its mesh: each joint's box around the
 * vertices it moves at all (in the mesh's own space).
 */
void computeJointBounds(MeshSkin& skin,
                        std::span<const MeshVertex> vertices,
                        std::span<const SkinWeights> weights);

} // namespace sfs
