// The VGS Capture object: a capture file played on the scene's timeline.
//
// In the viewport it is drawn according to its Viewport Rendering parameter: by
// SplatRenderItem, as Max's native splats (all of them, or one in a hundred), or as its
// bounding box. While a render is running it evaluates to an Editable_Point holding the
// current instant as native Gaussian splats, which Arnold renders.
#pragma once

#include "CaptureParams.h"
#include "CapturePlayer.h"
#include "RenderFilter.h"
#include "SplatColour.h"
#include "SplatRenderItem.h"
#include "plugin.h"

#include <Graphics/IObjectDisplay2.h>
#include <Graphics/IRefObject.h>

#include <string>

namespace vgs {

class VGSCapture : public GeomObject,
                   public MaxSDK::Graphics::IObjectDisplay2,
                   public ICaptureModes {
public:
  VGSCapture();
  ~VGSCapture() override;

  IParamBlock2 *pblock = nullptr;

  // Animatable
  Class_ID ClassID() override { return VGSCaptureClassID; }
  SClass_ID SuperClassID() override { return GEOMOBJECT_CLASS_ID; }
  void GetClassName(MSTR &s, bool localized) const override;
  void DeleteThis() override { delete this; }
  int NumSubs() override { return 1; }
  Animatable *SubAnim(int) override { return pblock; }
  MSTR SubAnimName(int, bool) override { return _M("Parameters"); }
  int NumParamBlocks() override { return 1; }
  IParamBlock2 *GetParamBlock(int) override { return pblock; }
  IParamBlock2 *GetParamBlockByID(BlockID id) override;
  void BeginEditParams(IObjParam *ip, ULONG flags, Animatable *prev) override;
  void EndEditParams(IObjParam *ip, ULONG flags, Animatable *next) override;
  int RenderBegin(TimeValue t, ULONG flags) override;
  int RenderEnd(TimeValue t) override;
  BaseInterface *GetInterface(Interface_ID id) override;

  // ReferenceMaker / ReferenceTarget
  int NumRefs() override { return 1; }
  RefTargetHandle GetReference(int) override { return pblock; }
  RefTargetHandle Clone(RemapDir &remap) override;
  RefResult NotifyRefChanged(const Interval &changeInt, RefTargetHandle hTarget,
                             PartID &partID, RefMessage message, BOOL propagate) override;

  // BaseObject
  CreateMouseCallBack *GetCreateMouseCallBack() override;
  const MCHAR *GetObjectName(bool localized) const override;
  int HitTest(TimeValue t, INode *inode, int type, int crossing, int flags, IPoint2 *p,
              ViewExp *vpt) override;
  int Display(TimeValue, INode *, ViewExp *, int) override { return 0; }
  void GetWorldBoundBox(TimeValue t, INode *inode, ViewExp *vpt, Box3 &box) override;
  void GetLocalBoundBox(TimeValue t, INode *inode, ViewExp *vpt, Box3 &box) override;

  // Object
  ObjectState Eval(TimeValue t) override;
  void InitNodeName(MSTR &s) override { s = _M("VGSCapture"); }
  Interval ObjectValidity(TimeValue t) override;
  int CanConvertToType(Class_ID) override { return FALSE; }
  Object *ConvertToType(TimeValue, Class_ID) override { return nullptr; }
  void GetDeformBBox(TimeValue t, Box3 &box, Matrix3 *tm, BOOL useSel) override;
  int IntersectRay(TimeValue, Ray &, float &, Point3 &) override { return FALSE; }
  int IsRenderable() override { return TRUE; }
  BOOL HasViewDependentBoundingBox() override { return FALSE; }

  // IObjectDisplay2
  bool PrepareDisplay(const MaxSDK::Graphics::UpdateDisplayContext &context) override;
  bool UpdatePerNodeItems(const MaxSDK::Graphics::UpdateDisplayContext &context,
                          MaxSDK::Graphics::UpdateNodeContext &nodeContext,
                          MaxSDK::Graphics::IRenderItemContainer &items) override;

  // ICaptureModes
  int scriptViewportMode() override { return intParam(pb_viewport_mode); }
  void setScriptViewportMode(int mode) override { setIntParam(pb_viewport_mode, mode); }
  int scriptLoop() override { return intParam(pb_loop); }
  void setScriptLoop(int mode) override { setIntParam(pb_loop, mode); }
  int scriptRenderSplats() override { return intParam(pb_render_splats); }
  void setScriptRenderSplats(int mode) override { setIntParam(pb_render_splats, mode); }
  int scriptRenderHarmonics() override { return intParam(pb_render_harmonics); }
  void setScriptRenderHarmonics(int mode) override { setIntParam(pb_render_harmonics, mode); }

  // Rollout commands
  /** Re-reads the capture file, for when it has been written again. */
  void reload();
  /** Sets the scene's frame rate and range to play the capture once from frame 0. */
  void fitScene();
  /** The capture's metadata and file, for the Info rollout. */
  MSTR details();
  /** Shows details() in the Info rollout, if it is open. */
  void refreshInfo();

  // Scripting and tests (VGSTools)
  /** A short description: title, duration and frame rate, splats, SH degree. */
  MSTR describe();
  /** The instant shown at `t`: "<seconds> <splats> <sh coefficients>". */
  MSTR frameAt(TimeValue t);
  /** Builds the native splats of the instant at `t` and discards them. Returns the
   * milliseconds taken, or -1 with `error` set. */
  int nativeTest(TimeValue t, bool harmonics, MSTR &error);
  /** "<renders started> <native frames built> <of them filtered for a camera> <last error>". */
  MSTR renderStats();
  /** A new node holding the instant at `t` as an Editable_Point, placed where `node` is.
   * Null with `error` set on failure. */
  INode *snapshot(INode *node, TimeValue t, bool harmonics, MSTR &error);

protected:
  void SetReference(int, RefTargetHandle target) override {
    pblock = static_cast<IParamBlock2 *>(target);
  }

private:
  /** Opens the capture file if it changed and fetches the frame for time `t`. */
  void update(TimeValue t);
  Box3 captureBounds();
  ViewportMode viewportMode(TimeValue t) const;
  int intParam(ParamID id);
  void setIntParam(ParamID id, int value);

  /** The current frame as native splats at `t`, built once per frame (and render view). */
  Object *nativeFrame(TimeValue t, bool harmonics);
  /** Releases the previous native object and keeps the current one one more generation,
   * as the pipeline may still reference it. */
  void retireNative();
  void releaseNative();

  void beginRender(const RendParams *params);
  void endRender();
  /** The camera of the frame being rendered, which the native splats are filtered for. */
  void setRenderView(const RenderView &view);
  static void onRenderNotification(void *param, NotifyInfo *info);

  CapturePlayer player_;
  FramePtr frame_;
  MaxSDK::Graphics::RefPtr<SplatRenderItem> renderItem_;
  bool rendering_ = false;
  RenderView renderView_;
  std::shared_ptr<const InverseViewTable> renderInverse_; // the frame buffer's, while rendering

  Object *native_ = nullptr;         // the Editable_Point handed to the pipeline
  Object *previousNative_ = nullptr; // the one before, which the pipeline may still hold
  uint64_t nativeSerial_ = 0;
  bool nativeHarmonics_ = false;
  RenderView nativeView_;          // the render view the native splats were built for
  Matrix3 nativeObjectToWorld_;
  bool nativeFiltered_ = false;
  bool nativeFromCamera_ = false;
  SplatGrade nativeGrade_;

  std::string lastError_;
  int renderCount_ = 0;
  int nativeBuildCount_ = 0;
  int filteredBuildCount_ = 0;
};

} // namespace vgs
