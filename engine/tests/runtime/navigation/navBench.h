#pragma once

#include "engine/runtime/navigation/costLayer.h"
#include "engine/runtime/navigation/geometry.h"
#include "engine/runtime/navigation/shape.h"
#include "engine/runtime/navigation/vehicle/planner.h"
#include "engine/runtime/navigation/vehicle/vehicleModel.h"

#include <glm/glm/ext/vector_float2.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// navBench: the vehicle planner's fixed benchmark. Each scenario is plain
// data: a world's solid shapes (sfs::nav::Shape), a rig, where it starts and
// the goals it may end at, and the ground it may not be over, so a planner is
// handed it as it stands: the bench's runner (benchPlanner.h) plans it over a
// costmap built from the shapes (Costmap::build()). It also holds the test
// rigs every planner test uses, and the one cost layer of barred ground.
// The scenarios come in the classes their planning-time targets are set by:
// short and long trips over open ground, the gate suite, trips about a yard
// with and without a trailer, and turns at the end of a row kept to their
// turning margin. The behaviour checks (behaviourChecks.h) judge what is
// planned.
namespace navBench
{

/** The classes of scenario, each with its own planning-time targets. */
enum class Kind
{
  /** A trip of up to 60 m with nothing within 2 m of the way. */
  OpenShort,
  /** A trip of 100 to 600 m past scattered solids. */
  OpenLong,
  /** Into a pen through a gap a few centimetres wider than the rig. */
  Gateway,
  /** About a yard of sheds, a fence and parked machines, untowed. */
  YardUntowed,
  /** About a yard with a trailer pulled forward. */
  YardTowed,
  /** A turn from the end of one row into the next, kept to its turning margin.
   */
  RowEnd,
};

/** How many kinds of scenario there are. */
inline constexpr std::size_t KIND_COUNT = 6;

/**
 * A rectangle in a frame of its own that a vehicle's reference point never
 * leaves (a keep-in zone, Nav2's keepout filter turned round).
 */
struct KeepIn
{
  /** Its frame: the origin, and its heading the rectangle's x axis. */
  sfs::nav::Pose2 frame;
  /** Its highest corner in the frame. */
  glm::vec2 hi{0.0f};
  /** Its lowest corner in the frame. */
  glm::vec2 lo{0.0f};
};

/**
 * Ground a vehicle's reference point may never be over: THE barred-ground
 * cost layer of the planner tests, its zones infinitely dear, ordinary ground
 * elsewhere.
 */
class Barred : public sfs::nav::CostLayer
{
public:
  /**
   * Bars some zones.
   * @param zones the zones
   */
  explicit Barred(std::vector<sfs::nav::Rect> zones);

  /**
   * Infinite in a zone, 1 elsewhere.
   * @param pose where the reference point is
   * @param mode the mode it's driven in, unused
   * @return the factor
   */
  float factor(sfs::nav::Pose2 pose, int mode) const override;

  /**
   * Infinite over the cells wholly in a zone, 1 elsewhere: never more than
   * factor() anywhere in the cell.
   * @param origin the raster's lowest corner
   * @param cell a cell's size in metres
   * @param width cells across
   * @param height cells up
   * @param mode the mode it's driven in, unused
   * @param out the factors, row by row, resized to fit
   */
  void raster(glm::vec2 origin,
              float cell,
              int width,
              int height,
              int mode,
              std::vector<float>& out) const override;

  /**
   * The zones it bars.
   * @return them, as given
   */
  inline const std::vector<sfs::nav::Rect>& zones() const { return m_zones; }

private:
  std::vector<sfs::nav::Rect> m_zones;
};

/** One scenario: a world, a rig, where it starts and where it may end. */
struct Scenario
{
  /** Ground the rig's reference point may never be over. */
  std::vector<sfs::nav::Rect> barred;
  /**
   * The search's heuristic weight (Tunables::epsilon) its kind of request is
   * authored with; none for the default.
   */
  std::optional<float> epsilon;
  /**
   * A gate scenario's metres each side of the rig in its gap; 0 for any
   * other.
   */
  float gateSide = 0.0f;
  /** Where it's to get to: any one of these. */
  std::vector<sfs::nav::vehicle::Goal> goals;
  /** The trailer's angle on its hitch at the start. */
  float hitch = 0.0f;
  /** The region its reference point must stay in; none for anywhere. */
  std::optional<KeepIn> keepIn;
  /** Its class. */
  Kind kind = Kind::OpenShort;
  /** Its name, unique among the scenarios. */
  std::string name;
  /**
   * How much dearer a metre on full lock is (Tunables::nonStraight) its kind
   * of request is authored with; none for the default.
   */
  std::optional<float> nonStraight;
  /** Metres of room kept off solids (Tunables::room); none for the default. */
  std::optional<float> room;
  /** The world's solids, shared by every scenario in that world. */
  std::shared_ptr<const std::vector<sfs::nav::Shape>> shapes;
  /** Where the rig starts. */
  sfs::nav::Pose2 start;
  /**
   * The power the turn's price is raised to (Tunables::turnPower) its kind
   * of request is authored with; none for the default.
   */
  std::optional<float> turnPower;
  /** The rig, driven in its travel mode (mode 0). */
  sfs::nav::vehicle::VehicleModel vehicle;
};

/** A class's planning-time targets, milliseconds a plan. */
struct Target
{
  /** The median's. */
  double p50 = 0.0;
  /** The 95th percentile's. */
  double p95 = 0.0;
};

/**
 * An articulated truck: a cab unit and a long trailer on a hitch just
 * behind its rear axle, forward only.
 * @return the rig
 */
sfs::nav::vehicle::VehicleModel articulated();

/**
 * A car.
 * @return the car
 */
sfs::nav::vehicle::VehicleModel car();

/**
 * A small machine with a tight turn, such as a small utility cart.
 * @return the machine
 */
sfs::nav::vehicle::VehicleModel compact();

/**
 * The ground a scenario's rig is priced over: its barred ground, inside its
 * keep-in zone when it has one.
 * @param scenario the scenario
 * @return the layer; null for ordinary ground everywhere
 */
std::shared_ptr<const sfs::nav::CostLayer> costOf(const Scenario& scenario);

/**
 * The gate suite for a rig: a pen whose one way in is a gap in its wall that
 * the rig's widest part fits through with `side` metres each side, the wall
 * at each angle from 0 to 90 degrees in 5 degree steps, entered from straight
 * ahead and from off to one side. The two approaches at an angle share a
 * world.
 * @param rig the rig's name, for the scenarios' names
 * @param vehicle the rig
 * @param side metres each side of the rig in the gap
 * @return the scenarios, two an angle
 */
std::vector<Scenario>
gateScenarios(const std::string& rig,
              const sfs::nav::vehicle::VehicleModel& vehicle,
              float side);

/**
 * A class's name, as the bench prints it.
 * @param kind the class
 * @return "open-short", "open-long", "gateway", "yard-untowed", "yard-towed"
 *   or "row-end"
 */
const char* nameOf(Kind kind);

/**
 * Every scenario, class by class in Kind's order, each made from a fixed
 * seed so every run plans the same set.
 * @return the scenarios
 */
std::vector<Scenario> scenarios();

/**
 * A class's planning-time targets.
 * @param kind the class
 * @return its p50 and p95, milliseconds
 */
Target targetOf(Kind kind);

/**
 * A truck towing a trailer, forward only.
 * @return the rig
 */
sfs::nav::vehicle::VehicleModel towing();

/**
 * A truck.
 * @return the truck
 */
sfs::nav::vehicle::VehicleModel truck();

/**
 * The truck with a wide tool mounted behind it.
 * @return the rig
 */
sfs::nav::vehicle::VehicleModel wideTool();

} // namespace navBench
