#pragma once

#include "engine/core/animation/animation.h"
#include "engine/core/animation/animationName.h"
#include "engine/core/animation/animatorController.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

/** An index that names nothing (no clip, parameter or motion). */
inline constexpr uint16_t kNoAnimationIndex = 0xFFFF;

/**
 * What an animator runs, compiled for one clip set: an AnimatorController's
 * states (its motions), transitions and parameters, referring to each other
 * and to the set's clips by index, names hashed. Its layers' motions and
 * transitions are in the same lists, each layer's together (the base layer
 * first). Without a controller, each of the set's clips is a motion of its
 * own in one layer, with no transitions. Plain data, shared by every
 * animator playing that controller on that set; made once, never changed
 * after.
 */
struct AnimatorGraph
{
  /** One clip of a blend space. */
  struct BlendClip
  {
    /** The parameter's value where it plays alone. */
    float at = 0.0f;
    /** Its clip, in the set. */
    uint16_t clip = kNoAnimationIndex;
  };

  /** A transition's test of one parameter. */
  struct Condition
  {
    /** The parameter, by index. */
    uint16_t parameter = 0;
    /** How it's tested. */
    ConditionTest test = ConditionTest::IsTrue;
    /** What Greater and Less compare with. */
    float value = 0.0f;
  };

  /** A layer: its motions and its transitions from any state, by range. */
  struct Layer
  {
    /** Its transitions from any state: the first in `transitions`, and how
     * many. */
    uint16_t anyCount = 0;
    uint16_t anyFirst = 0;
    /** The motion it starts in. */
    uint16_t entry = 0;
    /** The joints (by name) whose branches it moves; empty: all of them. */
    std::vector<std::string> joints;
    /** Its motions: the first in `motions`, and how many. */
    uint16_t motionCount = 0;
    uint16_t motionFirst = 0;
    /** Its name. */
    std::string name;
    /** How much its pose counts over the layers below. */
    float weight = 1.0f;
  };

  /** A state: a clip, or clips blended by a parameter. */
  struct Motion
  {
    /** Its first clip in `blendClips` and how many it has (0: `clip`). */
    uint16_t blendCount = 0;
    uint16_t blendFirst = 0;
    /** The parameter a blend space blends by. */
    uint16_t blendParameter = kNoAnimationIndex;
    /** Its clip, in the set (kNoAnimationIndex: none). */
    uint16_t clip = kNoAnimationIndex;
    /** Its name, hashed. */
    AnimationName id;
    /** Whether it loops (only with a controller: else its animator says). */
    bool loop = true;
    /** Its name. */
    std::string name;
    /** How fast it plays. */
    float speed = 1.0f;
    /** The parameter its speed is multiplied by. */
    uint16_t speedParameter = kNoAnimationIndex;
    /** Its own transitions' first in `transitions`, and how many. */
    uint16_t transitionCount = 0;
    uint16_t transitionFirst = 0;
  };

  /** A value game code sets. */
  struct Parameter
  {
    /** Its name, hashed. */
    AnimationName id;
    /** What it starts at. */
    float initial = 0.0f;
    /** Its name. */
    std::string name;
    /** What it holds. */
    AnimatorParameterType type = AnimatorParameterType::Float;
  };

  /** A way into a state. */
  struct Transition
  {
    /** Whether a from-any one may start its state again. */
    bool canInterrupt = false;
    /** Its conditions' first in `conditions`, and how many. */
    uint16_t conditionCount = 0;
    uint16_t conditionFirst = 0;
    /** The share of its state that must have played (below 0: none). */
    float exitTime = -1.0f;
    /** Its cross-fade, in seconds. */
    float fade = 0.0f;
    /** The motion it goes to. */
    uint16_t to = 0;
  };

  /**
   * @param name the motion's name
   * @param layer the layer it's in (0: the base)
   * @return the motion with this name in that layer, or kNoAnimationIndex
   */
  uint16_t findMotion(std::string_view name, std::size_t layer = 0) const;

  /**
   * @param id the motion's name, hashed
   * @param layer the layer it's in (0: the base)
   * @return the motion with this name in that layer, or kNoAnimationIndex
   */
  uint16_t findMotion(AnimationName id, std::size_t layer = 0) const;

  /** @return the parameter with this name, or kNoAnimationIndex */
  uint16_t findParameter(AnimationName id) const;

  /** Every blend space's clips, each motion's by `at`. */
  std::vector<BlendClip> blendClips;
  /** Every transition's conditions. */
  std::vector<Condition> conditions;
  /** Whether it was made from a controller (else from clips alone). */
  bool controlled = false;
  /** Its layers, the base first: there's always one. */
  std::vector<Layer> layers;
  /** Its motions, each layer's together. */
  std::vector<Motion> motions;
  /** Its parameters. */
  std::vector<Parameter> parameters;
  /** Each layer's: its from-any ones, then each motion's own, in order. */
  std::vector<Transition> transitions;
};

/** The clips a motion plays now, at most two, and how much each counts. */
struct MotionMix
{
  /** @return the clip that counts most (kNoAnimationIndex: none) */
  uint16_t leading() const;

  /** How many of `clips` count. */
  uint8_t count = 0;
  /** The clips, in the set. */
  std::array<uint16_t, 2> clips{kNoAnimationIndex, kNoAnimationIndex};
  /** Each clip's weight (they sum to 1). */
  std::array<float, 2> weights{0.0f, 0.0f};
};

/**
 * Compile what an animator runs. A controller that names a clip the set
 * hasn't gives a state that plays nothing (logged); one whose names collide,
 * or that's too big to index, is refused (logged) and the set's clips alone
 * are compiled instead.
 * @param set the clips it plays
 * @param controller its controller (null: the clips alone)
 * @return the graph
 */
AnimatorGraph compileAnimatorGraph(const AnimationSet& set,
                                   const AnimatorController* controller);

/**
 * A number standing for a controller's contents, to tell an edited
 * controller from the one a graph was compiled from.
 * @param controller the controller
 * @return its fingerprint
 */
uint64_t fingerprintOf(const AnimatorController& controller);

/**
 * Which of a motion's clips play now and how much each counts: its clip, or
 * the two blend points either side of its parameter's value (past either
 * end, the end one alone).
 * @param graph the graph
 * @param motion the motion
 * @param parameters the animator's parameter values
 * @return the mix
 */
MotionMix mixOf(const AnimatorGraph& graph,
                const AnimatorGraph::Motion& motion,
                std::span<const float> parameters);

/**
 * A motion's length in seconds: its clips' durations, weighted.
 * @param set the clips
 * @param mix the motion's mix now
 * @return the length (0: none)
 */
float lengthOf(const AnimationSet& set, const MotionMix& mix);

/**
 * How fast a motion plays: its speed times its speed parameter.
 * @param motion the motion
 * @param parameters the animator's parameter values
 * @return the speed
 */
float speedOf(const AnimatorGraph::Motion& motion,
              std::span<const float> parameters);

/**
 * Whether a transition's conditions all hold and its exit time has come.
 * @param graph the graph
 * @param transition the transition
 * @param playing the layer of the state it leaves
 * @param loop whether that state loops
 * @param parameters the animator's parameter values
 * @return whether it can be taken
 */
bool transitionHolds(const AnimatorGraph& graph,
                     const AnimatorGraph::Transition& transition,
                     const AnimationPlayback::Layer& playing,
                     bool loop,
                     std::span<const float> parameters);

/**
 * The transition to take now in a layer, if any: its from-any ones first,
 * then the current motion's own, each in order; a from-any one into the
 * motion playing is skipped unless it can interrupt.
 * @param graph the graph
 * @param layer the layer (an index in graph.layers)
 * @param playing the layer's newest fade
 * @param loop whether its motion loops
 * @param parameters the animator's parameter values
 * @return its index in graph.transitions, or kNoAnimationIndex
 */
uint16_t chooseTransition(const AnimatorGraph& graph,
                          std::size_t layer,
                          const AnimationPlayback::Layer& playing,
                          bool loop,
                          std::span<const float> parameters);

/**
 * Take a transition: start its motion, fading, and use up the triggers its
 * conditions test.
 * @param graph the graph
 * @param transition its index in graph.transitions
 * @param playback the animator's playback
 * @param parameters the animator's parameter values
 */
void takeTransition(const AnimatorGraph& graph,
                    uint16_t transition,
                    AnimationPlayback& playback,
                    std::span<float> parameters);

/**
 * Move a layer on by `seconds` of its animator's time (its animator's speed
 * already applied; its motion's own speed is applied here). Its clips run in
 * step: each moves through the same share of itself. A looping motion comes
 * round (counting `loops`); one that doesn't holds at its ends. `reached` is
 * called with each marker the motion's leading clip passes (see
 * forEachMarkerPassed); pass null for a layer fading out.
 * @param graph the graph
 * @param set the clips
 * @param layer the layer
 * @param seconds the animator's time passed
 * @param loop whether its motion loops
 * @param parameters the animator's parameter values
 * @param reached called with each marker passed (a const ClipMarker&), or
 *        null
 */
template <typename Reached>
void advanceLayer(const AnimatorGraph& graph,
                  const AnimationSet& set,
                  AnimationPlayback::Layer& layer,
                  float seconds,
                  bool loop,
                  std::span<const float> parameters,
                  Reached* reached);

/** advanceLayer() without markers. */
void advanceLayer(const AnimatorGraph& graph,
                  const AnimationSet& set,
                  AnimationPlayback::Layer& layer,
                  float seconds,
                  bool loop,
                  std::span<const float> parameters);

/**
 * A layer's time moved on by `share` of its motion: wrapped round (counting
 * loops) when it loops, else held at its ends.
 * @param layer the layer
 * @param share how much of its motion it moves by
 * @param loop whether it loops
 */
void moveLayerTime(AnimationPlayback::Layer& layer, float share, bool loop);

template <typename Reached>
void advanceLayer(const AnimatorGraph& graph,
                  const AnimationSet& set,
                  AnimationPlayback::Layer& layer,
                  float seconds,
                  bool loop,
                  std::span<const float> parameters,
                  Reached* reached)
{
  if (layer.motion >= graph.motions.size())
    return;

  const AnimatorGraph::Motion& motion = graph.motions[layer.motion];
  const MotionMix mix = mixOf(graph, motion, parameters);
  const float length = lengthOf(set, mix);
  const float share =
      length > 0.0f ? seconds * speedOf(motion, parameters) / length : 0.0f;

  if (share == 0.0f)
    return;

  if (reached)
    if (const uint16_t lead = mix.leading(); lead < set.clips.size())
    {
      const AnimationClip& clip = set.clips[lead];
      forEachMarkerPassed(clip,
                          layer.time * clip.duration,
                          share * clip.duration,
                          loop,
                          layer.fresh,
                          *reached);
    }

  moveLayerTime(layer, share, loop);
  layer.fresh = false;
}

} // namespace sfs
