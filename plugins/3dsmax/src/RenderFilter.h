// The reference rasterizer's screen-space filter, baked into the splats for one camera.
//
// Gaussian splatting captures are trained through a rasterizer that widens every splat by
// a 0.3-pixel low-pass filter, and for captures trained with anti-aliasing also scales its
// opacity so that the widened splat keeps its integral. The viewport renderer does the
// same in its vertex shader. Ray tracers render the splats as they are stored, so splats
// thinner than a pixel come out at full opacity and show as streaks.
//
// For a render the filter is baked into the native splats instead: each one is widened in
// 3D by the isotropic variance that adds 0.3 pixels at its distance from the render
// camera, and its opacity is compensated from its projected footprint, exactly as the
// shader does on screen. V-Ray also widens the splats on screen itself (its Gaussian splat
// "filtering" setting), so its renders come out a little softer than the viewport.
#pragma once

#include "CapturePlayer.h"

#include <max.h>

#include <vector>

class RenderGlobalContext;
class RendParams;

namespace vgs {

/** The render camera, as the filter needs it. */
struct RenderView {
  Matrix3 worldToCamera; // the camera looks down -Z
  float focalX = 0;      // pixels per unit at distance 1 (perspective) or per unit (parallel)
  float focalY = 0;
  bool perspective = true;

  bool valid() const { return focalX > 0 && focalY > 0; }
  bool operator==(const RenderView &other) const;
};

/** Where a render view looks from, in a capture's object space. */
struct Viewpoint {
  Point3 eye;              // the camera's position (perspective views)
  Point3 forward;          // the direction it looks along (parallel views), unit
  bool perspective = true;

  /** @return The unit direction from the camera to `point`. */
  Point3 directionTo(const Point3 &point) const {
    return perspective ? Normalize(point - eye) : forward;
  }
};

/** @return `view`'s viewpoint in the object space that `objectToWorld` places. */
Viewpoint viewpointOf(const RenderView &view, const Matrix3 &objectToWorld);

/** The view of a renderer's frame. */
RenderView renderViewFrom(const RenderGlobalContext &context);

/** The view a render starting with `params` will use, before the renderer reports it: its
 * camera if it has one, otherwise the active viewport, at its resolution. Without `params`,
 * the render settings stand in for them. */
RenderView expectedRenderView(TimeValue t, const RendParams *params);

/** Scales and opacities of a frame with the filter baked in. */
struct FilteredSplats {
  std::vector<float> scales;    // 3 per splat, system units
  std::vector<float> opacities; // 1 per splat
};

/** `frame`'s splats filtered for `view`, the frame being placed by `objectToWorld`. */
FilteredSplats filterSplats(const SplatFrame &frame, const Matrix3 &objectToWorld,
                            const RenderView &view);

} // namespace vgs
