#include "engine/runtime/animation/animationSystem.h"

#include "engine/core/animation/animation.h"
#include "engine/core/assets/assetDatabase.h"
#include "engine/core/components/animatorComponent.h"
#include "engine/core/components/meshRendererComponent.h"
#include "engine/core/components/nameComponent.h"
#include "engine/core/components/ragdollComponent.h"
#include "engine/core/components/restPoseComponent.h"
#include "engine/core/components/transformComponent.h"
#include "engine/core/ecs/entity.h"
#include "engine/core/ecs/registry.h"
#include "engine/core/hierarchy/hierarchy.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/util/hash.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/assetStore/assetStore.h"
#include "engine/runtime/assetStore/modelData.h"
#include "engine/runtime/facilities/time.h"
#include "engine/runtime/rendering/meshLibrary.h"

#include <glm/glm/ext/matrix_float4x4.hpp>
#include <glm/glm/matrix.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sfs
{

namespace
{
// How often an animator none of whose meshes was drawn is posed (its time
// runs every update).
constexpr uint64_t UNSEEN_EVERY = 8;
// While editing, what's below an animator is found again this often (the
// hierarchy is being changed by hand); and, while a mesh below one is still
// loading, as often in a game.
constexpr uint32_t REBIND_FRAMES = 30;

JointPose poseOf(const Entity& entity)
{
  const TransformComponent* t = entity.getComponent<const TransformComponent>();

  if (!t)
    return {};

  return {t->position, t->rotation, t->scale};
}

// Its RestPoseComponent's pose, or its transform's if it has none.
JointPose restOf(const Entity& entity)
{
  const RestPoseComponent* rest =
      entity.getComponent<const RestPoseComponent>();

  if (!rest)
    return poseOf(entity);

  return {rest->position, rest->rotation, rest->scale};
}

// The update of every UNSEEN_EVERY an off-screen animator is posed on. It's
// drawn from its own and its ancestors' names, never its id: what's below an
// animator (a joint a held tool or a game reads) is posed on those updates,
// so the scene's play mustn't hang on the ids its entities get.
uint64_t staggerOf(const Entity& animator)
{
  uint64_t hash = kFnv1a64Offset;

  for (Entity node = animator; node.isValid(); node = hierarchy::parentOf(node))
    if (const NameComponent* name = node.getComponent<const NameComponent>())
      hash = fnv1a64(name->name, hash);

  return mix64(hash) % UNSEEN_EVERY;
}
} // namespace

AnimationSystem::AnimationSystem(MeshLibrary& meshes, AssetStore& assets)
    : m_assets(assets), m_meshes(meshes)
{
}

// Nothing to free: the mesh library lets go of posed copies no one keeps
// (and frees the rest with itself, whichever goes first).
AnimationSystem::~AnimationSystem() = default;

void AnimationSystem::create()
{
  registerComponent<AnimatorComponent>();
  // Game time, but once a frame: posing is only seen once a frame.
  setTimeStep(TimeStep::Frame);
}

void AnimationSystem::update(double deltaTime)
{
  SFS_PROFILE_SCOPE("update/animation");
  ++m_frame;
  const float seconds = time().paused() ? 0.0f : static_cast<float>(deltaTime);

  for (auto [entity, animator] : getEntities<AnimatorComponent>())
  {
    AnimatorBinding& binding = animator.binding;
    ++binding.framesSinceBind;

    if (stale(animator))
    {
      bind(entity, binding);
      bool waiting = false;
      binding.clips = clipsFor(animator, waiting);
      binding.sourceSeen = waiting ? std::string() : animator.source;

      if (waiting)
        binding.complete = false; // look again soon
    }

    if (!binding.clips)
    {
      // Nothing to play (yet): its meshes as bound.
      for (const AnimatorSkin& skin : binding.skins)
        m_meshes.keepSkin(skin.base, skin.mesh.getId());

      continue;
    }

    // A ragdoll gone limp: physics moves its joints; its skins follow them.
    const RagdollComponent* ragdoll =
        entity.getComponent<const RagdollComponent>();

    // (Or come to rest and frozen where it lay.)
    if (ragdoll && (ragdoll->simulating || ragdoll->keepPose) && m_live)
    {
      binding.limp = true;
      follow(entity, binding);
      continue;
    }

    // Let go: blended from where the joints lay.
    if (binding.limp)
    {
      binding.limp = false;
      binding.letGoTime = ragdoll ? ragdoll->blendTime : 0.0f;
      binding.letGoLeft = binding.letGoTime;
    }

    advance(animator, seconds, m_live || binding.preview);

    // Off screen: posed now and then (its time ran anyway); always while
    // getting up from a ragdoll.
    bool seen = binding.skins.empty() || !m_live || binding.letGoLeft > 0.0f;

    for (const AnimatorSkin& skin : binding.skins)
    {
      const MeshLibrary::SkinPose* pose =
          m_meshes.skinPose(skin.base, skin.mesh.getId());
      seen = seen || !pose || pose->drawn;
    }

    if (!seen && (m_frame + binding.stagger) % UNSEEN_EVERY != 0)
    {
      for (const AnimatorSkin& skin : binding.skins)
        m_meshes.keepSkin(skin.base, skin.mesh.getId());

      continue;
    }

    pose(entity, animator, seconds);
  }

  m_meshes.releaseUnusedSkins();
}

std::vector<std::string>
AnimationSystem::clipNames(const Entity& animator) const
{
  std::vector<std::string> names;
  const AnimationSet* set = clips(animator);

  if (!set)
    return names;

  names.reserve(set->clips.size());

  for (const AnimationClip& clip : set->clips)
    names.push_back(clip.name);

  return names;
}

const AnimationSet* AnimationSystem::clips(const Entity& animator) const
{
  const AnimatorComponent* component =
      animator.getComponent<const AnimatorComponent>();
  return component ? component->binding.clips.get() : nullptr;
}

float AnimationSystem::length(const Entity& animator,
                              std::string_view clip) const
{
  const AnimationSet* set = clips(animator);
  const AnimatorComponent* component =
      animator.getComponent<const AnimatorComponent>();

  if (!set || !component)
    return 0.0f;

  const AnimationClip* found =
      set->find(clip.empty() ? std::string_view(component->clip) : clip);
  return found ? found->duration : 0.0f;
}

void AnimationSystem::play(const Entity& entity,
                           std::string_view clip,
                           float fade)
{
  AnimatorComponent* animator = entity.getComponent<AnimatorComponent>();

  if (!animator)
    return;

  animator->playing = true;

  if (clip == animator->clip && animator->started)
    return;

  animator->clip = std::string(clip);

  // Before its first update it starts where its `time` says, as the scene
  // does; with no clip, its update lets go of what played.
  if (!animator->started || animator->clip.empty())
    return;

  animator->playback.play(animator->clip, m_live ? fade : 0.0f);
  animator->binding.timeWritten = -1.0f;
}

bool AnimationSystem::previewing(const Entity& animator) const
{
  const AnimatorComponent* component =
      animator.getComponent<const AnimatorComponent>();
  return component && component->binding.preview;
}

void AnimationSystem::restart(const Entity& entity)
{
  AnimatorComponent* animator = entity.getComponent<AnimatorComponent>();

  if (!animator)
    return;

  animator->playing = true;
  animator->time = 0.0f;
  animator->binding.timeWritten = -1.0f;
  animator->playback.clear();

  if (!animator->clip.empty())
    animator->playback.play(animator->clip);
}

void AnimationSystem::setPreview(const Entity& animator, bool preview)
{
  if (AnimatorComponent* component = animator.getComponent<AnimatorComponent>())
    component->binding.preview = preview;
}

void AnimationSystem::advance(AnimatorComponent& animator,
                              float seconds,
                              bool running)
{
  AnimatorBinding& binding = animator.binding;
  const AnimationSet* set = binding.clips.get();
  const auto durationOf = [set](const std::string& name)
  {
    const AnimationClip* clip = set ? set->find(name) : nullptr;
    return clip ? clip->duration : 0.0f;
  };
  AnimationPlayback& playback = animator.playback;
  const AnimationPlayback::Layer* current = playback.current();

  // Its clip changed in its fields (the Inspector, a script), or the scene
  // starts: from where its `time` says.
  if (animator.clip.empty())
    playback.clear();
  else if (!current || current->clip != animator.clip)
  {
    const float start =
        std::clamp(animator.time, 0.0f, 1.0f) * durationOf(animator.clip);
    const float fade = m_live && animator.started ? animator.fade : 0.0f;
    playback.play(animator.clip, fade, start);
    binding.timeWritten = -1.0f;
  }

  // `time` set from outside (the Inspector, a script): seek to it.
  if (AnimationPlayback::Layer* layer = playback.current();
      layer && binding.timeWritten >= 0.0f &&
      animator.time != binding.timeWritten)
    layer->time =
        std::clamp(animator.time, 0.0f, 1.0f) * durationOf(layer->clip);

  if (running && animator.playing)
    playback.advance(seconds * animator.speed, animator.loop, durationOf);

  animator.finished = false;

  if (const AnimationPlayback::Layer* layer = playback.current())
  {
    const float duration = durationOf(layer->clip);
    animator.time = duration > 0.0f ? layer->time / duration : 0.0f;
    animator.finished = !animator.loop && duration > 0.0f &&
                        (animator.speed >= 0.0f ? layer->time >= duration
                                                : layer->time <= 0.0f);
  }

  binding.timeWritten = animator.time;
  animator.started = true;
}

void AnimationSystem::bind(const Entity& entity, AnimatorBinding& binding)
{
  binding.nodes.clear();
  binding.parents.clear();
  binding.byName.clear();
  binding.skins.clear();
  binding.targets.clear();
  binding.targetsOf = nullptr;
  binding.complete = true;
  binding.stale = false;
  binding.framesSinceBind = 0;
  binding.stagger = staggerOf(entity);
  bindNodes(entity, binding);
  bindSkins(binding);
  binding.animated.assign(binding.nodes.size(), 0);
}

void AnimationSystem::bindNodes(const Entity& entity, AnimatorBinding& binding)
{
  // Everything below it, down to another animator (whose entities are its).
  // A model's nodes recorded their rest pose as they loaded; one made in code
  // rests as it's first found.
  const auto add = [&](const Entity& node, int parent)
  {
    const int index = static_cast<int>(binding.nodes.size());
    binding.nodes.push_back(node);
    binding.parents.push_back(parent);

    if (const NameComponent* name = node.getComponent<const NameComponent>())
      binding.byName.try_emplace(name->name, index);

    if (m_live && !node.hasComponent<RestPoseComponent>())
      hierarchy::recordRestPose(node);
  };
  add(entity, -1);
  const hierarchy::DescendantRange below = hierarchy::descendants(entity);

  for (auto it = below.begin(); it != below.end(); ++it)
  {
    const Entity node = *it;

    if (node.hasComponent<AnimatorComponent>())
    {
      it.skipChildren();
      continue;
    }

    // In preorder, its parent is the last node added or one of its
    // ancestors.
    const Entity parent = hierarchy::parentOf(node);
    int above = static_cast<int>(binding.nodes.size()) - 1;

    while (above >= 0 && binding.nodes[above] != parent)
      above = binding.parents[above];

    add(node, above);
  }
}

void AnimationSystem::bindSkins(AnimatorBinding& binding)
{
  for (std::size_t i = 0; i < binding.nodes.size(); ++i)
  {
    const MeshRendererComponent* meshRenderer =
        binding.nodes[i].getComponent<const MeshRendererComponent>();

    if (!meshRenderer)
      continue;

    const MeshHandle mesh = meshRenderer->mesh;

    if (m_meshes.isPending(mesh))
      binding.complete = false;

    const MeshSkin* skin = m_meshes.skin(mesh);

    if (!skin)
      continue;

    AnimatorSkin bound;
    bound.mesh = binding.nodes[i];
    bound.node = i;
    bound.base = mesh;
    bound.joints.reserve(skin->joints.size());

    for (const std::string& joint : skin->joints)
    {
      const auto found = binding.byName.find(joint);
      bound.joints.push_back(found != binding.byName.end() ? found->second
                                                           : -1);
    }

    binding.skins.push_back(std::move(bound));
  }
}

void AnimationSystem::blendFromLetGo(const Entity& entity,
                                     const AnimatorBinding& binding)
{
  const std::size_t count =
      std::min(binding.nodes.size(), binding.letGo.size());

  if (binding.letGoTime <= 0.0f || count == 0)
    return;

  // How much of the let-go pose is left, eased out.
  const float left =
      std::clamp(binding.letGoLeft / binding.letGoTime, 0.0f, 1.0f);
  const float weights[2] = {1.0f - left * left * (3.0f - 2.0f * left),
                            left * left * (3.0f - 2.0f * left)};
  // Where the animator is now: the game may have moved it since.
  const glm::mat4 animator = hierarchy::worldMatrix(entity);

  for (std::size_t i = 1; i < count; ++i)
  {
    if (!binding.nodes[i].hasComponent<TransformComponent>())
      continue;

    const int parent = binding.parents[i];
    const glm::mat4& above =
        parent <= 0 ? animator
                    : binding.letGo[static_cast<std::size_t>(parent)];
    const TransformComponent lay =
        TransformComponent::fromMatrix(glm::inverse(above) * binding.letGo[i]);
    const JointPose poses[2] = {
        m_pose[i], {lay.position, lay.rotation, lay.scale}};
    m_pose[i] = blendPoses(poses, weights);
  }
}

std::shared_ptr<const AnimationSet>
AnimationSystem::clipsFor(const AnimatorComponent& animator,
                          bool& waiting) const
{
  const AnimatorBinding& binding = animator.binding;
  waiting = false;
  std::optional<AssetId> model;

  if (!animator.source.empty())
  {
    if (const std::optional<AssetMeshName> named =
            parseAssetMeshName(animator.source))
      model = named->model;
  }
  else
    for (const AnimatorSkin& skin : binding.skins)
      if (const std::optional<AssetMeshName> named =
              parseAssetMeshName(m_meshes.nameOf(skin.base)))
      {
        model = named->model;
        break;
      }

  if (!model)
  {
    waiting = !binding.complete;
    return nullptr;
  }

  const ModelData* data = nullptr;
  const AssetStore::LoadState state = m_assets.requestModel(*model, &data);
  waiting = state == AssetStore::LoadState::Loading;
  return data ? data->animations : nullptr;
}

void AnimationSystem::composeModels(const AnimatorBinding& binding)
{
  const std::size_t count = binding.nodes.size();
  m_models.resize(count);

  for (std::size_t i = 0; i < count; ++i)
  {
    const int parent = binding.parents[i];
    const glm::mat4 local = binding.nodes[i].hasComponent<TransformComponent>()
                                ? m_pose[i].matrix()
                                : glm::mat4(1.0f);
    m_models[i] = parent < 0
                      ? glm::mat4(1.0f)
                      : m_models[static_cast<std::size_t>(parent)] * local;
  }
}

void AnimationSystem::follow(const Entity& entity, AnimatorBinding& binding)
{
  const std::size_t count = binding.nodes.size();
  m_pose.resize(count);

  for (std::size_t i = 0; i < count; ++i)
    m_pose[i] = poseOf(binding.nodes[i]);

  composeModels(binding);
  skin(binding);
  const glm::mat4 world = hierarchy::worldMatrix(entity);
  binding.letGo.resize(count);

  for (std::size_t i = 0; i < count; ++i)
    binding.letGo[i] = world * m_models[i];
}

void AnimationSystem::pose(const Entity& entity,
                           AnimatorComponent& animator,
                           float seconds)
{
  AnimatorBinding& binding = animator.binding;
  sample(animator);

  if (m_live && binding.letGoLeft > 0.0f)
  {
    blendFromLetGo(entity, binding);
    binding.letGoLeft = std::max(binding.letGoLeft - seconds, 0.0f);
  }

  composeModels(binding);

  // Playing: the joints are moved (what's attached to them follows).
  if (m_live)
    writeJoints(binding);

  skin(binding);
}

void AnimationSystem::sample(AnimatorComponent& animator)
{
  AnimatorBinding& binding = animator.binding;
  const AnimationSet* set = binding.clips.get();
  const std::size_t count = binding.nodes.size();
  m_pose.resize(count);

  // What its clips move starts from rest (so a channel one clip has and
  // another doesn't goes back); the rest as they are now. While editing
  // nothing moves the joints, so they're at rest as they are.
  if (set)
    useSet(binding, *set);

  for (std::size_t i = 0; i < count; ++i)
    m_pose[i] = binding.animated[i] && m_live ? restOf(binding.nodes[i])
                                              : poseOf(binding.nodes[i]);

  const std::vector<AnimationPlayback::Layer>& layers =
      animator.playback.layers();

  if (!set || layers.empty())
    return;

  if (layers.size() == 1)
  {
    if (const AnimationClip* clip = set->find(layers.front().clip))
      applyClip(
          *clip, layers.front().time, targetsFor(binding, *set, *clip), m_pose);

    return;
  }

  // Each layer posed from rest, then mixed by weight: only the nodes they
  // move.
  std::vector<std::vector<JointPose>> posed;
  std::vector<float> weights;
  posed.reserve(layers.size());
  weights.reserve(layers.size());

  for (const AnimationPlayback::Layer& layer : layers)
  {
    m_layerPose = m_pose;

    if (const AnimationClip* clip = set->find(layer.clip))
      applyClip(
          *clip, layer.time, targetsFor(binding, *set, *clip), m_layerPose);

    posed.push_back(m_layerPose);
    weights.push_back(layer.weight);
  }

  std::vector<JointPose> mix(layers.size());

  for (std::size_t i = 0; i < count; ++i)
  {
    if (!binding.animated[i])
      continue;

    for (std::size_t l = 0; l < posed.size(); ++l)
      mix[l] = posed[l][i];

    m_pose[i] = blendPoses(mix, weights);
  }
}

void AnimationSystem::skin(const AnimatorBinding& binding)
{
  for (const AnimatorSkin& skin : binding.skins)
  {
    const MeshSkin* meshSkin = m_meshes.skin(skin.base);

    if (!meshSkin || meshSkin->joints.size() != skin.joints.size())
      continue;

    m_jointModels.resize(skin.joints.size());

    for (std::size_t j = 0; j < skin.joints.size(); ++j)
      m_jointModels[j] =
          skin.joints[j] >= 0
              ? m_models[static_cast<std::size_t>(skin.joints[j])]
              : m_models[skin.node];

    skinPalette(*meshSkin, m_jointModels, m_models[skin.node], m_palette);
    m_meshes.setSkinPose(skin.base,
                         skin.mesh.getId(),
                         m_palette,
                         skinnedBounds(*meshSkin, m_palette));
  }
}

bool AnimationSystem::stale(const AnimatorComponent& animator) const
{
  const AnimatorBinding& binding = animator.binding;

  if (binding.stale || animator.source != binding.sourceSeen)
    return true;

  for (const Entity& node : binding.nodes)
    if (!node.isValid())
      return true;

  return binding.framesSinceBind >= REBIND_FRAMES &&
         (!m_live || !binding.complete);
}

const std::vector<int>& AnimationSystem::targetsFor(AnimatorBinding& binding,
                                                    const AnimationSet& set,
                                                    const AnimationClip& clip)
{
  useSet(binding, set);
  auto [it, made] = binding.targets.try_emplace(&clip);

  if (made)
  {
    it->second.reserve(clip.channels.size());

    for (const AnimationChannel& channel : clip.channels)
    {
      const auto found = binding.byName.find(channel.node);
      // Never the animator itself: it's where the game places the model.
      it->second.push_back(found != binding.byName.end() && found->second > 0
                               ? found->second
                               : -1);
    }
  }

  return it->second;
}

void AnimationSystem::useSet(AnimatorBinding& binding, const AnimationSet& set)
{
  if (binding.targetsOf == &set)
    return;

  // A new set: which nodes any of its clips move.
  binding.targets.clear();
  binding.targetsOf = &set;
  std::fill(binding.animated.begin(), binding.animated.end(), 0);

  for (const std::string& node : set.animatedNodes())
    if (const auto found = binding.byName.find(node);
        found != binding.byName.end() && found->second > 0)
      binding.animated[static_cast<std::size_t>(found->second)] = 1;
}

void AnimationSystem::writeJoints(const AnimatorBinding& binding) const
{
  for (std::size_t i = 1; i < binding.nodes.size(); ++i)
  {
    if (!binding.animated[i])
      continue;

    TransformComponent* transform =
        binding.nodes[i].getComponent<TransformComponent>();

    if (!transform)
      continue;

    transform->position = m_pose[i].translation;
    transform->rotation = m_pose[i].rotation;
    transform->scale = m_pose[i].scale;
  }
}

} // namespace sfs
