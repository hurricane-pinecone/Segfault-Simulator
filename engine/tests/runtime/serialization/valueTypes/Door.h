#pragma once

#include "engine/core/reflection/enumSet.h"

#include <cstdint>
#include <string>
#include <vector>

// A door: an enum, a set of one, a nested struct and lists of plain values,
// reflected by sfs-codegen for valueTypesTests.
namespace tests
{

/** How a door opens. */
enum class [[sfs::reflect]] Swing : uint8_t
{
  Inward,
  Outward,
  Sliding,
  // Outward's old name, kept while files still use it.
  Open = Outward,
};

/** A door. */
struct [[sfs::component]] Door
{
  /** Which side a hinge is on. */
  enum class [[sfs::reflect]] Side : int32_t
  {
    Left = -1,
    Right = 1,
  };

  /** A hinge, nested in the door. */
  struct [[sfs::reflect]] Hinge
  {
    /** How far it opens, in degrees. */
    float angle = 90.0f;
    /** Which side it's on. */
    Side side = Side::Left;
  };

  /** How it opens. */
  Swing swing = Swing::Inward;
  /** The ways it may be set to open. */
  sfs::EnumSet<Swing> allowed{Swing::Inward, Swing::Outward};
  /** Its hinge. */
  Hinge hinge;
  /** Labels. */
  std::vector<std::string> tags;
  /** Its leaves' widths. */
  std::vector<float> widths;
};

/** A kind of Door, whose base's fields come first. */
struct [[sfs::component]] SlidingDoor : Door
{
  float travel = 1.0f;
};

} // namespace tests
