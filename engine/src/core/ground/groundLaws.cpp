#include "engine/core/ground/groundLaws.h"

#include "engine/core/ground/groundMaterial.h"

#include <glm/glm/common.hpp>

#include <cmath>

namespace sfs::ground
{

namespace
{

// The least a wetness or density ramp spans, so none divides by zero.
constexpr float LEAST_SPAN = 0.01f;

// 0 at `from` and below to 1 at `to` and above, eased at both ends.
float ramp(float from, float to, float value)
{
  return glm::smoothstep(from, glm::max(to, from + LEAST_SPAN), value);
}

// How far ground sinks for its density, of settled ground.
float densityScale(const GroundMaterial& material, float density)
{
  const float settled =
      glm::clamp(material.settledDensity, LEAST_SPAN, 1.0f - LEAST_SPAN);

  if (density < settled)
    return glm::mix(material.looseSink, 1.0f, density / settled);

  return glm::mix(
      1.0f, material.packedSink, (density - settled) / (1.0f - settled));
}

} // namespace

float mud(const GroundMaterial& material, const GroundState& state)
{
  const float wet = ramp(material.muddyAbove, 1.0f, state.wetness);

  if (wet <= 0.0f)
    return 0.0f;

  // Ground packed for long holds up; a pass or two only churns it.
  const float churned = glm::min(material.churnedDensity, 1.0f - LEAST_SPAN);
  const float hard =
      glm::clamp((state.density - churned) / (1.0f - churned), 0.0f, 1.0f);
  return wet * material.hold * glm::mix(1.0f, material.packedSink, hard);
}

float packed(const GroundMaterial& material,
             const GroundState& state,
             float softest)
{
  const float wet =
      material.dryPacking + material.wetPacking * state.wetness * state.wetness;
  const float strength =
      material.packing * softest / glm::max(material.referenceSink, 1.0e-4f);
  return glm::min(
      state.density + glm::min(strength * wet, 1.0f) * (1.0f - state.density),
      1.0f);
}

float ponding(const GroundMaterial& material, const GroundState& state)
{
  const float dense =
      glm::mix(material.pondingLoose,
               material.pondingPacked,
               ramp(material.settledDensity, 0.85f, state.density));
  return glm::max(
      dense, material.pondingSoaked * ramp(0.92f, 1.0f, state.wetness));
}

float restDepth(const GroundMaterial& material,
                const GroundState& state,
                float softest)
{
  const float fresh = sink(material, state, softest);

  if (state.rut <= fresh)
    return fresh;

  const float wet = ramp(material.hardBelow, material.softAbove, state.wetness);
  const float beyond = (state.rut - fresh) / glm::max(fresh, 1.0e-4f);
  const float deeper = material.passDeepening * fresh * wet *
                       glm::clamp(1.0f - beyond, 0.0f, 1.0f);
  return glm::max(state.rut, glm::min(state.rut + deeper, material.maxSink));
}

float sink(const GroundMaterial& material,
           const GroundState& state,
           float softest)
{
  const float soft = softest * softness(material, state);
  return glm::min(soft + softest * material.mudSink * mud(material, state),
                  material.maxSink);
}

float softestSink(const GroundMaterial& material, float pressure)
{
  const float times =
      glm::max(pressure, 0.0f) / glm::max(material.referencePressure, 1.0e-3f);
  return glm::min(
      material.referenceSink * std::pow(times, material.sinkExponent),
      material.maxSink);
}

float softness(const GroundMaterial& material, const GroundState& state)
{
  const float wet =
      glm::mix(material.drySoftness,
               1.0f,
               ramp(material.firmBelow, material.softAbove, state.wetness));
  const float held = glm::max(wet * material.hold, material.leastSoftness);
  return glm::min(held * densityScale(material, state.density), 1.0f);
}

} // namespace sfs::ground
