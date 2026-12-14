#include "engine/core/animation/animatorGraph.h"

#include "engine/core/logger/logger.h"
#include "engine/core/util/hash.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace sfs
{

namespace
{

constexpr std::size_t MOST_ENTRIES = kNoAnimationIndex - 1;

uint16_t clipIndex(const AnimationSet& set, std::string_view name)
{
  for (std::size_t i = 0; i < set.clips.size(); ++i)
    if (set.clips[i].name == name)
      return static_cast<uint16_t>(i);

  return kNoAnimationIndex;
}

AnimatorGraph clipsAlone(const AnimationSet& set)
{
  AnimatorGraph graph;
  const std::size_t count = std::min(set.clips.size(), MOST_ENTRIES);
  graph.motions.reserve(count);

  for (std::size_t i = 0; i < count; ++i)
  {
    AnimatorGraph::Motion& motion = graph.motions.emplace_back();
    motion.clip = static_cast<uint16_t>(i);
    motion.id = animationName(set.clips[i].name);
    motion.name = set.clips[i].name;
  }

  AnimatorGraph::Layer& base = graph.layers.emplace_back();
  base.motionCount = static_cast<uint16_t>(count);
  return graph;
}

// Whether two of the names hash alike (logged, naming both).
bool collides(const std::vector<std::string_view>& names,
              std::string_view kind,
              std::string_view controller)
{
  for (std::size_t i = 0; i < names.size(); ++i)
    for (std::size_t j = i + 1; j < names.size(); ++j)
      if (animationName(names[i]) == animationName(names[j]))
      {
        LOG_ERROR("Animator controller '" + std::string(controller) +
                  "': " + std::string(kind) + " '" + std::string(names[i]) +
                  "' and '" + std::string(names[j]) +
                  (names[i] == names[j] ? "' are the same name"
                                        : "' have the same hash"));
        return true;
      }

  return false;
}

// The parameter a state or a condition names (logged if it has none).
uint16_t parameterOf(const AnimatorGraph& graph,
                     std::string_view title,
                     std::string_view name,
                     std::string_view use)
{
  if (name.empty())
    return kNoAnimationIndex;

  const uint16_t found = graph.findParameter(animationName(name));

  if (found == kNoAnimationIndex)
    LOG_WARN("Animator controller '" + std::string(title) +
             "': " + std::string(use) + " names no parameter '" +
             std::string(name) + "'");

  return found;
}

// Adds a layer's motions and transitions to the graph, and the layer: from
// any state first, then each state's own, in the order written. False (and
// nothing added) if its state names collide or it has no states.
bool compileLayer(AnimatorGraph& graph,
                  const AnimationSet& set,
                  std::string_view title,
                  std::string_view name,
                  const std::vector<AnimatorState>& states,
                  const std::vector<AnimatorTransition>& transitions)
{
  if (states.empty())
  {
    LOG_ERROR("Animator controller '" + std::string(title) +
              "': " + std::string(name) + " has no states");
    return false;
  }

  std::vector<std::string_view> names;
  names.reserve(states.size());

  for (const AnimatorState& state : states)
    names.push_back(state.name);

  if (collides(names, "states", title))
    return false;

  const std::size_t index = graph.layers.size();
  AnimatorGraph::Layer& layer = graph.layers.emplace_back();
  layer.name = std::string(name);
  layer.motionFirst = static_cast<uint16_t>(graph.motions.size());
  layer.motionCount = static_cast<uint16_t>(states.size());
  layer.entry = layer.motionFirst;

  for (const AnimatorState& state : states)
  {
    AnimatorGraph::Motion& motion = graph.motions.emplace_back();
    motion.id = animationName(state.name);
    motion.loop = state.loop;
    motion.name = state.name;
    motion.speed = state.speed;
    motion.speedParameter =
        parameterOf(graph, title, state.speedParameter, state.name);

    if (state.blend.empty())
    {
      motion.clip = clipIndex(set, state.clip);

      if (motion.clip == kNoAnimationIndex && !state.clip.empty())
        LOG_WARN("Animator controller '" + std::string(title) + "': state '" +
                 state.name + "' plays clip '" + state.clip +
                 "', which its model hasn't");

      continue;
    }

    motion.blendFirst = static_cast<uint16_t>(graph.blendClips.size());
    motion.blendParameter =
        parameterOf(graph, title, state.blendParameter, state.name);

    for (const BlendPoint& point : state.blend)
    {
      const uint16_t clip = clipIndex(set, point.clip);

      if (clip == kNoAnimationIndex)
      {
        LOG_WARN("Animator controller '" + std::string(title) + "': state '" +
                 state.name + "' blends clip '" + point.clip +
                 "', which its model hasn't");
        continue;
      }

      graph.blendClips.push_back({point.at, clip});
    }

    motion.blendCount =
        static_cast<uint16_t>(graph.blendClips.size() - motion.blendFirst);
    std::stable_sort(
        graph.blendClips.begin() + motion.blendFirst,
        graph.blendClips.end(),
        [](const AnimatorGraph::BlendClip& a, const AnimatorGraph::BlendClip& b)
        { return a.at < b.at; });
  }

  const auto count = static_cast<int>(layer.motionCount);

  for (int pass = -1; pass < count; ++pass)
  {
    const std::size_t first = graph.transitions.size();

    for (const AnimatorTransition& source : transitions)
    {
      const uint16_t from =
          source.from.empty()
              ? kNoAnimationIndex
              : graph.findMotion(animationName(source.from), index);

      if (pass == -1 && !source.from.empty() && from == kNoAnimationIndex)
        LOG_WARN("Animator controller '" + std::string(title) +
                 "': a transition leaves state '" + source.from + "', which " +
                 std::string(name) + " hasn't");

      if (pass == -1 ? !source.from.empty()
                     : from != static_cast<uint16_t>(layer.motionFirst + pass))
        continue;

      const uint16_t to = graph.findMotion(animationName(source.to), index);

      if (to == kNoAnimationIndex)
      {
        LOG_WARN("Animator controller '" + std::string(title) +
                 "': a transition goes to state '" + source.to + "', which " +
                 std::string(name) + " hasn't");
        continue;
      }

      AnimatorGraph::Transition& transition = graph.transitions.emplace_back();
      transition.canInterrupt = source.canInterrupt;
      transition.conditionFirst =
          static_cast<uint16_t>(graph.conditions.size());
      transition.exitTime = source.exitTime;
      transition.fade = std::max(source.fade, 0.0f);
      transition.to = to;

      for (const AnimatorCondition& condition : source.conditions)
      {
        const uint16_t parameter =
            parameterOf(graph, title, condition.parameter, "a condition");

        if (parameter != kNoAnimationIndex)
          graph.conditions.push_back(
              {parameter, condition.test, condition.value});
      }

      transition.conditionCount = static_cast<uint16_t>(
          graph.conditions.size() - transition.conditionFirst);
    }

    const auto made = static_cast<uint16_t>(graph.transitions.size() - first);

    if (pass == -1)
    {
      layer.anyFirst = static_cast<uint16_t>(first);
      layer.anyCount = made;
    }
    else
    {
      AnimatorGraph::Motion& motion =
          graph.motions[layer.motionFirst + static_cast<std::size_t>(pass)];
      motion.transitionFirst = static_cast<uint16_t>(first);
      motion.transitionCount = made;
    }
  }

  return true;
}

bool conditionHolds(const AnimatorGraph::Condition& condition,
                    std::span<const float> parameters)
{
  const float value = condition.parameter < parameters.size()
                          ? parameters[condition.parameter]
                          : 0.0f;

  switch (condition.test)
  {
  case ConditionTest::Greater:
    return value > condition.value;
  case ConditionTest::Less:
    return value < condition.value;
  case ConditionTest::IsTrue:
  case ConditionTest::Triggered:
    return value > 0.5f;
  case ConditionTest::IsFalse:
    return value <= 0.5f;
  }

  return false;
}

} // namespace

uint16_t AnimatorGraph::findMotion(std::string_view name,
                                   std::size_t layer) const
{
  if (layer >= layers.size())
    return kNoAnimationIndex;

  const Layer& in = layers[layer];

  for (std::size_t i = in.motionFirst; i < in.motionFirst + in.motionCount; ++i)
    if (motions[i].name == name)
      return static_cast<uint16_t>(i);

  return kNoAnimationIndex;
}

uint16_t AnimatorGraph::findMotion(AnimationName id, std::size_t layer) const
{
  if (layer >= layers.size())
    return kNoAnimationIndex;

  const Layer& in = layers[layer];

  for (std::size_t i = in.motionFirst; i < in.motionFirst + in.motionCount; ++i)
    if (motions[i].id == id)
      return static_cast<uint16_t>(i);

  return kNoAnimationIndex;
}

uint16_t AnimatorGraph::findParameter(AnimationName id) const
{
  for (std::size_t i = 0; i < parameters.size(); ++i)
    if (parameters[i].id == id)
      return static_cast<uint16_t>(i);

  return kNoAnimationIndex;
}

uint16_t MotionMix::leading() const
{
  if (count == 0)
    return kNoAnimationIndex;

  return count > 1 && weights[1] > weights[0] ? clips[1] : clips[0];
}

AnimatorGraph compileAnimatorGraph(const AnimationSet& set,
                                   const AnimatorController* controller)
{
  if (!controller)
    return clipsAlone(set);

  const std::string_view title = controller->assetName();
  const auto refuse = [&set]() { return clipsAlone(set); };
  std::size_t states = controller->states.size();
  std::size_t transitions = controller->transitions.size();

  for (const AnimatorLayer& layer : controller->layers)
  {
    states += layer.states.size();
    transitions += layer.transitions.size();
  }

  if (states > MOST_ENTRIES || transitions > MOST_ENTRIES ||
      controller->parameters.size() > MOST_ENTRIES ||
      controller->layers.size() + 1 > MOST_ENTRIES)
  {
    LOG_ERROR("Animator controller '" + std::string(title) + "' is too big");
    return refuse();
  }

  std::vector<std::string_view> names;
  names.reserve(controller->parameters.size());

  for (const AnimatorParameter& parameter : controller->parameters)
    names.push_back(parameter.name);

  if (collides(names, "parameters", title))
    return refuse();

  AnimatorGraph graph;
  graph.controlled = true;
  graph.parameters.reserve(controller->parameters.size());

  for (const AnimatorParameter& source : controller->parameters)
    graph.parameters.push_back(
        {animationName(source.name), source.initial, source.name, source.type});

  graph.layers.reserve(controller->layers.size() + 1);
  graph.motions.reserve(states);
  graph.transitions.reserve(transitions);

  if (!compileLayer(graph,
                    set,
                    title,
                    "Base Layer",
                    controller->states,
                    controller->transitions))
    return refuse();

  // A layer over it that can't be compiled is left out, the rest kept.
  for (const AnimatorLayer& layer : controller->layers)
    if (!compileLayer(
            graph, set, title, layer.name, layer.states, layer.transitions))
      LOG_ERROR("Animator controller '" + std::string(title) + "': layer '" +
                layer.name + "' is left out");
    else
    {
      graph.layers.back().joints = layer.joints;
      graph.layers.back().weight = std::clamp(layer.weight, 0.0f, 1.0f);
    }

  return graph;
}

uint64_t fingerprintOf(const AnimatorController& controller)
{
  uint64_t hash = kFnv1a64Offset;
  const auto number = [&hash](float value)
  {
    hash = fnv1a64(
        std::string_view(reinterpret_cast<const char*>(&value), sizeof(value)),
        hash);
  };
  const auto text = [&hash](std::string_view value)
  {
    hash = fnv1a64(value, hash);
    hash = fnv1a64(std::string_view("\0", 1), hash);
  };

  for (const AnimatorParameter& parameter : controller.parameters)
  {
    text(parameter.name);
    number(static_cast<float>(parameter.type));
    number(parameter.initial);
  }

  number(-1.0f);

  const auto layer = [&](const std::vector<AnimatorState>& states,
                         const std::vector<AnimatorTransition>& transitions)
  {
    for (const AnimatorState& state : states)
    {
      text(state.name);
      text(state.clip);
      text(state.blendParameter);
      text(state.speedParameter);
      number(state.loop ? 1.0f : 0.0f);
      number(state.speed);

      for (const BlendPoint& point : state.blend)
      {
        text(point.clip);
        number(point.at);
      }

      number(-2.0f);
    }

    for (const AnimatorTransition& transition : transitions)
    {
      text(transition.from);
      text(transition.to);
      number(transition.fade);
      number(transition.exitTime);
      number(transition.canInterrupt ? 1.0f : 0.0f);

      for (const AnimatorCondition& condition : transition.conditions)
      {
        text(condition.parameter);
        number(static_cast<float>(condition.test));
        number(condition.value);
      }

      number(-3.0f);
    }
  };

  layer(controller.states, controller.transitions);

  for (const AnimatorLayer& over : controller.layers)
  {
    number(-4.0f);
    text(over.name);
    number(over.weight);

    for (const std::string& joint : over.joints)
      text(joint);

    number(-5.0f);
    layer(over.states, over.transitions);
  }

  return hash;
}

void advanceLayer(const AnimatorGraph& graph,
                  const AnimationSet& set,
                  AnimationPlayback::Layer& layer,
                  float seconds,
                  bool loop,
                  std::span<const float> parameters)
{
  using Ignore = void (*)(const ClipMarker&);
  advanceLayer(graph,
               set,
               layer,
               seconds,
               loop,
               parameters,
               static_cast<Ignore*>(nullptr));
}

uint16_t chooseTransition(const AnimatorGraph& graph,
                          std::size_t layer,
                          const AnimationPlayback::Layer& playing,
                          bool loop,
                          std::span<const float> parameters)
{
  if (layer >= graph.layers.size())
    return kNoAnimationIndex;

  const AnimatorGraph::Layer& in = graph.layers[layer];

  for (uint16_t i = in.anyFirst; i < in.anyFirst + in.anyCount; ++i)
  {
    const AnimatorGraph::Transition& transition = graph.transitions[i];

    if (transition.to == playing.motion && !transition.canInterrupt)
      continue;

    if (transitionHolds(graph, transition, playing, loop, parameters))
      return i;
  }

  if (playing.motion >= graph.motions.size())
    return kNoAnimationIndex;

  const AnimatorGraph::Motion& motion = graph.motions[playing.motion];

  for (uint16_t i = motion.transitionFirst;
       i < motion.transitionFirst + motion.transitionCount;
       ++i)
    if (transitionHolds(graph, graph.transitions[i], playing, loop, parameters))
      return i;

  return kNoAnimationIndex;
}

float lengthOf(const AnimationSet& set, const MotionMix& mix)
{
  float length = 0.0f;

  for (uint8_t i = 0; i < mix.count; ++i)
    if (mix.clips[i] < set.clips.size())
      length += set.clips[mix.clips[i]].duration * mix.weights[i];

  return length;
}

MotionMix mixOf(const AnimatorGraph& graph,
                const AnimatorGraph::Motion& motion,
                std::span<const float> parameters)
{
  MotionMix mix;

  if (motion.blendCount == 0)
  {
    if (motion.clip != kNoAnimationIndex)
    {
      mix.count = 1;
      mix.clips[0] = motion.clip;
      mix.weights[0] = 1.0f;
    }

    return mix;
  }

  const std::span<const AnimatorGraph::BlendClip> points(
      graph.blendClips.data() + motion.blendFirst, motion.blendCount);
  const float value = motion.blendParameter < parameters.size()
                          ? parameters[motion.blendParameter]
                          : 0.0f;
  mix.count = 1;
  mix.weights[0] = 1.0f;

  if (value <= points.front().at)
  {
    mix.clips[0] = points.front().clip;
    return mix;
  }

  if (value >= points.back().at)
  {
    mix.clips[0] = points.back().clip;
    return mix;
  }

  std::size_t upper = 1;

  while (upper + 1 < points.size() && points[upper].at < value)
    ++upper;

  const AnimatorGraph::BlendClip& below = points[upper - 1];
  const AnimatorGraph::BlendClip& above = points[upper];
  const float span = above.at - below.at;
  const float along = span > 0.0f ? (value - below.at) / span : 1.0f;
  mix.count = 2;
  mix.clips = {below.clip, above.clip};
  mix.weights = {1.0f - along, along};
  return mix;
}

void moveLayerTime(AnimationPlayback::Layer& layer, float share, bool loop)
{
  const float time = layer.time + share;

  if (!loop)
  {
    layer.time = std::clamp(time, 0.0f, 1.0f);
    return;
  }

  const float rounds = std::floor(time);
  layer.loops += static_cast<int32_t>(rounds);
  layer.time = time - rounds;

  // Rounding can leave it on 1 exactly: that's the next round's start.
  if (layer.time >= 1.0f)
  {
    layer.time = 0.0f;
    ++layer.loops;
  }
}

float speedOf(const AnimatorGraph::Motion& motion,
              std::span<const float> parameters)
{
  return motion.speedParameter < parameters.size()
             ? motion.speed * parameters[motion.speedParameter]
             : motion.speed;
}

void takeTransition(const AnimatorGraph& graph,
                    uint16_t transition,
                    AnimationPlayback& playback,
                    std::span<float> parameters)
{
  if (transition >= graph.transitions.size())
    return;

  const AnimatorGraph::Transition& taken = graph.transitions[transition];

  for (uint16_t i = taken.conditionFirst;
       i < taken.conditionFirst + taken.conditionCount;
       ++i)
  {
    const AnimatorGraph::Condition& condition = graph.conditions[i];

    if (condition.parameter < parameters.size() &&
        graph.parameters[condition.parameter].type ==
            AnimatorParameterType::Trigger)
      parameters[condition.parameter] = 0.0f;
  }

  const AnimationPlayback::Layer* playing = playback.current();
  const bool again = playing && playing->motion == taken.to;
  playback.play(taken.to, taken.fade, 0.0f, again);
}

bool transitionHolds(const AnimatorGraph& graph,
                     const AnimatorGraph::Transition& transition,
                     const AnimationPlayback::Layer& playing,
                     bool loop,
                     std::span<const float> parameters)
{
  if (transition.exitTime >= 0.0f)
  {
    const float played =
        loop && transition.exitTime < 1.0f
            ? playing.time
            : static_cast<float>(loop ? playing.loops : 0) + playing.time;

    if (played < transition.exitTime)
      return false;
  }

  for (uint16_t i = transition.conditionFirst;
       i < transition.conditionFirst + transition.conditionCount;
       ++i)
    if (!conditionHolds(graph.conditions[i], parameters))
      return false;

  return transition.exitTime >= 0.0f || transition.conditionCount > 0;
}

} // namespace sfs
