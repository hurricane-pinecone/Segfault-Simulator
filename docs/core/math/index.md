# Game math

`sfs::math` holds the small math every game needs and glm doesn't have:
angles and headings, moving a value towards a target over time, a few vector
helpers, and random draws from a generator you keep. Everything is an inline
function on glm types and floats: nothing is allocated, nothing keeps state,
and each call is a few instructions. For the rest (`glm::mix`, `glm::clamp`,
`glm::dot`, `glm::length`, `glm::normalize`), use glm directly.

| Header | What's in it |
| --- | --- |
| `<engine/core/math/angles.h>` | `PI`, `TWO_PI`, `wrapAngle`, `wrapAnglePositive`, `deltaAngle`, `moveTowardsAngle`, `headingOf`, `directionOf`, `yawRotation`, `yawOf` |
| `<engine/core/math/approach.h>` | `moveTowards`, `damp`, `inverseLerp`, `remap` |
| `<engine/core/math/vectors.h>` | `normalizeOr`, `leftOf` |
| `<engine/core/math/randomDraws.h>` | `random01`, `randomRange`, `randomChance`, `randomIndex`, `randomAngle`, `randomOnCircle`, `randomInCircle`, `randomInRing`, `randomOnSphere`, `randomInSphere` |

## Angles and headings

Angles are radians. A heading is a turn about +Z (up): 0 faces +X, and it
grows towards +Y, as `TransformComponent::yaw()` reads it (which calls
`yawOf`).

| Function | Gives |
| --- | --- |
| `wrapAngle(a)` | `a` in (-pi, pi]: the same direction |
| `wrapAnglePositive(a)` | `a` in [0, 2 pi) |
| `deltaAngle(from, to)` | The shortest turn from `from` to `to`, in (-pi, pi] (Unity's `Mathf.DeltaAngle`) |
| `moveTowardsAngle(from, to, maxStep)` | `from` turned the short way towards `to` by at most `maxStep`, stopping on it (`Mathf.MoveTowardsAngle`) |
| `headingOf(direction)` | The heading a flat direction faces |
| `directionOf(heading)` | The unit direction a heading faces |
| `yawRotation(heading)` | The rotation about +Z that faces a heading |
| `yawOf(rotation)` | The heading a rotation's +X faces |

```cpp
#include <engine/core/math/angles.h>

// Turn to face where it's going, at most turnRate radians a second.
const float heading = sfs::math::yawOf(transform.rotation);
const float wanted = sfs::math::headingOf(glm::vec2(velocity));
transform.rotation = sfs::math::yawRotation(
    sfs::math::moveTowardsAngle(heading, wanted, turnRate * dt));
```

## Moving towards a value

| Function | Gives |
| --- | --- |
| `moveTowards(current, target, maxStep)` | `current` moved towards `target` by at most `maxStep`, never past it. A float, or a glm vector moved in a straight line (Unity's `MoveTowards`) |
| `damp(current, target, rate, dt)` | `current` eased towards `target`: the gap shrinks by `e^(-rate * dt)`, so the result is the same however a second is split into steps. A float or a glm vector |
| `inverseLerp(a, b, value)` | Where `value` lies between `a` (0) and `b` (1), unclamped: the inverse of `glm::mix` |
| `remap(value, fromLow, fromHigh, toLow, toHigh)` | `value` mapped from one range to the other, unclamped |

`moveTowards` is a steady rate (a door opening at 90 degrees a second).
`damp` is smooth and slows as it arrives (a camera catching up, a speed
dropping under drag); a fixed fraction per frame (`x += (target - x) * 0.1f`)
runs faster at higher frame rates, and `damp` doesn't.

```cpp
#include <engine/core/math/approach.h>

// Drag: the speed decays towards 0 at the same rate at any frame rate.
body.velocity = sfs::math::damp(body.velocity, glm::vec3(0.0f), drag, dt);

// A health bar's width, from the health's range to the bar's.
const float width = glm::clamp(
    sfs::math::remap(health.current, 0.0f, health.most, 0.0f, 200.0f),
    0.0f, 200.0f);
```

## Vectors

| Function | Gives |
| --- | --- |
| `normalizeOr(v, fallback)` | `v` at length 1, or `fallback` when it's too short to have a direction (where `glm::normalize` gives NaNs) |
| `leftOf(v)` | A flat direction turned a quarter turn left, towards +Y from +X |

## Random draws

Each draw takes the generator to draw from, any standard uniform random bit
generator (`std::minstd_rand`, `std::mt19937`), which the caller keeps: a
system holds one as a member, seeded from `sfs::random::next()`
(`<engine/core/util/random.h>`), so a game is different every time and the
same every run under `--deterministic` or `--seed`. The draws turn the
generator's numbers into floats themselves, so a seed gives the same draws on
every platform and standard library (`std::uniform_real_distribution`'s are
the library's own).

| Function | Gives |
| --- | --- |
| `random01(g)` | A number in [0, 1) |
| `randomRange(g, low, high)` | A number in [low, high) |
| `randomChance(g, chance)` | True with that chance, 0 to 1 |
| `randomIndex(g, count)` | An index in [0, count), each equally likely (`g() % count` isn't) |
| `randomAngle(g)` | Radians in [0, 2 pi) |
| `randomOnCircle(g, radius)` | A point on a circle's edge |
| `randomInCircle(g, radius)` | A point in a disc, spread evenly over its area |
| `randomInRing(g, inner, outer)` | A point between two radii, spread evenly over the ring's area |
| `randomOnSphere(g, radius)` | A point on a sphere's surface, spread evenly |
| `randomInSphere(g, radius)` | A point inside a ball, spread evenly over its volume |

```cpp
#include <engine/core/math/randomDraws.h>
#include <engine/core/util/random.h>

class SpawnSystem : public sfs::System
{
  // ...
  std::minstd_rand m_random{static_cast<std::uint_fast32_t>(sfs::random::next())};
};

// An enemy somewhere 20 to 30 m from the player, any way round.
const glm::vec2 at = glm::vec2(player) + sfs::math::randomInRing(m_random, 20.0f, 30.0f);
const auto& prefab = spawns[sfs::math::randomIndex(m_random, spawns.size())];
```
