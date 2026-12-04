#pragma once

#include "Door.h"
#include "engine/core/assets/prefabRef.h"

#include <glm/glm/ext/vector_float3.hpp>

#include <array>
#include <cstddef>
#include <vector>

// A banner: fixed-size arrays (through an alias too) and prefab references,
// in a component and in a struct, reflected by sfs-codegen for
// valueTypesTests.
namespace tests
{

/** How many stripes a banner has. */
inline constexpr std::size_t STRIPES = 3;

/** Each stripe's colour, through an alias whose length is a constant. */
using Stripes = std::array<glm::vec3, STRIPES>;

/** Something hung on a banner. */
struct [[sfs::reflect]] Charm
{
  /** What it's made from. */
  sfs::PrefabRef prefab;
  /** How big it is, across and down. */
  std::array<float, 2> size{0.5f, 1.0f};
};

/** A banner. */
struct [[sfs::component]] Banner
{
  /** Its colours. */
  [[sfs::color]] std::array<glm::vec3, 3> colours{glm::vec3(1.0f),
                                                  glm::vec3(0.5f),
                                                  glm::vec3(0.0f)};
  /** Its stripes' colours. */
  [[sfs::color]] Stripes stripes{glm::vec3(0.1f),
                                 glm::vec3(0.2f),
                                 glm::vec3(0.3f)};
  /** Which of its corners are pinned. */
  std::array<bool, 4> pinned{true, false, false, true};
  /** Its two hinges. */
  std::array<Door::Hinge, 2> hinges;
  /** How each half swings. */
  std::array<Swing, 2> swings{Swing::Inward, Swing::Sliding};
  /** What it leaves when it's torn down. */
  sfs::PrefabRef remains;
  /** What may be hung on it. */
  std::vector<sfs::PrefabRef> hangings;
  /** What's hung on it. */
  std::vector<Charm> charms;

private:
  /** How far it sways each way. */
  [[sfs::show]] std::array<float, 2> sway{0.25f, 0.5f};
};

} // namespace tests
