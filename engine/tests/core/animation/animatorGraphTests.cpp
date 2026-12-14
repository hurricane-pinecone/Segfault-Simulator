#include "../../testHarness.h"
#include "engine/core/animation/animation.h"
#include "engine/core/animation/animationName.h"
#include "engine/core/animation/animatorController.h"
#include "engine/core/animation/animatorGraph.h"

#include <cstdint>
#include <string>
#include <vector>

using namespace sfs;

namespace
{

using Names = std::vector<std::string>;

AnimationClip clip(std::string name,
                   float duration,
                   std::vector<std::pair<float, std::string>> markers = {})
{
  AnimationClip made;
  made.name = std::move(name);
  made.duration = duration;

  for (auto& [time, marker] : markers)
    made.markers.push_back({time, animationName(marker), marker});

  return made;
}

AnimationSet clips()
{
  AnimationSet set;
  set.clips.push_back(clip("idle", 2.0f));
  set.clips.push_back(clip("walk", 1.0f, {{0.25f, "footL"}, {0.75f, "footR"}}));
  set.clips.push_back(clip("attack", 1.0f, {{0.0f, "start"}, {0.5f, "hit"}}));
  set.clips.push_back(clip("die", 1.0f));
  return set;
}

AnimatorCondition
condition(std::string parameter, ConditionTest test, float value = 0.0f)
{
  return {std::move(parameter), test, value};
}

// speed (Float), attacking (Bool), dead (Bool), jump (Trigger); Locomotion
// blends idle (0) and walk (2) by speed; Attack while attacking; Die from
// any state on dead; Jump from any state on jump, back at its end.
AnimatorController controller()
{
  AnimatorController made;
  made.parameters = {{"speed", AnimatorParameterType::Float, 0.0f},
                     {"attacking", AnimatorParameterType::Bool, 0.0f},
                     {"dead", AnimatorParameterType::Bool, 0.0f},
                     {"jump", AnimatorParameterType::Trigger, 0.0f}};
  AnimatorState locomotion;
  locomotion.name = "Locomotion";
  locomotion.blend = {{2.0f, "walk"}, {0.0f, "idle"}};
  locomotion.blendParameter = "speed";
  AnimatorState attack;
  attack.name = "Attack";
  attack.clip = "attack";
  AnimatorState die;
  die.name = "Die";
  die.clip = "die";
  die.loop = false;
  AnimatorState jump;
  jump.name = "Jump";
  jump.clip = "die";
  jump.loop = false;
  made.states = {locomotion, attack, die, jump};
  AnimatorTransition toAttack;
  toAttack.from = "Locomotion";
  toAttack.to = "Attack";
  toAttack.conditions = {condition("attacking", ConditionTest::IsTrue)};
  AnimatorTransition back;
  back.from = "Attack";
  back.to = "Locomotion";
  back.conditions = {condition("attacking", ConditionTest::IsFalse)};
  AnimatorTransition toDie;
  toDie.to = "Die";
  toDie.conditions = {condition("dead", ConditionTest::IsTrue)};
  AnimatorTransition toJump;
  toJump.to = "Jump";
  toJump.conditions = {condition("jump", ConditionTest::Triggered)};
  AnimatorTransition landed;
  landed.from = "Jump";
  landed.to = "Locomotion";
  landed.exitTime = 1.0f;
  made.transitions = {toAttack, back, toDie, toJump, landed};
  return made;
}

// controller() with an "Upper Body" layer over the arms (and what's below
// them): None (no clip), and Swing (attack) while attacking.
AnimatorController layered()
{
  AnimatorController made = controller();
  AnimatorLayer upper;
  upper.name = "Upper Body";
  upper.joints = {"ArmL", "ArmR"};
  upper.weight = 0.75f;
  AnimatorState none;
  none.name = "None";
  AnimatorState swing;
  swing.name = "Swing";
  swing.clip = "attack";
  AnimatorState die;
  die.name = "Die";
  upper.states = {none, swing, die};
  AnimatorTransition toSwing;
  toSwing.from = "None";
  toSwing.to = "Swing";
  toSwing.conditions = {condition("attacking", ConditionTest::IsTrue)};
  AnimatorTransition back;
  back.from = "Swing";
  back.to = "None";
  back.conditions = {condition("attacking", ConditionTest::IsFalse)};
  AnimatorTransition toDie;
  toDie.to = "Die";
  toDie.conditions = {condition("dead", ConditionTest::IsTrue)};
  upper.transitions = {toSwing, back, toDie};
  made.layers = {upper};
  return made;
}

std::vector<float> initial(const AnimatorGraph& graph)
{
  std::vector<float> values;

  for (const AnimatorGraph::Parameter& parameter : graph.parameters)
    values.push_back(parameter.initial);

  return values;
}

// The markers a move passes, by name.
std::vector<std::string> passed(const AnimationClip& clip,
                                float from,
                                float seconds,
                                bool loop,
                                bool fromStart = false)
{
  std::vector<std::string> names;
  forEachMarkerPassed(clip,
                      from,
                      seconds,
                      loop,
                      fromStart,
                      [&names](const ClipMarker& marker)
                      { names.push_back(marker.name); });
  return names;
}

} // namespace

int main()
{
  TEST("a name's hash should be the same at compile time and run time")
  {
    constexpr AnimationName SPEED = animationName("speed");
    const std::string text = "speed";
    CHECK(SPEED == animationName(text));
    CHECK(!animationName(""));
    CHECK(animationName("speed") != animationName("Speed"));
  }

  TEST("clips alone should each be a motion, with no transitions")
  {
    const AnimationSet set = clips();
    const AnimatorGraph graph = compileAnimatorGraph(set, nullptr);
    CHECK(!graph.controlled);
    CHECK(graph.motions.size() == 4u);
    CHECK(graph.findMotion("walk") == 1u);
    CHECK(graph.motions[1].clip == 1u);
    CHECK(graph.transitions.empty());
  }

  TEST("a controller should compile with states, transitions and blends")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    CHECK(graph.controlled);
    CHECK(graph.motions.size() == 4u);
    CHECK(graph.parameters.size() == 4u);
    // The from-any ones first: Die and Jump.
    CHECK(graph.layers[0].anyCount == 2u);
    CHECK(graph.transitions.size() == 5u);
    const AnimatorGraph::Motion& locomotion = graph.motions[0];
    CHECK(locomotion.blendCount == 2u);
    // Sorted by where each plays alone.
    CHECK(graph.blendClips[locomotion.blendFirst].clip == 0u);
    CHECK(graph.blendClips[locomotion.blendFirst + 1].clip == 1u);
    CHECK(locomotion.transitionCount == 1u);
  }

  TEST("a controller whose names collide should be refused for its clips")
  {
    const AnimationSet set = clips();
    AnimatorController source = controller();
    source.states[1].name = "Locomotion";
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    CHECK(!graph.controlled);
    CHECK(graph.motions.size() == set.clips.size());
  }

  TEST("an edited controller should have another fingerprint")
  {
    AnimatorController source = controller();
    const uint64_t before = fingerprintOf(source);
    CHECK(before == fingerprintOf(controller()));
    source.transitions[0].fade = 0.5f;
    CHECK(fingerprintOf(source) != before);
  }

  TEST("transitions should be taken when their conditions hold, any-state "
       "first")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    std::vector<float> values = initial(graph);
    AnimationPlayback playback;
    playback.play(graph.layers[0].entry);
    CHECK(chooseTransition(graph, 0, *playback.current(), true, values) ==
          kNoAnimationIndex);
    values[1] = 1.0f; // attacking
    uint16_t taken =
        chooseTransition(graph, 0, *playback.current(), true, values);
    CHECK(taken != kNoAnimationIndex);
    takeTransition(graph, taken, playback, values);
    CHECK(playback.current()->motion == graph.findMotion("Attack"));
    // Dead and attacking: the any-state transition comes first.
    values[2] = 1.0f;
    taken = chooseTransition(graph, 0, *playback.current(), true, values);
    takeTransition(graph, taken, playback, values);
    CHECK(playback.current()->motion == graph.findMotion("Die"));
    // Into the state playing, an any-state one is skipped.
    CHECK(chooseTransition(graph, 0, *playback.current(), false, values) ==
          kNoAnimationIndex);
  }

  TEST("a trigger should be used up by the transition it takes")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    std::vector<float> values = initial(graph);
    AnimationPlayback playback;
    playback.play(graph.layers[0].entry);
    values[3] = 1.0f;
    const uint16_t taken =
        chooseTransition(graph, 0, *playback.current(), true, values);
    takeTransition(graph, taken, playback, values);
    CHECK(playback.current()->motion == graph.findMotion("Jump"));
    CHECK(values[3] == 0.0f);
  }

  TEST("an exit time should hold a transition until enough has played")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    const std::vector<float> values = initial(graph);
    AnimationPlayback::Layer layer;
    layer.motion = graph.findMotion("Jump");
    layer.time = 0.9f;
    CHECK(chooseTransition(graph, 0, layer, false, values) ==
          kNoAnimationIndex);
    layer.time = 1.0f;
    const uint16_t taken = chooseTransition(graph, 0, layer, false, values);
    CHECK(taken != kNoAnimationIndex);
    CHECK(graph.transitions[taken].to == graph.findMotion("Locomotion"));

    // Below 1 in a looping state: in each pass; at 1 or more: passes in all.
    AnimatorGraph::Transition transition = graph.transitions[taken];
    transition.exitTime = 0.5f;
    AnimationPlayback::Layer looping;
    looping.time = 0.6f;
    looping.loops = 3;
    CHECK(transitionHolds(graph, transition, looping, true, values));
    looping.time = 0.4f;
    CHECK(!transitionHolds(graph, transition, looping, true, values));
    transition.exitTime = 2.5f;
    CHECK(transitionHolds(graph, transition, looping, true, values));
  }

  TEST("a transition during a fade should fade from the pose as it is")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    std::vector<float> values = initial(graph);
    AnimationPlayback playback;
    playback.play(graph.layers[0].entry);
    values[1] = 1.0f;
    takeTransition(
        graph,
        chooseTransition(graph, 0, *playback.current(), true, values),
        playback,
        values);
    playback.fade(0.1f);
    values[2] = 1.0f;
    takeTransition(
        graph,
        chooseTransition(graph, 0, *playback.current(), true, values),
        playback,
        values);
    float total = 0.0f;

    for (const AnimationPlayback::Layer& layer : playback.layers())
      total += layer.weight;

    CHECK(playback.layers().size() == 3u);
    CHECK(testing::approx(total, 1.0f));
  }

  TEST("a blend space should weigh its clips at, between and beyond points")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    std::vector<float> values = initial(graph);
    const AnimatorGraph::Motion& locomotion = graph.motions[0];
    values[0] = -1.0f;
    MotionMix mix = mixOf(graph, locomotion, values);
    CHECK(mix.count == 1u);
    CHECK(mix.clips[0] == 0u);
    values[0] = 0.5f;
    mix = mixOf(graph, locomotion, values);
    CHECK(mix.count == 2u);
    CHECK(testing::approx(mix.weights[0], 0.75f));
    CHECK(testing::approx(mix.weights[1], 0.25f));
    CHECK(mix.leading() == 0u);
    // Its length is its clips', weighted: idle 2 s, walk 1 s.
    CHECK(testing::approx(lengthOf(set, mix), 1.75f));
    values[0] = 5.0f;
    mix = mixOf(graph, locomotion, values);
    CHECK(mix.count == 1u);
    CHECK(mix.clips[0] == 1u);
  }

  TEST("a blend space's clips should stay in step")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    std::vector<float> values = initial(graph);
    values[0] = 1.0f; // half idle (2 s), half walk (1 s): 1.5 s long
    AnimationPlayback::Layer layer;
    advanceLayer(graph, set, layer, 0.75f, true, values);
    // Half of the motion: each clip half through itself.
    CHECK(testing::approx(layer.time, 0.5f));
  }

  TEST("a state's speed and its speed parameter should scale its pace")
  {
    const AnimationSet set = clips();
    AnimatorController source = controller();
    source.parameters.push_back({"pace", AnimatorParameterType::Float, 2.0f});
    source.states[1].speed = 0.5f;
    source.states[1].speedParameter = "pace";
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    const std::vector<float> values = initial(graph);
    AnimationPlayback::Layer layer;
    layer.motion = graph.findMotion("Attack");
    advanceLayer(graph, set, layer, 0.25f, true, values);
    CHECK(testing::approx(layer.time, 0.25f));
  }

  TEST("markers should be passed once each, in order")
  {
    const AnimationClip walk = clips().clips[1];
    CHECK(passed(walk, 0.0f, 0.2f, true).empty());
    CHECK((passed(walk, 0.2f, 0.1f, true) == Names{"footL"}));
    CHECK((passed(walk, 0.1f, 0.8f, true) == Names{"footL", "footR"}));
    // A marker just passed isn't passed again from where it is.
    CHECK(passed(walk, 0.25f, 0.1f, true).empty());
  }

  TEST("markers should be passed across a loop's wrap, and on long steps")
  {
    const AnimationClip walk = clips().clips[1];
    CHECK((passed(walk, 0.7f, 0.6f, true) == Names{"footR", "footL"}));
    CHECK((passed(walk, 0.0f, 2.0f, true) ==
           Names{"footL", "footR", "footL", "footR"}));
    // Without a loop it stops at its end.
    CHECK((passed(walk, 0.7f, 0.6f, false) == Names{"footR"}));
  }

  TEST("markers should be passed going backwards")
  {
    const AnimationClip walk = clips().clips[1];
    CHECK((passed(walk, 0.9f, -0.7f, true) == Names{"footR", "footL"}));
    CHECK((passed(walk, 0.1f, -0.4f, true) == Names{"footR"}));
  }

  TEST("a marker at 0 should be passed only from a start")
  {
    const AnimationClip attack = clips().clips[2];
    CHECK((passed(attack, 0.0f, 0.1f, false, true) == Names{"start"}));
    CHECK(passed(attack, 0.0f, 0.1f, false, false).empty());
    // A looping clip comes round to its start.
    CHECK((passed(attack, 0.9f, 0.2f, true) == Names{"start"}));
  }

  TEST("no time passing should pass no marker")
  {
    const AnimationClip attack = clips().clips[2];
    CHECK(passed(attack, 0.5f, 0.0f, true, true).empty());
  }

  TEST("a layer should report markers from its blend's leading clip only")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    std::vector<float> values = initial(graph);
    std::vector<std::string> names;
    const auto reached = [&names](const ClipMarker& marker)
    { names.push_back(marker.name); };
    AnimationPlayback::Layer layer;
    layer.fresh = false;

    // Mostly idle (no markers): walk's feet don't count.
    values[0] = 0.5f;
    advanceLayer(graph, set, layer, 1.75f, true, values, &reached);
    CHECK(names.empty());

    // Mostly walk: its feet do.
    values[0] = 1.5f;
    layer.time = 0.0f;
    advanceLayer(graph, set, layer, 0.5f, true, values, &reached);
    CHECK((names == Names{"footL"}));
  }

  TEST("a held layer should stay fresh, so a marker at its start still comes")
  {
    const AnimationSet set = clips();
    const AnimatorController source = controller();
    const AnimatorGraph graph = compileAnimatorGraph(set, &source);
    const std::vector<float> values = initial(graph);
    std::vector<std::string> names;
    const auto reached = [&names](const ClipMarker& marker)
    { names.push_back(marker.name); };
    AnimationPlayback::Layer layer;
    layer.motion = graph.findMotion("Attack");
    advanceLayer(graph, set, layer, 0.0f, true, values, &reached);
    CHECK(layer.fresh);
    advanceLayer(graph, set, layer, 0.6f, true, values, &reached);
    CHECK((names == Names{"start", "hit"}));
    CHECK(!layer.fresh);
  }

  TEST("a layer should compile into its own range, after the base")
  {
    const AnimatorController source = layered();
    const AnimatorGraph graph = compileAnimatorGraph(clips(), &source);
    CHECK(graph.layers.size() == 2u);
    const AnimatorGraph::Layer& upper = graph.layers[1];
    CHECK(graph.layers[0].motionFirst == 0u);
    CHECK(graph.layers[0].motionCount == 4u);
    CHECK(upper.motionFirst == 4u);
    CHECK(upper.motionCount == 3u);
    CHECK(upper.entry == 4u);
    CHECK(upper.name == "Upper Body");
    CHECK((upper.joints == Names{"ArmL", "ArmR"}));
    CHECK(upper.weight == 0.75f);
    CHECK(upper.anyCount == 1u);
    CHECK(graph.motions[upper.motionFirst].clip == kNoAnimationIndex);
  }

  TEST("a state's name should be found in its own layer only")
  {
    const AnimatorController source = layered();
    const AnimatorGraph graph = compileAnimatorGraph(clips(), &source);
    CHECK(graph.findMotion("Die") == 2u);
    CHECK(graph.findMotion("Die", 1) == 6u);
    CHECK(graph.findMotion("Swing") == kNoAnimationIndex);
    CHECK(graph.findMotion(animationName("Swing"), 1) == 5u);
    CHECK(graph.findMotion("Swing", 2) == kNoAnimationIndex);
  }

  TEST("each layer should take its own transitions, on the same parameters")
  {
    const AnimatorController source = layered();
    const AnimatorGraph graph = compileAnimatorGraph(clips(), &source);
    std::vector<float> values = initial(graph);
    AnimationPlayback base;
    AnimationPlayback upper;
    base.play(graph.layers[0].entry);
    upper.play(graph.layers[1].entry);
    values[1] = 1.0f; // attacking
    const uint16_t baseTaken =
        chooseTransition(graph, 0, *base.current(), true, values);
    const uint16_t upperTaken =
        chooseTransition(graph, 1, *upper.current(), true, values);
    CHECK(graph.transitions[baseTaken].to == graph.findMotion("Attack"));
    CHECK(graph.transitions[upperTaken].to == graph.findMotion("Swing", 1));
    takeTransition(graph, upperTaken, upper, values);
    values[2] = 1.0f; // dead: each layer's own from-any transition
    CHECK(graph
              .transitions[chooseTransition(
                  graph, 1, *upper.current(), true, values)]
              .to == graph.findMotion("Die", 1));
    CHECK(graph
              .transitions[chooseTransition(
                  graph, 0, *base.current(), true, values)]
              .to == graph.findMotion("Die"));
  }

  TEST("a layer whose states collide should be left out, the rest kept")
  {
    AnimatorController source = layered();
    source.layers[0].states[2].name = "None";
    const AnimatorGraph graph = compileAnimatorGraph(clips(), &source);
    CHECK(graph.controlled);
    CHECK(graph.layers.size() == 1u);
    CHECK(graph.motions.size() == 4u);
  }

  TEST("a clip set alone should be one layer of every clip")
  {
    const AnimatorGraph graph = compileAnimatorGraph(clips(), nullptr);
    CHECK(graph.layers.size() == 1u);
    CHECK(graph.layers[0].motionCount == 4u);
    CHECK(graph.layers[0].joints.empty());
  }

  TEST("a layer's edit should change the fingerprint")
  {
    AnimatorController source = layered();
    const uint64_t before = fingerprintOf(source);
    source.layers[0].joints.push_back("Head");
    CHECK(fingerprintOf(source) != before);
    source = layered();
    source.layers[0].weight = 0.5f;
    CHECK(fingerprintOf(source) != before);
    source = layered();
    source.states[0].position = {40.0f, 10.0f};
    CHECK(fingerprintOf(source) == before);
  }

  return testing::report("animatorGraphTests");
}
