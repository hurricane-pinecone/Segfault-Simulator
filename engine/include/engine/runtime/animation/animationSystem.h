#pragma once

#include "engine/core/animation/animation.h"
#include "engine/core/components/animatorComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/system.h"

#include <glm/glm/ext/matrix_float4x4.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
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
 * facility (facility::Animation: play(), restart(), clipNames(), length())
 * and the AnimatorComponent's fields.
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
   * A clip's length (it's loaded the first time its animator updates).
   * @param animator the entity with the AnimatorComponent
   * @param clip the clip (empty: the one playing)
   * @return seconds; 0 for no such clip, or before its model has loaded
   */
  float length(const Entity& animator, std::string_view clip = {}) const;
  /** @return whether the scene is playing (see setLive()) */
  inline bool live() const { return m_live; }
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
   * While editing: plays an animator's clip (its time runs), or stops it.
   * @param animator the entity with the AnimatorComponent
   * @param preview whether it plays
   */
  void setPreview(const Entity& animator, bool preview);

protected:
  void create() override;
  void update(double deltaTime) override;

private:
  void advance(AnimatorComponent& animator, float seconds, bool running);
  void bind(const Entity& entity, AnimatorBinding& binding);
  void bindNodes(const Entity& entity, AnimatorBinding& binding);
  void bindSkins(AnimatorBinding& binding);
  // Blends m_pose from where its ragdoll let go of its joints, by how much
  // of the blend is left.
  void blendFromLetGo(const Entity& entity, const AnimatorBinding& binding);
  // The animator's clips (null: none, or not loaded); `waiting` says whether
  // they, or a mesh that tells whose they are, are still loading.
  std::shared_ptr<const AnimationSet>
  clipsFor(const AnimatorComponent& animator, bool& waiting) const;
  // Each node relative to the animator (m_models), down the tree.
  void composeModels(const AnimatorBinding& binding);
  // A limp ragdoll's skinned meshes posed from its joints where physics has
  // them, its clips left alone; where they are is kept for the let-go blend.
  void follow(const Entity& entity, AnimatorBinding& binding);
  // Samples its clips, blends from a ragdoll's let-go, moves its joints
  // (playing) and poses its skinned meshes.
  void pose(const Entity& entity, AnimatorComponent& animator, float seconds);
  // Its clips' layers sampled and blended into m_pose, from rest.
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
  // m_jointModels, m_layerPose, m_models, m_palette and m_pose are scratch,
  // kept to reuse (one animator is posed at a time).
  std::vector<glm::mat4> m_jointModels;
  std::vector<JointPose> m_layerPose;
  bool m_live = true;
  MeshLibrary& m_meshes;
  std::vector<glm::mat4> m_models;
  std::vector<glm::mat4> m_palette;
  std::vector<JointPose> m_pose;
};

} // namespace sfs
