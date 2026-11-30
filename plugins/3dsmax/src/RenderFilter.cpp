#include "RenderFilter.h"

#include <Rendering/RendParams.h>
#include <Rendering/RenderGlobalContext.h>
#include <object.h>

#include <algorithm>
#include <cmath>

namespace vgs {

namespace {

/** The rasterizer's low-pass filter, in pixels squared. */
constexpr float LowPass = 0.3f;

/** A perspective view of `width` pixels across a horizontal field of view of `fov`. */
RenderView perspectiveView(const Matrix3 &worldToCamera, float fov, int width) {
  RenderView view;
  if (fov <= 0 || width <= 0)
    return view;
  view.worldToCamera = worldToCamera;
  view.focalX = view.focalY = 0.5f * float(width) / std::tan(0.5f * fov);
  view.perspective = true;
  return view;
}

} // namespace

bool RenderView::operator==(const RenderView &other) const {
  return worldToCamera == other.worldToCamera && focalX == other.focalX &&
         focalY == other.focalY && perspective == other.perspective;
}

Viewpoint viewpointOf(const RenderView &view, const Matrix3 &objectToWorld) {
  const Matrix3 cameraToObject = Inverse(objectToWorld * view.worldToCamera);
  Viewpoint out;
  out.eye = cameraToObject.GetTrans();
  out.forward = Normalize(VectorTransform(cameraToObject, Point3(0.0f, 0.0f, -1.0f)));
  out.perspective = view.perspective;
  return out;
}

RenderView renderViewFrom(const RenderGlobalContext &context) {
  RenderView view;
  view.worldToCamera = context.worldToCam;
  view.focalX = std::abs(context.xscale);
  view.focalY = std::abs(context.yscale);
  view.perspective = context.projType != PROJ_PARALLEL;
  return view;
}

RenderView expectedRenderView(TimeValue t, const RendParams *params) {
  Interface8 *ip = GetCOREInterface8();
  const int width = params && params->width > 0 ? params->width : ip->GetRendWidth();
  INode *node = params ? params->cameraNode : ip->GetRendCamNode();
  if (node) {
    const ObjectState state = node->EvalWorldState(t);
    if (state.obj && state.obj->SuperClassID() == CAMERA_CLASS_ID) {
      CameraState camera;
      Interval valid = FOREVER;
      static_cast<CameraObject *>(state.obj)->EvalCameraState(t, valid, &camera);
      if (camera.isOrtho)
        return {};
      Matrix3 cameraToWorld = node->GetObjTMAfterWSM(t);
      cameraToWorld.NoScale();
      return perspectiveView(Inverse(cameraToWorld), camera.fov, width);
    }
    return {};
  }
  ViewExp &viewport = ip->GetActiveViewExp();
  if (!viewport.IsAlive() || !viewport.IsPerspView())
    return {};
  Matrix3 worldToView;
  viewport.GetAffineTM(worldToView);
  return perspectiveView(worldToView, viewport.GetFOV(), width);
}

FilteredSplats filterSplats(const SplatFrame &frame, const Matrix3 &objectToWorld,
                            const RenderView &view) {
  FilteredSplats out;
  out.scales = frame.scales;
  out.opacities.resize(frame.count);
  for (size_t i = 0; i < frame.count; ++i)
    out.opacities[i] = frame.radiance[i * 4 + 3];
  if (!view.valid())
    return out;

  // Object space to camera space; its rows are the camera-space images of the object axes.
  const Matrix3 toCamera = objectToWorld * view.worldToCamera;
  const Point3 axes[3] = {toCamera.GetRow(0), toCamera.GetRow(1), toCamera.GetRow(2)};

  for (size_t i = 0; i < frame.count; ++i) {
    const float *p = &frame.positions[i * 3];
    const Point3 centre = Point3(p[0], p[1], p[2]) * toCamera;

    // The rows of d(pixels)/d(camera position).
    Point3 jx, jy;
    if (view.perspective) {
      const float depth = -centre.z;
      if (depth <= 1e-6f)
        continue; // behind the camera: not seen by camera rays
      const float inv = 1.0f / depth;
      jx = Point3(view.focalX * inv, 0.0f, view.focalX * centre.x * inv * inv);
      jy = Point3(0.0f, view.focalY * inv, view.focalY * centre.y * inv * inv);
    } else {
      jx = Point3(view.focalX, 0.0f, 0.0f);
      jy = Point3(0.0f, view.focalY, 0.0f);
    }
    // The same rows over object positions.
    const Point3 gx(DotProd(jx, axes[0]), DotProd(jx, axes[1]), DotProd(jx, axes[2]));
    const Point3 gy(DotProd(jy, axes[0]), DotProd(jy, axes[1]), DotProd(jy, axes[2]));

    // The splat's projected covariance, in pixels squared.
    const float *c = &frame.covariance[i * 6];
    auto quadratic = [c](const Point3 &u, const Point3 &v) {
      return u.x * (c[0] * v.x + c[1] * v.y + c[2] * v.z) +
             u.y * (c[1] * v.x + c[3] * v.y + c[4] * v.z) +
             u.z * (c[2] * v.x + c[4] * v.y + c[5] * v.z);
    };
    const float a0 = quadratic(gx, gx);
    const float b0 = quadratic(gx, gy);
    const float c0 = quadratic(gy, gy);

    // The isotropic 3D variance that adds the low-pass filter on screen.
    const float gxx = DotProd(gx, gx);
    const float gyy = DotProd(gy, gy);
    if (gxx + gyy <= 0)
      continue;
    const float variance = 2.0f * LowPass / (gxx + gyy);
    float *s = &out.scales[i * 3];
    for (int k = 0; k < 3; ++k)
      s[k] = std::sqrt(s[k] * s[k] + variance);

    if (frame.antialiased) {
      const float a = a0 + variance * gxx;
      const float b = b0 + variance * DotProd(gx, gy);
      const float d = c0 + variance * gyy;
      const float before = std::max(a0 * c0 - b0 * b0, 0.0f);
      const float after = std::max(a * d - b * b, 1e-12f);
      out.opacities[i] *= std::sqrt(before / after);
    }
  }
  return out;
}

} // namespace vgs
