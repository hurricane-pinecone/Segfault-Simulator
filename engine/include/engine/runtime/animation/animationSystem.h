#pragma once

#include "engine/core/animation/animation.h"
#include "engine/core/animation/animationName.h"
#include "engine/core/animation/animatorGraph.h"
#include "engine/core/components/animatorComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"

#include <glm/glm/ext/matrix_float4x4.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

class AssetStore;
class MeshLibrary;

/**
 * Plays every AnimatorComponent's clips (see animatorComponent.h), each
 * update: moves its time on (by the update's seconds, so a game that stops
 * updating, or pauses its time, pauses its animations), samples its clips,
 * cross-fading between them, and poses what's below it:
 *
 * - its joints and other animated entities, by name: their
 *   TransformComponents are set while the game plays (so what's parented to
 *   a joint, a held tool, moves with it). While editing (setLive(false))
 *   they're left as they are, the pose only shown;
 * - its skinned meshes: each one's joint palette (inverse(mesh) * joint *
 *   inverse bind, all relative to the animator) and posed bounds go to the
 *   scene's MeshLibrary (MeshLibrary::setSkinPose), which has the renderer
 *   deform that entity's copy of the mesh on the GPU, and which culling,
 *   picking and deformers read the pose from.
 *
 * An animator whose entity has a simulating RagdollComponent leaves its
 * joints to physics while the game plays: its time stops, nothing is sampled
 * and its skinned meshes follow the joints where physics has them. Once the
 * ragdoll lets go it blends from where they lay into its clip over the
 * ragdoll's blendTime, from their world placements, so the game may move the
 * character first (to where the body lies, to get up from there). One whose
 * ragdoll keeps its pose (RagdollComponent::keepPose) leaves its joints
 * where they lie instead.
 *
 * An animator none of whose skinned meshes was drawn since its last pose
 * (off screen, out of every shadow) is posed only every few updates; its
 * time still runs. Which updates those are comes from its own and its
 * ancestors' names, so a scene plays the same whatever ids its entities get.
 *
 * StandardScene adds one. What's below an animator is found again when an
 * entity it moved is destroyed, and while its meshes are still loading or
 * the scene is being edited. Game code uses it through its animation()
 * facility (facility::Animation: play(), restart(), clipNames(), length(),
 * and for an animator with a controller setFloat(), setBool(), trigger(),
 * parameter() and inState()) and the AnimatorComponent's fields.
 *
 * An animator with a controller (AnimatorComponent::controller) runs it each
 * update before its time moves on: the first transition that holds is taken
 * (see AnimatorController). Its clips' markers are sent as
 * AnimationMarkerEvents about it as its time passes them, on screen or not.
 * Controllers are compiled once per controller and clip set, and shared.
 */
class AnimationSystem : public System
{
public:
  AnimationSystem(MeshLibrary& meshes, AssetStore& assets);
  ~AnimationSystem() override;
  /**
   * Every clip an animator can play.
   * @param animator the entity with the AnimatorComponent
   * @return their names; empty until its model has loaded
   */
  std::vector<std::string> clipNames(const Entity& animator) const;
  /**
   * An animator's clips.
   * @param animator the entity with the AnimatorComponent
   * @return its clips; null before its model has loaded, or with none
   */
  const AnimationSet* clips(const Entity& animator) const;
  /**
   * Whether an animator's controller is in a state now (the one playing,
   * fading in or not).
   * @param animator the entity with the AnimatorComponent
   * @param state the state, by its name's hash
   * @return whether it is; false without a controller, or before its model
   *         has loaded
   */
  bool inState(const Entity& animator, AnimationName state) const;
  /**
   * A clip's length (it's loaded the first time its animator updates).
   * @param animator the entity with the AnimatorComponent
   * @param clip the clip (empty: the one playing)
   * @return seconds; 0 for no such clip, or before its model has loaded
   */
  float length(const Entity& animator, std::string_view clip = {}) const;
  /** @return whether the scene is playing (see setLive()) */
  inline bool live() const { return m_live; }
  /**
   * A controller parameter's value (a Bool's or Trigger's: 0 or 1).
   * @param animator the entity with the AnimatorComponent
   * @param parameter the parameter, by its name's hash
   * @return its value; 0 for no such parameter (warned once)
   */
  float parameter(const Entity& animator, AnimationName parameter) const;
  /**
   * Plays a clip from its start, at once, cross-fading from what's playing.
   * Playing the clip that's playing just carries on (restart() goes back to
   * its start); before its first update an animator starts where its `time`
   * says, as the scene does.
   * @param animator the entity with the AnimatorComponent
   * @param clip the clip, by name
   * @param fade seconds of cross-fade (0: at once)
   */
  void play(const Entity& animator, std::string_view clip, float fade = 0.0f);
  /**
   * @param animator the entity with the AnimatorComponent
   * @return whether its clip plays while editing (setPreview())
   */
  bool previewing(const Entity& animator) const;
  /**
   * Plays the clip that's playing again from its start, at once: clips still
   * fading out are dropped.
   * @param animator the entity with the AnimatorComponent
   */
  void restart(const Entity& animator);
  /**
   * Sets whether the scene is playing (the default): animators' times run and
   * their joints' transforms are set. Off (the editor, editing): each shows
   * its pose at its `time` without moving its joints, its time running only
   * while it's previewed (setPreview()).
   * @param live whether the scene is playing
   */
  inline void setLive(bool live) { m_live = live; }
  /**
   * Set a controller parameter (a Bool or Trigger: 0 off, else on). A name
   * its controller hasn't is ignored, warned once.
   * @param animator the entity with the AnimatorComponent
   * @param parameter the parameter, by its name's hash
   * @param value its value
   */
  void
  setParameter(const Entity& animator, AnimationName parameter, float value);

  /**
   * While editing: plays an animator's clip (its time runs), or stops it.
   * @param animator the entity with the AnimatorComponent
   * @param preview whether it plays
   */
  void setPreview(const Entity& animator, bool preview);

protected:
  void create() override;
  void update(double deltaTime) override;

private:
  // A controller compiled for a clip set, kept while animators use it.
  struct CompiledGraph
  {
    const AnimatorController* controller = nullptr;
    uint64_t fingerprint = 0;
    std::shared_ptr<const AnimatorGraph> graph;
    std::weak_ptr<const AnimationSet> set;
  };

  void advance(AnimatorComponent& animator, float seconds, bool running);
  // One of its layers over the base: its transition (one an update), then
  // its fades moved on, markers from its newest (into m_markers).
  void advanceOver(AnimatorComponent& animator,
                   std::size_t layer,
                   float step,
                   bool moving);
  void bind(const Entity& entity, AnimatorBinding& binding);
  void bindNodes(const Entity& entity, AnimatorBinding& binding);
  void bindSkins(AnimatorBinding& binding);
  // Blends m_pose from where its ragdoll let go of its joints, by how much
  // of the blend is left.
  void blendFromLetGo(const Entity& entity, const AnimatorBinding& binding);
  // One layer's fades sampled and blended over m_pose: each clip by its
  // fade's weight times its share of its motion, times `weight`; what's left
  // (fades of no clip, and 1 - weight) keeps m_pose. Only the nodes `mask`
  // holds (null: all).
  void blendLayer(AnimatorBinding& binding,
                  const AnimationSet& set,
                  const AnimatorGraph& graph,
                  const AnimationPlayback& playback,
                  std::span<const float> parameters,
                  float weight,
                  const char* mask);
  // Which nodes each of its graph's layers over the base moves (its
  // binding's layerMasks), from their joints' names (one not below it
  // warned about once).
  void buildMasks(const AnimatorComponent& animator, AnimatorBinding& binding);
  // The animator's clips (null: none, or not loaded); `waiting` says whether
  // they, or a mesh that tells whose they are, are still loading.
  std::shared_ptr<const AnimationSet>
  clipsFor(const AnimatorComponent& animator, bool& waiting) const;
  // Each node relative to the animator (m_models), down the tree.
  void composeModels(const AnimatorBinding& binding);
  // A limp ragdoll's skinned meshes posed from its joints where physics has
  // them, its clips left alone; where they are is kept for the let-go blend.
  void follow(const Entity& entity, AnimatorBinding& binding);
  // Its controller compiled for its clips, from the cache (compiled now if
  // it isn't there, or its controller has changed since).
  std::shared_ptr<const AnimatorGraph>
  graphFor(const AnimatorComponent& animator, const AnimationSet& set);
  // The motion the animator's `clip` names (kNoAnimationIndex: none).
  static uint16_t motionNamed(const AnimatorComponent& animator);
  // A parameter's index in its animator's values: from its graph, or before
  // it's bound from its controller (its values made then); kNoAnimationIndex
  // (warned once) when it has none by that name.
  uint16_t parameterIndex(AnimatorComponent& animator,
                          AnimationName parameter) const;
  // Samples its clips, blends from a ragdoll's let-go, moves its joints
  // (playing) and poses its skinned meshes.
  void pose(const Entity& entity, AnimatorComponent& animator, float seconds);
  // Its layers sampled and blended into m_pose, from rest: the base, then
  // each over it.
  void sample(AnimatorComponent& animator);
  // Each skinned mesh's palette and bounds, to the mesh library.
  void skin(const AnimatorBinding& binding);
  // Whether what's below it must be found again.
  bool stale(const AnimatorComponent& animator) const;
  const std::vector<int>& targetsFor(AnimatorBinding& binding,
                                     const AnimationSet& set,
                                     const AnimationClip& clip);
  // Note which nodes a set's clips move (once per set).
  void useSet(AnimatorBinding& binding, const AnimationSet& set);
  // Its joints' transforms set to the pose sampled (while playing).
  void writeJoints(const AnimatorBinding& binding) const;

  AssetStore& m_assets;
  uint64_t m_frame = 0;
  // Controllers compiled for clip sets, shared by the animators using them.
  std::vector<CompiledGraph> m_graphs;
  // m_jointModels, m_markers, m_mix, m_mixWeights, m_models, m_palette,
  // m_pose and m_posed are scratch, kept to reuse (one animator is advanced
  // and posed at a time).
  std::vector<glm::mat4> m_jointModels;
  bool m_live = true;
  std::vector<AnimationName> m_markers;
  MeshLibrary& m_meshes;
  std::vector<JointPose> m_mix;
  std::vector<float> m_mixWeights;
  std::vector<glm::mat4> m_models;
  std::vector<glm::mat4> m_palette;
  std::vector<JointPose> m_pose;
  // Each clip of the mix posed, one after another, the nodes of each.
  std::vector<JointPose> m_posed;
  // Unknown parameter and joint names warned about: (controller, name).
  mutable std::vector<std::pair<const void*, uint32_t>> m_warned;
};

} // namespace sfs
