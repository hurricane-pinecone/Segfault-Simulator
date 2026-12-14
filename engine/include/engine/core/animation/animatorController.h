#pragma once

#include "engine/core/assets/scriptableObject.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace sfs
{

/** What kind of value an animator controller's parameter holds. */
enum class [[sfs::reflect]] AnimatorParameterType : uint8_t
{
  /** A number (a speed, a direction). */
  Float,
  /** On or off (attacking, dead). */
  Bool,
  /** On until a transition uses it, then off again (a jump, a hit). */
  Trigger,
};

/** A value game code sets on an animator, which its transitions test. */
struct [[sfs::reflect]] AnimatorParameter
{
  /** Its name, as game code and conditions give it. */
  std::string name;
  /** What it holds. */
  AnimatorParameterType type = AnimatorParameterType::Float;
  /** What it starts at (a Bool's or a Trigger's: 0 or 1). */
  float initial = 0.0f;
};

/** How a condition tests its parameter. */
enum class [[sfs::reflect]] ConditionTest : uint8_t
{
  /** Above the condition's value. */
  Greater,
  /** Below the condition's value. */
  Less,
  /** A Bool that's on. */
  IsTrue,
  /** A Bool that's off. */
  IsFalse,
  /** A Trigger that's set (the transition uses it up). */
  Triggered,
};

/** One test a transition needs to hold. */
struct [[sfs::reflect]] AnimatorCondition
{
  /** The parameter it tests, by name. */
  std::string parameter;
  /** How it tests it. */
  ConditionTest test = ConditionTest::IsTrue;
  /** What Greater and Less compare with. */
  float value = 0.0f;
};

/** One clip of a blend space, and where on its parameter it plays alone. */
struct [[sfs::reflect]] BlendPoint
{
  /** The parameter's value where this clip plays alone. */
  float at = 0.0f;
  /** The clip, by name. */
  std::string clip;
};

/**
 * A state of an animator controller: a clip, or a 1D blend space (clips
 * blended by one parameter, in step), with how it plays.
 */
struct [[sfs::reflect]] AnimatorState
{
  /** Its clips when it's a blend space (empty: it plays `clip`). */
  std::vector<BlendPoint> blend;
  /** The Float parameter a blend space blends by. */
  std::string blendParameter;
  /** The clip it plays, by name (unless it's a blend space). */
  std::string clip;
  /** Whether it starts again at its end (else it holds its last pose). */
  bool loop = true;
  /** Its name, as transitions and game code give it. */
  std::string name;
  /** Where the editor's state graph draws it. */
  [[sfs::hide]] glm::vec2 position{0.0f};
  /** How fast it plays (1 as made). */
  [[sfs::range(-3, 3)]] float speed = 1.0f;
  /** A Float parameter its speed is multiplied by (empty: none). */
  std::string speedParameter;
};

/** A way from one state to another, and when it's taken. */
struct [[sfs::reflect]] AnimatorTransition
{
  /**
   * Whether a transition from any state may start again when its state is
   * already playing (otherwise it's skipped then).
   */
  bool canInterrupt = false;
  /** What must all hold for it to be taken (none: only its exit time). */
  std::vector<AnimatorCondition> conditions;
  /**
   * When at least 0: how much of its state must have played before it's
   * taken (1: its end; below 1, in each pass of a looping state). With no
   * conditions it's taken then.
   */
  [[sfs::range(-1, 4)]] float exitTime = -1.0f;
  /** Its cross-fade, in seconds. */
  [[sfs::range(0, 2)]] float fade = 0.2f;
  /** The state it leaves, by name (empty: any state). */
  std::string from;
  /** The state it goes to, by name. */
  std::string to;
};

/**
 * An animator's state machine, as Unity's Animator Controller and Unreal's
 * animation state machines are: the parameters game code sets, the states
 * (clips and blend spaces) and the transitions between them. An
 * AnimatorComponent whose `controller` names it picks its state from its
 * parameters each update; game code sets them through the animation()
 * facility:
 *
 *   constexpr sfs::AnimationName SPEED = sfs::animationName("speed");
 *   animation().setFloat(rig, SPEED, speed);
 *
 * One asset is shared by every animator that uses it. Any-state transitions
 * are tried first, then the current state's own, each in the order written;
 * the first that holds is taken.
 */
struct AnimatorController : ScriptableObject
{
  /** The values game code sets. */
  std::vector<AnimatorParameter> parameters;
  /** Its states; the first is where it starts. */
  std::vector<AnimatorState> states;
  /** The ways between its states. */
  std::vector<AnimatorTransition> transitions;
};

} // namespace sfs
