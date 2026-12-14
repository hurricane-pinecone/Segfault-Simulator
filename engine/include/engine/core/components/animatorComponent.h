#pragma once

#include "engine/core/animation/animation.h"
#include "engine/core/animation/animatorController.h"
#include "engine/core/animation/animatorGraph.h"
#include "engine/core/assets/scriptableObject.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/rendering/mesh.h"

#include <glm/glm/ext/matrix_float4x4.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sfs
{

/** A skinned mesh below an animator, as AnimationSystem's bound it. */
struct AnimatorSkin
{
  /** Its MeshRendererComponent's mesh. */
  MeshHandle base;
  /** Each of its skin's joints' place in the animator's nodes (-1: none). */
  std::vector<int> joints;
  /** The entity it's on. */
  Entity mesh;
  /** Its entity's place in the animator's nodes. */
  std::size_t node = 0;
};

/**
 * What AnimationSystem has found below an animator and keeps to pose it
 * (AnimatorComponent::binding): not saved, and never written by a game.
 */
struct AnimatorBinding
{
  /** Whether its clips move each node (it starts from its rest pose). */
  std::vector<char> animated;
  /** Each node's place in `nodes`, by its name. */
  std::unordered_map<std::string, int> byName;
  /** Its clips, once loaded. */
  std::shared_ptr<const AnimationSet> clips;
  /** What it runs on its clips (its controller's, compiled; shared). */
  std::shared_ptr<const AnimatorGraph> graph;
  /** Whether every mesh below it had loaded when it was bound. */
  bool complete = true;
  /**
   * For each of its graph's layers over the base, whether it moves each node
   * (layer by layer, `nodes.size()` each): what the layer's joints hold.
   */
  std::vector<char> layerMasks;
  /** Updates since it was bound. */
  uint32_t framesSinceBind = 0;
  /**
   * The entities below it (down to another animator), parents first, the
   * animator first of all.
   */
  std::vector<Entity> nodes;
  /** Each node's parent's place in `nodes` (-1 for the animator). */
  std::vector<int> parents;
  /** Whether its clip plays while editing. */
  bool preview = false;
  /** Its skinned meshes. */
  std::vector<AnimatorSkin> skins;
  /** The controller its graph was compiled from. */
  const AnimatorController* controllerSeen = nullptr;
  /** The `source` its clips were loaded for. */
  std::string sourceSeen;
  /**
   * Which of the updates it's posed on while off screen, drawn from the
   * names of it and its ancestors.
   */
  uint64_t stagger = 0;
  /** Whether it's to be bound again. */
  bool stale = true;
  /** Each clip's channels' nodes (-1: none), for the set in `targetsOf`. */
  std::unordered_map<const AnimationClip*, std::vector<int>> targets;
  /** The set `animated` and `targets` were worked out for. */
  const AnimationSet* targetsOf = nullptr;
  /** Its `time` as last written, to tell a seek from outside. */
  float timeWritten = -1.0f;
  /** Whether a ragdoll on its entity simulated at its last update. */
  bool limp = false;
  /**
   * Each node's world placement as its ragdoll last had it, blended from
   * once the ragdoll lets go.
   */
  std::vector<glm::mat4> letGo;
  /** Seconds left of blending from `letGo`. */
  float letGoLeft = 0.0f;
  /** How long blending from `letGo` takes, in seconds. */
  float letGoTime = 0.0f;
};

/**
 * Plays a model's animation clips (a glTF's animations: Blender's actions)
 * on the entities below it: put it on a skinned model's root (or any entity
 * above both its joints and its skinned meshes). Its clips' channels move
 * the entities named as their nodes (the model's joints, which a held tool
 * can be parented to), and each skinned mesh below it deforms with them, on
 * the GPU (see AnimationSystem).
 *
 * Its fields are what it starts with when the scene plays, and what the
 * editor shows (posed at `time` while editing, without moving the joints).
 * A game plays a clip, with a cross-fade of its own, or restarts one,
 * through the animation() facility (play(), restart(); length() and
 * clipNames() answer about its clips), and drives the rest through its fields
 * (`playing` false holds it, `speed`, `time` seeks; writing `clip` switches,
 * cross-fading over `fade`).
 *
 * With a `controller` (an AnimatorController asset), its states are what it
 * plays: the controller picks them from the parameters a game sets through
 * the facility (setFloat(), setBool(), trigger()), each state with its own
 * looping and speed (times this animator's). `clip` is then the state it's
 * in, and writing it (or play()) jumps there. Each clip marker its state
 * passes is sent as an AnimationMarkerEvent about it. A controller's layers
 * (AnimatorLayer) each run a state of their own over the joints they move;
 * `clip`, `time` and `finished` are about its base layer.
 *
 * @param std::string clip - the clip it plays, by name, or with a
 *        controller its state (empty: none, its model as bound)
 * @param float speed - how fast it plays (1 as made, 0 held, negative
 *        backwards)
 * @param bool loop - whether the clip starts again at its end (else it
 *        stops there, holding its last pose)
 * @param bool playing - whether its time runs (off: held where it is)
 * @param float time - where it is in the clip, 0 at its start to 1 at its
 *        end; the system keeps it up to date as it plays, and setting it
 *        seeks
 * @param float fade - how long switching to another clip (by changing
 *        `clip`) cross-fades, in seconds; play() takes its own
 * @param std::string source - the model asset ("asset:<id>") whose clips it
 *        plays; empty: its skinned meshes' own model's
 * @param AssetRef<AnimatorController> controller - the state machine it
 *        runs (none: it plays `clip`)
 */
struct [[sfs::component]] AnimatorComponent
{
  std::string clip;
  [[sfs::range(-3, 3)]] float speed = 1.0f;
  bool loop = true;
  bool playing = true;
  [[sfs::range(0, 1)]] float time = 0.0f;
  [[sfs::range(0, 2)]] float fade = 0.2f;
  std::string source;
  AssetRef<AnimatorController> controller;

  /** Its controller's parameters' values, in the controller's order. */
  [[sfs::hide]] std::vector<float> parameters;
  /** Its base layer's motions as they play, with their fades
   * (AnimationSystem's). */
  [[sfs::hide]] AnimationPlayback playback;
  /**
   * Its controller's layers' motions as they play, the layers over the base
   * in order (AnimationSystem's).
   */
  [[sfs::hide]] std::vector<AnimationPlayback> layerPlayback;
  /** Whether it has been updated once. */
  [[sfs::hide]] bool started = false;
  /** Whether a state or clip that doesn't loop has reached its end. */
  [[sfs::hide]] bool finished = false;
  /** What's below it, as AnimationSystem's bound it. */
  [[sfs::hide]] AnimatorBinding binding;
};

} // namespace sfs
