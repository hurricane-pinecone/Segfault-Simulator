#pragma once

#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/rig.h"
#include "engine/runtime/navigation/vehicle/vehiclePath.h"
#include "searchScratch.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/**
 * THE shots of the vehicle planner (hybridAStar.cpp, routedSearch.cpp).
 * Internal to the vehicle planner.
 */
namespace sfs::nav::vehicle
{

/**
 * THE analytic shot (Dolgov et al.'s analytic expansion, on Nav2 Smac's
 * terms), the one every shot and curve of a plan is: the cheapest few
 * continuous-curvature Dubins or Reeds-Shepp words from a pose to a goal at
 * each steering level (Steering, at full, half and quarter lock), walked by
 * THE check with the trailer swung on its hitch, the clear one cheapest by
 * its walk taken. As THE search cost prices a bend dearer the tighter it is,
 * the gentlest word that keeps clear wins unless it is much longer, and full
 * lock is taken only where the gentler words touch. A
 * word longer than Tunables::shotBound times the shortest way between its
 * ends (the closed-form Reeds-Shepp or Dubins length) is never taken: it is a
 * loop standing in for a short way the steering can't lay. A goal hemmed in
 * is also tried from its lined-up pose, straight in. A shot may be held to
 * one gear, as the leg a goal is backed into from its back-in pose is.
 *
 * Its steering levels and word lists are the plan's scratch's, laid once a
 * plan, so a shot allocates nothing once the lists have grown.
 */
class Shots
{
public:
  /**
   * Shots for a plan, its steering levels laid into the scratch unless they
   * are already.
   * @param rig the plan's rig; kept by reference
   * @param scratch the plan's scratch; kept by reference
   */
  Shots(const RigCheck& rig, SearchScratch& scratch);

  /**
   * Where a goal is best lined up for: the start of its longest straight in
   * that's clear.
   * @param goal the goal
   * @param linedIn the goal's straight-in flags (shoot())
   * @return the pose; none when no straight in is clear
   */
  std::optional<Pose2> approach(const Goal& goal, int8_t* linedIn);

  /**
   * Metres a shot from a search's node may reach, and any shoot() may back:
   * five turning radii, or Tunables::shotReach when that's more.
   * @return the metres
   */
  float nodeReach() const;

  /**
   * The shot from where a walk stands to a goal: of the cheapest few words
   * at each steering level that arrive as the goal asks, no longer than
   * `reach` and within the bound, the clear one whose walk costs least
   * (pick()); else, near a goal, its lined-up approach. None backs further
   * than nodeReach(): a long way back is the search's to find, as it weighs it
   * against backing out and driving ahead.
   * @param from the walk where the shot starts, carried on by it
   * @param at where it starts
   * @param goal the goal
   * @param reach metres a word may be at most; infinite for any
   * @param linedIn the goal's two flags of whether each of its straight ins
   *   (lineUp()) is clear, 0 until walked, 1 clear, -1 not, kept by the
   *   caller across shots at that goal; null to try no lined-up approach
   * @param out given the word found
   * @param end given the walk at its end
   * @return true when a word is clear and arrives as asked
   */
  bool shoot(const RigCheck::Walk& from,
             Pose2 at,
             const Goal& goal,
             float reach,
             int8_t* linedIn,
             std::vector<Segment>& out,
             RigCheck::Walk& end);

  /**
   * The shot from where a walk stands to a goal in one gear all the way: of
   * the cheapest few words in that gear at each steering level that arrive
   * as the goal asks and within the bound, the clear one whose walk costs
   * least (pick()).
   * @param from the walk where the shot starts, carried on by it
   * @param at where it starts
   * @param goal the goal
   * @param gear 1 forward, -1 backing
   * @param out given the word found
   * @param end given the walk at its end
   * @return true when a word is clear and arrives as asked
   */
  bool shootIn(const RigCheck::Walk& from,
               Pose2 at,
               const Goal& goal,
               int gear,
               std::vector<Segment>& out,
               RigCheck::Walk& end);

  /**
   * How many words it has walked.
   * @return the count
   */
  inline uint32_t walked() const { return m_walked; }

  /**
   * The steering levels the words are laid at, tightest first: their
   * lock's share.
   */
  static constexpr std::array<float, 3> LEVELS{1.0f, 0.5f, 0.25f};

private:
  /**
   * Whether a straight in to a goal may be driven and is clear.
   * @param goal the goal
   * @param in the straight in
   * @param clear its flag (shoot()), set when it's still 0
   * @return true if so
   */
  bool clearIn(const Goal& goal, const Segment& in, int8_t& clear) const;

  /**
   * The search cost a word would come to on the cheapest ground with room to
   * spare: how words are ordered, never more than their walk.
   * @param word its segments
   * @return cost
   */
  float estimate(std::span<const Segment> word) const;

  /**
   * Where a straight in to a goal starts.
   * @param goal the goal
   * @param in the straight in
   * @return the pose
   */
  static Pose2 linedUp(const Goal& goal, const Segment& in);

  /**
   * The goal's lined-up approach, as a driver parks in a bay: a shot to its
   * lined-up pose a turn or two out, the way it faces or backing, and the
   * straight in from there, both walked as any. Towing, it's never backing
   * but may be from further out, where its trailer has room to straighten.
   * @param from the walk where the shot starts
   * @param at where it starts
   * @param goal the goal
   * @param reach metres the shot's word may be at most
   * @param linedIn the goal's straight-in flags (shoot())
   * @param out given the word and the straight in, laid end to end
   * @param end given the walk at its end
   * @return true when one is clear and arrives as asked
   */
  bool lineUp(const RigCheck::Walk& from,
              Pose2 at,
              const Goal& goal,
              float reach,
              int8_t* linedIn,
              std::vector<Segment>& out,
              RigCheck::Walk& end);

  /**
   * The word a shot takes of those laid: of the cheapest LEVEL_TRIES at each
   * steering level that arrive as the goal asks and are no longer than
   * `most`, the clear one whose walk costs least.
   * @param from the walk where the words start
   * @param at where they start
   * @param goal the goal
   * @param words the words, cheapest first by estimate()
   * @param most metres a word may be at most
   * @param mostBacking metres of it that may be backing at most
   * @param in a straight laid after each word, the lined-up approach's;
   *   null for none
   * @param out given the word taken, and the straight after it
   * @param end given the walk at its end
   * @return true when one is clear and arrives as asked
   */
  bool pick(const RigCheck::Walk& from,
            Pose2 at,
            const Goal& goal,
            const WordList& words,
            float most,
            float mostBacking,
            const Segment* in,
            std::vector<Segment>& out,
            RigCheck::Walk& end);

  /**
   * The shortest any way from one pose to another can be: the shortest
   * Reeds-Shepp way's length, or Dubins' for a rig driven forward only.
   * @param a where from
   * @param b where to
   * @return metres
   */
  float shortestBetween(Pose2 a, Pose2 b) const;

  /**
   * How far a rig towing must be driven straight for its trailer to come
   * behind it as near straight as a goal asks, from the most it may be
   * angled going forward.
   * @param goal the goal
   * @return metres
   */
  float straightensOver(const Goal& goal) const;

  /**
   * The straight ins to a goal that are tried: forward and backing, or both
   * forward for a rig towing.
   * @param goal the goal
   * @return them
   */
  std::array<Segment, 2> straightIns(const Goal& goal) const;

  /**
   * Walks a word from where a walk stands, checked, and asks whether it
   * arrives at a goal as the goal asks; towing, it's walked unchecked first,
   * as most come in with the trailer at an angle the goal doesn't take.
   * @param from the walk where it starts
   * @param at where it starts
   * @param word the word
   * @param goal the goal
   * @param w given the walk
   * @return true when it's clear and arrives
   */
  bool walkWord(const RigCheck::Walk& from,
                Pose2 at,
                std::span<const Segment> word,
                const Goal& goal,
                RigCheck::Walk& w) const;

  /**
   * The words from one pose to another at every steering level, each marked
   * with its level, cheapest first by estimate().
   * @param a where from
   * @param b where to
   * @param cusps whether words with cusps are laid, at the tightest level
   * @param gear 1 for words driven forward all the way only, -1 for those
   *   backing all the way only, 0 for both, as the rig may
   * @param out given the words
   */
  void wordsInto(Pose2 a, Pose2 b, bool cusps, int gear, WordList& out) const;

  /** The plan's rig. */
  const RigCheck& m_rig;
  /** The plan's scratch: its steering levels and word lists. */
  SearchScratch& m_scratch;
  /** Whether the rig tows a trailer. */
  bool m_towing = false;
  /** How many words it has walked. */
  uint32_t m_walked = 0;
};

} // namespace sfs::nav::vehicle
