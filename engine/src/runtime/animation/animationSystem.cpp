#include "engine/runtime/animation/animationSystem.h"

#include "engine/core/animation/animation.h"
#include "engine/core/animation/animatorController.h"
#include "engine/core/animation/animatorGraph.h"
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
#include "engine/core/logger/logger.h"
#include "engine/core/rendering/mesh.h"
#include "engine/core/util/hash.h"
#include "engine/core/util/profiling.h"
#include "engine/runtime/animation/animationMarkerEvent.h"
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
      binding.controllerSeen = animator.controller.get();

      if (waiting)
        binding.complete = false; // look again soon

      std::shared_ptr<const AnimatorGraph> graph =
          binding.clips ? graphFor(animator, *binding.clips) : nullptr;

      // Another graph: its motions are numbered afresh.
      if (graph != binding.graph)
      {
        animator.playback.clear();
        animator.layerPlayback.clear();
        binding.timeWritten = -1.0f;
        binding.graph = std::move(graph);
      }

      if (binding.graph)
        animator.layerPlayback.resize(binding.graph->layers.size() - 1);

      buildMasks(animator, binding);

      if (binding.graph &&
          animator.parameters.size() != binding.graph->parameters.size())
      {
        animator.parameters.clear();

        for (const AnimatorGraph::Parameter& parameter :
             binding.graph->parameters)
          animator.parameters.push_back(parameter.initial);
      }
    }

    if (!binding.clips || !binding.graph)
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

    for (const AnimationName marker : m_markers)
      send(entity, AnimationMarkerEvent{marker});

    m_markers.clear();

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

bool AnimationSystem::inState(const Entity& animator, AnimationName state) const
{
  const AnimatorComponent* component =
      animator.getComponent<const AnimatorComponent>();
  const AnimatorGraph* graph =
      component ? component->binding.graph.get() : nullptr;

  if (!graph)
    return false;

  const auto in = [graph, state](const AnimationPlayback& playback)
  {
    const AnimationPlayback::Layer* playing = playback.current();
    return playing && playing->motion < graph->motions.size() &&
           graph->motions[playing->motion].id == state;
  };

  // Its base layer's state, or one of its other layers'.
  return in(component->playback) ||
         std::any_of(component->layerPlayback.begin(),
                     component->layerPlayback.end(),
                     in);
}

float AnimationSystem::length(const Entity& animator,
                              std::string_view clip) const
{
  const AnimatorComponent* component =
      animator.getComponent<const AnimatorComponent>();
  const AnimationSet* set = clips(animator);

  if (!set || !component)
    return 0.0f;

  if (const AnimationClip* found =
          set->find(clip.empty() ? std::string_view(component->clip) : clip))
    return found->duration;

  // A state of its controller, in any layer: as long as it plays now.
  const AnimatorGraph* graph = component->binding.graph.get();
  const std::string_view state =
      clip.empty() ? std::string_view(component->clip) : clip;
  uint16_t motion = kNoAnimationIndex;

  for (std::size_t layer = 0;
       graph && layer < graph->layers.size() && motion == kNoAnimationIndex;
       ++layer)
    motion = graph->findMotion(state, layer);

  if (motion == kNoAnimationIndex)
    return 0.0f;

  return lengthOf(
      *set, mixOf(*graph, graph->motions[motion], component->parameters));
}

float AnimationSystem::parameter(const Entity& animator,
                                 AnimationName parameter) const
{
  AnimatorComponent* component = animator.getComponent<AnimatorComponent>();

  if (!component)
    return 0.0f;

  const uint16_t index = parameterIndex(*component, parameter);
  return index < component->parameters.size() ? component->parameters[index]
                                              : 0.0f;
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
  const AnimatorGraph* graph = animator->binding.graph.get();

  // Before its first update it starts where its `time` says, as the scene
  // does; with no clip, its update lets go of what played.
  if (!animator->started || animator->clip.empty() || !graph)
    return;

  // A name it hasn't fades to its rest pose, as a motion of no clips.
  animator->playback.play(motionNamed(*animator), m_live ? fade : 0.0f);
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

  if (!animator->clip.empty() && animator->binding.graph)
    animator->playback.play(motionNamed(*animator));
}

void AnimationSystem::setParameter(const Entity& animator,
                                   AnimationName parameter,
                                   float value)
{
  AnimatorComponent* component = animator.getComponent<AnimatorComponent>();

  if (!component)
    return;

  const uint16_t index = parameterIndex(*component, parameter);

  if (index < component->parameters.size())
    component->parameters[index] = value;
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
  const AnimationSet& set = *binding.clips;
  const AnimatorGraph& graph = *binding.graph;
  AnimationPlayback& playback = animator.playback;
  const AnimationPlayback::Layer* current = playback.current();
  const auto loops = [&graph, &animator](uint16_t motion)
  {
    return graph.controlled && motion < graph.motions.size()
               ? graph.motions[motion].loop
               : animator.loop;
  };

  // A controller starts in its first state.
  if (graph.controlled && animator.clip.empty() && !animator.started &&
      !graph.motions.empty())
    animator.clip = graph.motions[graph.layers[0].entry].name;

  // Its clip (or state) changed in its fields (the Inspector, a script), or
  // the scene starts: from where its `time` says.
  // A name it hasn't plays as a motion of no clips: its rest pose.
  if (animator.clip.empty())
    playback.clear();
  else if (!current ||
           (current->motion < graph.motions.size()
                ? graph.motions[current->motion].name != animator.clip
                : motionNamed(animator) != kNoAnimationIndex))
  {
    const float fade = m_live && animator.started ? animator.fade : 0.0f;
    playback.play(
        motionNamed(animator), fade, std::clamp(animator.time, 0.0f, 1.0f));
    binding.timeWritten = -1.0f;
  }

  // `time` set from outside (the Inspector, a script): seek to it.
  if (AnimationPlayback::Layer* layer = playback.current();
      layer && binding.timeWritten >= 0.0f &&
      animator.time != binding.timeWritten)
  {
    layer->time = std::clamp(animator.time, 0.0f, 1.0f);
    layer->fresh = false;
  }

  const bool moving = running && animator.playing;
  const std::span<float> parameters = animator.parameters;
  m_markers.clear();

  // Its controller's transitions (one an update).
  if (const AnimationPlayback::Layer* layer = playback.current();
      moving && graph.controlled && layer)
    if (const uint16_t taken = chooseTransition(
            graph, 0, *layer, loops(layer->motion), parameters);
        taken != kNoAnimationIndex)
    {
      takeTransition(graph, taken, playback, parameters);
      animator.clip = graph.motions[graph.transitions[taken].to].name;
    }

  const float step = seconds * animator.speed;

  if (moving)
  {
    std::vector<AnimationPlayback::Layer>& layers = playback.layers();
    const auto reached = [this](const ClipMarker& marker)
    { m_markers.push_back(marker.id); };

    for (std::size_t i = 0; i < layers.size(); ++i)
    {
      AnimationPlayback::Layer& layer = layers[i];
      const bool newest = i + 1 == layers.size();
      advanceLayer(graph,
                   set,
                   layer,
                   step,
                   loops(layer.motion),
                   parameters,
                   newest ? &reached : nullptr);
    }

    playback.fade(step);
  }

  // The layers over it, each in a state of its own.
  for (std::size_t layer = 1;
       layer < graph.layers.size() && layer <= animator.layerPlayback.size();
       ++layer)
    advanceOver(animator, layer, step, moving);

  animator.finished = false;

  if (const AnimationPlayback::Layer* layer = playback.current())
  {
    animator.time = layer->time;
    animator.finished =
        !loops(layer->motion) &&
        (animator.speed >= 0.0f ? layer->time >= 1.0f : layer->time <= 0.0f);
  }

  binding.timeWritten = animator.time;
  animator.started = true;
}

void AnimationSystem::advanceOver(AnimatorComponent& animator,
                                  std::size_t layer,
                                  float step,
                                  bool moving)
{
  const AnimatorGraph& graph = *animator.binding.graph;
  const AnimationSet& set = *animator.binding.clips;
  AnimationPlayback& playback = animator.layerPlayback[layer - 1];
  const std::span<float> parameters = animator.parameters;

  if (!playback.current())
    playback.play(graph.layers[layer].entry);

  if (!moving)
    return;

  const auto loops = [&graph](uint16_t motion)
  { return motion < graph.motions.size() && graph.motions[motion].loop; };

  if (const AnimationPlayback::Layer* current = playback.current())
    if (const uint16_t taken = chooseTransition(
            graph, layer, *current, loops(current->motion), parameters);
        taken != kNoAnimationIndex)
      takeTransition(graph, taken, playback, parameters);

  std::vector<AnimationPlayback::Layer>& fades = playback.layers();
  const auto reached = [this](const ClipMarker& marker)
  { m_markers.push_back(marker.id); };

  for (std::size_t i = 0; i < fades.size(); ++i)
  {
    AnimationPlayback::Layer& fade = fades[i];
    advanceLayer(graph,
                 set,
                 fade,
                 step,
                 loops(fade.motion),
                 parameters,
                 i + 1 == fades.size() ? &reached : nullptr);
  }

  playback.fade(step);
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

void AnimationSystem::blendLayer(AnimatorBinding& binding,
                                 const AnimationSet& set,
                                 const AnimatorGraph& graph,
                                 const AnimationPlayback& playback,
                                 std::span<const float> parameters,
                                 float weight,
                                 const char* mask)
{
  const std::size_t count = binding.nodes.size();

  // Each fade's clips (a blend space's two), weighted by the fade's weight
  // times the clip's share of its motion, each at the same share of itself.
  const auto eachClip = [&](auto&& use)
  {
    for (const AnimationPlayback::Layer& fade : playback.layers())
    {
      if (fade.motion >= graph.motions.size())
        continue;

      const MotionMix mix =
          mixOf(graph, graph.motions[fade.motion], parameters);

      for (uint8_t c = 0; c < mix.count; ++c)
        if (mix.clips[c] < set.clips.size())
        {
          const AnimationClip& clip = set.clips[mix.clips[c]];
          use(clip, fade.time * clip.duration, fade.weight * mix.weights[c]);
        }
    }
  };

  std::size_t clips = 0;
  float counted = 0.0f;
  eachClip(
      [&](const AnimationClip&, float, float share)
      {
        ++clips;
        counted += share;
      });
  const float total = std::min(weight * counted, 1.0f);

  if (clips == 0 || total <= 0.0f)
    return;

  // One clip in full over every node: posed where it is.
  if (clips == 1 && !mask && total >= 1.0f - 1e-4f)
  {
    eachClip(
        [&](const AnimationClip& clip, float time, float)
        { applyClip(clip, time, targetsFor(binding, set, clip), m_pose); });
    return;
  }

  // Each clip posed from what's below, then mixed with it by weight: only
  // the nodes they move and the layer holds.
  m_posed.resize(clips * count);
  m_mixWeights.clear();
  m_mixWeights.push_back(1.0f - total);
  std::size_t at = 0;
  eachClip(
      [&](const AnimationClip& clip, float time, float share)
      {
        const std::span<JointPose> posed(m_posed.data() + at * count, count);
        std::copy(m_pose.begin(), m_pose.end(), posed.begin());
        applyClip(clip, time, targetsFor(binding, set, clip), posed);
        m_mixWeights.push_back(weight * share);
        ++at;
      });
  m_mix.resize(clips + 1);

  for (std::size_t i = 0; i < count; ++i)
  {
    if (!binding.animated[i] || (mask && !mask[i]))
      continue;

    m_mix[0] = m_pose[i];

    for (std::size_t c = 0; c < clips; ++c)
      m_mix[c + 1] = m_posed[c * count + i];

    m_pose[i] = blendPoses(m_mix, m_mixWeights);
  }
}

void AnimationSystem::buildMasks(const AnimatorComponent& animator,
                                 AnimatorBinding& binding)
{
  const AnimatorGraph* graph = binding.graph.get();
  const std::size_t count = binding.nodes.size();
  const std::size_t over =
      graph && !graph->layers.empty() ? graph->layers.size() - 1 : 0;
  binding.layerMasks.assign(over * count, 0);

  for (std::size_t l = 0; l < over; ++l)
  {
    const AnimatorGraph::Layer& layer = graph->layers[l + 1];
    char* mask = binding.layerMasks.data() + l * count;

    if (layer.joints.empty())
    {
      std::fill(mask, mask + count, char{1});
      continue;
    }

    for (const std::string& joint : layer.joints)
    {
      if (const auto found = binding.byName.find(joint);
          found != binding.byName.end())
      {
        mask[found->second] = 1;
        continue;
      }

      const std::pair<const void*, uint32_t> key{
          animator.controller.get(), animationName(joint).value};

      if (std::find(m_warned.begin(), m_warned.end(), key) == m_warned.end())
      {
        m_warned.push_back(key);
        LOG_WARN("Animator controller '" +
                 (animator.controller.get()
                      ? animator.controller.get()->assetName()
                      : std::string("(none)")) +
                 "': layer '" + layer.name + "' moves joint '" + joint +
                 "', which its model hasn't");
      }
    }

    // Each joint's branch: nodes come parents first.
    for (std::size_t i = 0; i < count; ++i)
      if (const int parent = binding.parents[i]; parent >= 0 && mask[parent])
        mask[i] = 1;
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

std::shared_ptr<const AnimatorGraph>
AnimationSystem::graphFor(const AnimatorComponent& animator,
                          const AnimationSet& set)
{
  const AnimatorController* controller = animator.controller.get();
  const uint64_t fingerprint = controller ? fingerprintOf(*controller) : 0;

  for (const CompiledGraph& compiled : m_graphs)
    if (compiled.controller == controller &&
        compiled.fingerprint == fingerprint &&
        compiled.set.lock().get() == &set)
      return compiled.graph;

  // Those no animator uses any more go.
  std::erase_if(
      m_graphs,
      [](const CompiledGraph& compiled)
      { return compiled.set.expired() || compiled.graph.use_count() == 1; });

  CompiledGraph& made = m_graphs.emplace_back();
  made.controller = controller;
  made.fingerprint = fingerprint;
  made.graph = std::make_shared<const AnimatorGraph>(
      compileAnimatorGraph(set, controller));
  made.set = animator.binding.clips;
  return made.graph;
}

uint16_t AnimationSystem::motionNamed(const AnimatorComponent& animator)
{
  const AnimatorGraph* graph = animator.binding.graph.get();
  return graph ? graph->findMotion(animator.clip) : kNoAnimationIndex;
}

uint16_t AnimationSystem::parameterIndex(AnimatorComponent& animator,
                                         AnimationName parameter) const
{
  const AnimatorController* controller = animator.controller.get();
  uint16_t found = kNoAnimationIndex;

  if (const AnimatorGraph* graph = animator.binding.graph.get();
      graph && animator.binding.controllerSeen == controller)
    found = graph->findParameter(parameter);
  else if (controller)
  {
    // Not bound yet: its values from its controller, as binding makes them.
    if (animator.parameters.size() != controller->parameters.size())
    {
      animator.parameters.clear();

      for (const AnimatorParameter& each : controller->parameters)
        animator.parameters.push_back(each.initial);
    }

    for (std::size_t i = 0; i < controller->parameters.size(); ++i)
      if (animationName(controller->parameters[i].name) == parameter)
        found = static_cast<uint16_t>(i);
  }

  if (found != kNoAnimationIndex)
    return found;

  const std::pair<const void*, uint32_t> key{controller, parameter.value};

  if (std::find(m_warned.begin(), m_warned.end(), key) == m_warned.end())
  {
    m_warned.push_back(key);
    LOG_WARN("Animator controller '" +
             (controller ? controller->assetName() : std::string("(none)")) +
             "' has no parameter with hash " + std::to_string(parameter.value));
  }

  return kNoAnimationIndex;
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
  const AnimatorGraph* graph = binding.graph.get();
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

  if (!set || !graph)
    return;

  // The base layer over the rest pose, then each over what's below it.
  blendLayer(binding,
             *set,
             *graph,
             animator.playback,
             animator.parameters,
             1.0f,
             nullptr);

  for (std::size_t layer = 1;
       layer < graph->layers.size() && layer <= animator.layerPlayback.size();
       ++layer)
  {
    const std::size_t at = (layer - 1) * count;

    if (at + count <= binding.layerMasks.size())
      blendLayer(binding,
                 *set,
                 *graph,
                 animator.layerPlayback[layer - 1],
                 animator.parameters,
                 graph->layers[layer].weight,
                 binding.layerMasks.data() + at);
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

  if (binding.stale || animator.source != binding.sourceSeen ||
      animator.controller.get() != binding.controllerSeen)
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
