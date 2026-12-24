#pragma once

namespace sfs
{

/**
 * Makes the entity a camera the scene can be seen through, in any render
 * style (add a CameraFollowComponent to have it follow something). The entity's
 * TransformComponent places it, looking along its +X axis with +Z up (the
 * way setYaw faces things). Move the entity to move the view.
 *
 * The scene renders through the first active camera entity (RenderSystem in
 * place of its own camera(), unless told not to: the editor looks around
 * freely while editing; a flat or isometric render system centres on it).
 * Roll is ignored: the view stays level.
 *
 * @param bool active - whether this camera can be the scene's view; turn one
 *                      off and another on to switch cameras
 * @param bool orthographic - parallel projection instead of perspective
 * @param float fieldOfView - vertical, in degrees (perspective)
 * @param float orthoHeight - visible world height (orthographic)
 * @param float zoom - magnification on top of the projection (2 = everything
 *                     twice as big), e.g. for a game's zoom in/out
 * @param float nearPlane - nearest visible distance
 * @param float farPlane - farthest visible distance
 * @param float focusDistance - how far ahead the camera's attention is: the
 *                              sun's shadows are sharpest there, and the point
 *                              lights nearest it are kept when there are too
 *                              many
 * @param bool bloom - a little of the light spreads past its edges, as
 *                     through a real lens (see BloomSettings), so bright
 *                     things glow; how much an object blooms is x its
 *                     material's Bloom
 * @param float bloomIntensity - how much of the light spreads, 0..1
 * @param float bloomRadius - how far it spreads (1 = normal)
 * @param bool depthOfField - what's nearer or farther than focusDistance
 *                            blurs, as through a real lens (see
 *                            DepthOfFieldSettings; not orthographic)
 * @param float fStop - how wide the lens opens, its f-number: the lower, the
 *                      more blur
 * @param float sensorHeight - how high its sensor is, mm (24 a full-frame
 *                             camera's): the smaller, the less blur
 * @param float maxBlur - the widest anything is blurred, across, as a share of
 *                        the view's height
 */
struct [[sfs::component]] CameraComponent
{
  bool active = true;
  bool orthographic = false;
  [[sfs::range(10, 120)]] [[sfs::showIf(!orthographic)]] float fieldOfView =
      46.0f;
  // No range: a 2D game's world is in pixels (or tiles), a 3D one's in metres.
  [[sfs::showIf(orthographic)]] float orthoHeight = 20.0f;
  [[sfs::range(0.1, 10)]] float zoom = 1.0f;
  [[sfs::range(0.01, 10)]] float nearPlane = 0.1f;
  float farPlane = 500.0f;
  [[sfs::range(1, 200)]] float focusDistance = 20.0f;
  bool bloom = true;
  [[sfs::range(0, 0.5)]] [[sfs::showIf(bloom)]] float bloomIntensity = 0.04f;
  [[sfs::range(0.25, 3)]] [[sfs::showIf(bloom)]] float bloomRadius = 1.0f;
  bool depthOfField = false;
  [[sfs::range(0.7, 22)]] [[sfs::showIf(depthOfField)]] float fStop = 2.8f;
  [[sfs::range(1, 100)]] [[sfs::showIf(depthOfField)]] float sensorHeight =
      24.0f;
  [[sfs::range(0, 0.25)]] [[sfs::showIf(depthOfField)]] float maxBlur = 0.067f;
};

} // namespace sfs
