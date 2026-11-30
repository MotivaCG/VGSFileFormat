#include "VGSCapture.h"
#include "BoxRenderItem.h"
#include "NativePoints.h"
#include "RenderFilter.h"
#include "resource.h"

#include <Graphics/CustomRenderItemHandle.h>
#include <Graphics/IDisplayManager.h>
#include <Graphics/IRenderItemContainer.h>
#include <Graphics/UpdateDisplayContext.h>
#include <iparamm2.h>
#include <notify.h>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace vgs {

namespace {

/** How far ahead playback decodes, in seconds (a chunk is about one second). */
constexpr double LookaheadSeconds = 1.5;

/** Places the object where the user clicks. */
class CaptureCreateCallBack : public CreateMouseCallBack {
public:
  int proc(ViewExp *vpt, int msg, int point, int, IPoint2 m, Matrix3 &mat) override {
    if (!vpt || !vpt->IsAlive())
      return FALSE;
    if (msg == MOUSE_POINT || msg == MOUSE_MOVE) {
      if (point == 0) {
        mat.SetTrans(vpt->SnapPoint(m, m, nullptr, SNAP_IN_PLANE));
        if (msg == MOUSE_POINT)
          return CREATE_STOP;
      }
    } else if (msg == MOUSE_ABORT) {
      return CREATE_ABORT;
    }
    return TRUE;
  }
};

CaptureCreateCallBack createCallBack;

void releaseObject(Object *&object) {
  if (object) {
    object->UnlockObject();
    object->MaybeAutoDelete();
    object = nullptr;
  }
}

MSTR fromUtf8(const char *text) { return MSTR::FromUTF8(text ? text : ""); }

} // namespace

// ---- Construction and Animatable ---------------------------------------------------------

VGSCapture::VGSCapture() {
  GetVGSCaptureDesc()->MakeAutoParamBlocks(this);
  // Not every renderer calls RenderBegin on the scene's objects (Arnold does not), but all
  // of them run between these notifications.
  RegisterNotification(onRenderNotification, this, NOTIFY_PRE_RENDER);
  RegisterNotification(onRenderNotification, this, NOTIFY_POST_RENDER);
  RegisterNotification(onRenderNotification, this, NOTIFY_PRE_RENDERFRAME);
}

VGSCapture::~VGSCapture() {
  UnRegisterNotification(onRenderNotification, this, NOTIFY_PRE_RENDER);
  UnRegisterNotification(onRenderNotification, this, NOTIFY_POST_RENDER);
  UnRegisterNotification(onRenderNotification, this, NOTIFY_PRE_RENDERFRAME);
  DeleteAllRefs();
  releaseNative();
}

void VGSCapture::GetClassName(MSTR &s, bool localized) const {
  s = localized ? GetString(IDS_CLASS_NAME) : _M("VGS Capture");
}

const MCHAR *VGSCapture::GetObjectName(bool localized) const {
  return localized ? GetString(IDS_CLASS_NAME) : _M("VGS Capture");
}

IParamBlock2 *VGSCapture::GetParamBlockByID(BlockID id) {
  return pblock && pblock->ID() == id ? pblock : nullptr;
}

void VGSCapture::BeginEditParams(IObjParam *ip, ULONG flags, Animatable *prev) {
  GetVGSCaptureDesc()->BeginEditParams(ip, this, flags, prev);
}

void VGSCapture::EndEditParams(IObjParam *ip, ULONG flags, Animatable *next) {
  GetVGSCaptureDesc()->EndEditParams(ip, this, flags, next);
}

BaseInterface *VGSCapture::GetInterface(Interface_ID id) {
  if (id == IOBJECT_DISPLAY2_INTERFACE_ID)
    return static_cast<MaxSDK::Graphics::IObjectDisplay2 *>(this);
  if (id == CaptureModesInterfaceID)
    return static_cast<ICaptureModes *>(this);
  return GeomObject::GetInterface(id);
}

RefTargetHandle VGSCapture::Clone(RemapDir &remap) {
  auto *copy = new VGSCapture();
  copy->ReplaceReference(0, remap.CloneRef(pblock));
  BaseClone(this, copy, remap);
  return copy;
}

RefResult VGSCapture::NotifyRefChanged(const Interval &, RefTargetHandle hTarget, PartID &,
                                       RefMessage message, BOOL) {
  if (hTarget == pblock && message == REFMSG_CHANGE)
    captureParamBlockDesc().InvalidateUI(pblock->LastNotifyParamID());
  return REF_SUCCEED;
}

CreateMouseCallBack *VGSCapture::GetCreateMouseCallBack() { return &createCallBack; }

int VGSCapture::intParam(ParamID id) {
  return pblock ? pblock->GetInt(id, GetCOREInterface()->GetTime()) : 0;
}

void VGSCapture::setIntParam(ParamID id, int value) {
  if (pblock)
    pblock->SetValue(id, GetCOREInterface()->GetTime(), value);
}

ViewportMode VGSCapture::viewportMode(TimeValue t) const {
  return pblock ? ViewportMode(std::clamp(pblock->GetInt(pb_viewport_mode, t), 0, 3))
                : ViewportPlugin;
}

// ---- Playback ----------------------------------------------------------------------------

void VGSCapture::update(TimeValue t) {
  MSTR path;
  if (pblock) {
    const MaxSDK::AssetManagement::AssetUser &asset = pblock->GetAssetUser(pb_file, t);
    if (asset.GetId() != MaxSDK::AssetManagement::kInvalidId && !asset.GetFullFilePath(path))
      path = asset.GetFileName();
  }
  if (path != player_.path()) {
    player_.open(path);
    frame_.reset();
  }

  // Nothing to decode without a capture, or when only the box is drawn.
  if (!player_.isOpen() || (!rendering_ && viewportMode(t) == ViewportBox)) {
    frame_.reset();
    if (renderItem_)
      renderItem_->setFrame(nullptr, {});
    return;
  }

  Timeline line;
  line.phase = pblock->GetFloat(pb_phase, t);
  line.speed = pblock->GetFloat(pb_speed, t);
  line.loop = LoopMode(std::clamp(pblock->GetInt(pb_loop, t), 0, 3));

  CapturePlayer::Request request;
  request.seconds = player_.captureSeconds(line, t);
  request.playing = !rendering_ && GetCOREInterface()->IsAnimPlaying();
  const int ticksPerFrame = std::max(1, GetTicksPerFrame());
  const int ahead = request.playing ? std::max(1, int(std::ceil(LookaheadSeconds * GetFrameRate())))
                                    : 2;
  for (int k = 1; k <= ahead; ++k)
    request.upcoming.push_back(player_.captureSeconds(line, t + k * ticksPerFrame));

  // Renders always get every splat with its harmonics.
  if (rendering_) {
    request.density = 1.0f;
    request.harmonics = true;
  } else {
    request.density = viewportMode(t) == ViewportSparse ? SparseDensity : 1.0f;
    request.harmonics = pblock->GetInt(pb_sh, t) != 0 &&
                        !(request.playing && pblock->GetInt(pb_sh_playing, t) != 0);
  }
  request.unitsPerMetre = unitsPerMetre();

  frame_ = player_.fetch(request);
  if (!player_.error().empty())
    lastError_ = player_.error();

  if (renderItem_) {
    DisplaySettings settings;
    settings.harmonics = request.harmonics;
    settings.gain = std::exp2(pblock->GetFloat(pb_intensity, t));
    renderItem_->setFrame(frame_, settings);
  }
}

ObjectState VGSCapture::Eval(TimeValue t) {
  update(t);
  const ViewportMode mode = viewportMode(t);
  const bool native = rendering_ || mode == ViewportNative || mode == ViewportSparse;
  if (native) {
    if (Object *object = nativeFrame(t, true)) {
      // The object is reused for every evaluation of the same frame; its channels must
      // expire with the frame or the node would never be evaluated again.
      for (int channel = 0; channel < NUM_OBJ_CHANS; ++channel)
        object->SetChannelValidity(ChannelIndex(channel), Interval(t, t));
      return ObjectState(object);
    }
  } else if (native_) {
    retireNative();
  }
  return ObjectState(this);
}

Interval VGSCapture::ObjectValidity(TimeValue t) {
  return player_.isOpen() ? Interval(t, t) : FOREVER;
}

// ---- Native splats -----------------------------------------------------------------------

Object *VGSCapture::nativeFrame(TimeValue t, bool harmonics) {
  if (!frame_)
    return nullptr;
  // Renders: Harmonics picks whether the harmonics are evaluated for the render camera,
  // handed to the renderer to evaluate per ray, or left out, and Splats whether the splats
  // get the rasterizer's filter for the camera. Without a camera to work from (a parallel
  // one, say), both fall back to handing the splats over as stored. The viewport's native
  // splats are as stored, with their harmonics per ray.
  const RenderHarmonics mode =
      rendering_ && pblock
          ? RenderHarmonics(std::clamp(pblock->GetInt(pb_render_harmonics, t), 0, 2))
          : HarmonicsPerRay;
  harmonics = harmonics && frame_->shCoefficients > 0 && mode != HarmonicsOff;
  const bool wantsFilter =
      rendering_ && pblock && pblock->GetInt(pb_render_splats, t) == RenderFiltered;
  const bool wantsCamera = rendering_ && harmonics && mode == HarmonicsFromCamera;

  RenderView view;
  Matrix3 objectToWorld;
  if ((wantsFilter || wantsCamera) && renderView_.valid()) {
    if (INode *node = GetCOREInterface7()->FindNodeFromBaseObject(this)) {
      view = renderView_;
      objectToWorld = node->GetObjectTM(t);
    }
  }
  const bool filter = wantsFilter && view.valid();
  const bool fromCamera = wantsCamera && view.valid();
  // The exposure everywhere; renders also undo the frame buffer's view transform.
  const SplatGrade grade(pblock ? pblock->GetFloat(pb_intensity, t) : 0.0f,
                         rendering_ ? renderInverse_ : nullptr);

  if (native_ && nativeSerial_ == frame_->serial && nativeHarmonics_ == harmonics &&
      nativeView_ == view && (!view.valid() || nativeObjectToWorld_ == objectToWorld) &&
      nativeFiltered_ == filter && nativeFromCamera_ == fromCamera && nativeGrade_ == grade)
    return native_;

  std::string error;
  FilteredSplats filtered;
  if (filter)
    filtered = filterSplats(*frame_, objectToWorld, view);
  Viewpoint viewpoint;
  if (fromCamera)
    viewpoint = viewpointOf(view, objectToWorld);
  Object *built = buildNativePoints(*frame_, harmonics, filter ? &filtered : nullptr, grade,
                                    fromCamera ? &viewpoint : nullptr, error);
  if (!built) {
    lastError_ = error;
    return nullptr;
  }
  // The object stays ours: locked so the pipeline does not delete it, as compound objects
  // do with the objects they hand over.
  built->LockChannels(ALL_CHANNELS);
  built->LockObject();
  retireNative();
  native_ = built;
  nativeSerial_ = frame_->serial;
  nativeHarmonics_ = harmonics;
  nativeView_ = view;
  nativeObjectToWorld_ = objectToWorld;
  nativeFiltered_ = filter;
  nativeFromCamera_ = fromCamera;
  nativeGrade_ = grade;
  ++nativeBuildCount_;
  if (filter)
    ++filteredBuildCount_;
  return native_;
}

void VGSCapture::retireNative() {
  releaseObject(previousNative_);
  previousNative_ = native_;
  native_ = nullptr;
  nativeSerial_ = 0;
}

void VGSCapture::releaseNative() {
  releaseObject(native_);
  releaseObject(previousNative_);
  nativeSerial_ = 0;
}

// ---- Rendering ---------------------------------------------------------------------------

void VGSCapture::onRenderNotification(void *param, NotifyInfo *info) {
  auto *capture = static_cast<VGSCapture *>(param);
  if (!capture || !info)
    return;
  if (info->intcode == NOTIFY_PRE_RENDER) {
    capture->beginRender(GetNotifyParam<NOTIFY_PRE_RENDER>(info));
  } else if (info->intcode == NOTIFY_POST_RENDER) {
    capture->endRender();
  } else if (info->intcode == NOTIFY_PRE_RENDERFRAME) {
    // Arnold reports no projection here; the view the render started with stays.
    const RenderGlobalContext *context = GetNotifyParam<NOTIFY_PRE_RENDERFRAME>(info);
    if (context && !context->inMtlEdit) {
      const RenderView view = renderViewFrom(*context);
      if (view.valid())
        capture->setRenderView(view);
    }
  }
}

void VGSCapture::beginRender(const RendParams *params) {
  // Renderers read the scene before they report their camera with each frame, so the
  // splats are filtered from the start for the camera the render was started with.
  const RenderView view = expectedRenderView(GetCOREInterface()->GetTime(), params);
  if (rendering_) {
    if (params)
      setRenderView(view);
    return;
  }
  rendering_ = true;
  ++renderCount_;
  renderView_ = view;
  if (pblock && pblock->GetInt(pb_invert_view, GetCOREInterface()->GetTime()) != 0)
    renderInverse_ = InverseViewTable::forFrameBuffer();
  NotifyDependents(FOREVER, PART_ALL, REFMSG_CHANGE);
}

void VGSCapture::setRenderView(const RenderView &view) {
  if (!rendering_ || view == renderView_)
    return;
  renderView_ = view;
  NotifyDependents(FOREVER, PART_ALL, REFMSG_CHANGE);
}

void VGSCapture::endRender() {
  if (!rendering_)
    return;
  rendering_ = false;
  renderView_ = {};
  renderInverse_.reset();
  NotifyDependents(FOREVER, PART_ALL, REFMSG_CHANGE);
  releaseNative();
}

int VGSCapture::RenderBegin(TimeValue, ULONG flags) {
  if (!(flags & RENDERBEGIN_IN_MEDIT))
    beginRender(nullptr);
  return 1;
}

int VGSCapture::RenderEnd(TimeValue) {
  endRender();
  return 1;
}

// ---- Rollout commands --------------------------------------------------------------------

void VGSCapture::reload() {
  player_.close();
  frame_.reset();
  lastError_.clear();
  NotifyDependents(FOREVER, PART_ALL, REFMSG_CHANGE);
  GetCOREInterface()->RedrawViews(GetCOREInterface()->GetTime());
}

void VGSCapture::fitScene() {
  Interface *ip = GetCOREInterface();
  update(ip->GetTime());
  const vgsb_info info = player_.info();
  if (info.duration <= 0 && info.frame_count <= 1)
    return;
  if (info.frame_rate > 0)
    SetFrameRate(std::max(1, int(std::lround(info.frame_rate))));
  const float speed = std::max(0.01f, std::fabs(pblock->GetFloat(pb_speed, 0)));
  const double remaining = info.duration * (1.0 - double(pblock->GetFloat(pb_phase, 0))) / speed;
  ip->SetAnimRange(Interval(0, std::max(SecToTicks(remaining), GetTicksPerFrame())));
  ip->RedrawViews(ip->GetTime());
}

MSTR VGSCapture::details() {
  if (!player_.isOpen())
    update(GetCOREInterface()->GetTime());
  if (!player_.isOpen())
    return describe();

  const vgsb_info info = player_.info();
  MSTR text;
  auto addLine = [&text](const MSTR &line) {
    if (line.isNull())
      return;
    if (!text.isNull())
      text += _M("\r\n");
    text += line;
  };
  auto has = [](const char *s) { return s && *s; };
  auto join = [](MSTR first, const MSTR &separator, const MSTR &second) {
    if (second.isNull())
      return first;
    return first.isNull() ? second : first + separator + second;
  };

  addLine(has(info.title) ? fromUtf8(info.title) : MSTR(_M("Untitled capture")));
  addLine(join(fromUtf8(info.author), _M(", "), fromUtf8(info.studio)));
  addLine(join(fromUtf8(info.project), _M(", "),
               has(info.take) ? MSTR(_M("take ")) + fromUtf8(info.take) : MSTR()));
  if (has(info.copyright))
    addLine(MSTR(_M("© ")) + fromUtf8(info.copyright));

  MSTR line;
  if (info.frame_count > 1) {
    line.printf(_M("%.2f s, %llu frames at %.3g fps"), info.duration,
                (unsigned long long)info.frame_count, info.frame_rate);
    addLine(line);
    static const MCHAR *playback[] = {_M("Plays once"), _M("Loops"), _M("Ping-pongs")};
    if (info.playback_mode >= 0 && info.playback_mode <= 2)
      addLine(playback[info.playback_mode]);
  } else {
    addLine(_M("Still (one frame)"));
  }
  line.printf(_M("%llu splats, SH %u"), (unsigned long long)info.max_splats, info.sh_degree);
  addLine(line);
  line.printf(_M("%.2f x %.2f x %.2f m"), info.bounds[3] - info.bounds[0],
              info.bounds[4] - info.bounds[1], info.bounds[5] - info.bounds[2]);
  addLine(line);

  const std::filesystem::path path(player_.path().data());
  std::error_code error;
  const auto bytes = std::filesystem::file_size(path, error);
  line = path.filename().wstring().c_str();
  if (!error) {
    MSTR size;
    size.printf(_M(", %.1f MB"), double(bytes) / (1024.0 * 1024.0));
    line += size;
  }
  addLine(line);
  if (!lastError_.empty())
    addLine(fromUtf8(lastError_.c_str()));
  return text;
}

void VGSCapture::refreshInfo() {
  if (!pblock)
    return;
  if (IParamMap2 *map = pblock->GetMap(map_info))
    SetDlgItemText(map->GetHWnd(), IDC_INFO, details().data());
}

// ---- Scripting and tests -----------------------------------------------------------------

MSTR VGSCapture::describe() {
  if (!player_.isOpen())
    update(GetCOREInterface()->GetTime());
  if (!player_.isOpen()) {
    const std::string &error = player_.error().empty() ? lastError_ : player_.error();
    if (error.empty())
      return GetString(IDS_NO_CAPTURE);
    return MSTR(_M("Error: ")) + fromUtf8(error.c_str());
  }
  const vgsb_info info = player_.info();
  MSTR text;
  text.printf(_M("%s\r\n%.2f s at %.3g fps\r\n%llu splats max, SH %u"),
              info.title && *info.title ? fromUtf8(info.title).data() : _M("Untitled capture"),
              info.duration, info.frame_rate, (unsigned long long)info.max_splats,
              info.sh_degree);
  if (!lastError_.empty())
    text += MSTR(_M("\r\n")) + fromUtf8(lastError_.c_str());
  return text;
}

MSTR VGSCapture::frameAt(TimeValue t) {
  update(t);
  MSTR text;
  if (frame_)
    text.printf(_M("%.4f %llu %d"), frame_->seconds, (unsigned long long)frame_->count,
                frame_->shCoefficients);
  return text;
}

int VGSCapture::nativeTest(TimeValue t, bool harmonics, MSTR &error) {
  update(t);
  if (!frame_) {
    error = _M("no frame");
    return -1;
  }
  std::string why;
  const DWORD start = GetTickCount();
  Object *object = buildNativePoints(*frame_, harmonics, nullptr, SplatGrade(), nullptr, why);
  const int elapsed = int(GetTickCount() - start);
  if (!object) {
    error = fromUtf8(why.c_str());
    return -1;
  }
  object->MaybeAutoDelete();
  return elapsed;
}

MSTR VGSCapture::renderStats() {
  MSTR text;
  text.printf(_M("%d %d %d %s"), renderCount_, nativeBuildCount_, filteredBuildCount_,
              fromUtf8(lastError_.c_str()).data());
  return text;
}

INode *VGSCapture::snapshot(INode *node, TimeValue t, bool harmonics, MSTR &error) {
  update(t);
  if (!frame_ || !node) {
    error = _M("no frame");
    return nullptr;
  }
  std::string why;
  // As the viewport shows it: with the exposure, without the render's view transform.
  const SplatGrade grade(pblock ? pblock->GetFloat(pb_intensity, t) : 0.0f);
  Object *object = buildNativePoints(*frame_, harmonics, nullptr, grade, nullptr, why);
  if (!object) {
    error = fromUtf8(why.c_str());
    return nullptr;
  }
  Interface *ip = GetCOREInterface();
  INode *created = ip->CreateObjectNode(object);
  if (!created) {
    object->MaybeAutoDelete();
    error = _M("could not create a node");
    return nullptr;
  }
  MSTR name = node->GetName();
  name += _M("_Snapshot");
  ip->MakeNameUnique(name);
  created->SetName(name);
  created->SetNodeTM(t, node->GetObjectTM(t));
  return created;
}

// ---- Bounds and picking ------------------------------------------------------------------

Box3 VGSCapture::captureBounds() {
  const vgsb_info info = player_.info();
  if (!player_.isOpen() || info.bounds[3] < info.bounds[0]) {
    if (frame_ && frame_->count > 0)
      return frame_->bounds();
    return Box3(Point3(-10.0f, -10.0f, -10.0f), Point3(10.0f, 10.0f, 10.0f));
  }
  Box3 box;
  box.Init();
  const float scale = unitsPerMetre();
  for (int corner = 0; corner < 8; ++corner) {
    const float x = float(info.bounds[(corner & 1) ? 3 : 0]);
    const float y = float(info.bounds[(corner & 2) ? 4 : 1]);
    const float z = float(info.bounds[(corner & 4) ? 5 : 2]);
    box += captureToObject(x, y, z) * scale;
  }
  return box;
}

void VGSCapture::GetLocalBoundBox(TimeValue, INode *, ViewExp *, Box3 &box) {
  box = captureBounds();
}

void VGSCapture::GetWorldBoundBox(TimeValue t, INode *inode, ViewExp *, Box3 &box) {
  box = captureBounds() * inode->GetObjectTM(t);
}

void VGSCapture::GetDeformBBox(TimeValue, Box3 &box, Matrix3 *tm, BOOL) {
  box = captureBounds();
  if (tm)
    box = box * (*tm);
}

int VGSCapture::HitTest(TimeValue t, INode *inode, int type, int crossing, int, IPoint2 *p,
                        ViewExp *vpt) {
  if (!vpt || !vpt->IsAlive() || !inode)
    return 0;
  GraphicsWindow *gw = vpt->getGW();
  HitRegion region;
  MakeHitRegion(region, type, crossing, 4, p);
  const DWORD limits = gw->getRndLimits();
  gw->setRndLimits((limits | GW_PICK) & ~GW_ILLUM);
  gw->setHitRegion(&region);
  gw->setTransform(inode->GetObjectTM(t));
  gw->clearHitCode();

  int hit = 0;
  const FramePtr frame = frame_;
  if (frame && frame->count > 0) {
    // A sample of the splat centres is enough to pick the capture.
    const size_t step = std::max<size_t>(1, frame->count / 20000);
    for (size_t i = 0; i < frame->count && !hit; i += step) {
      Point3 centre(frame->positions[i * 3], frame->positions[i * 3 + 1], frame->positions[i * 3 + 2]);
      gw->marker(&centre, POINT_MRKR);
      hit = gw->checkHitCode();
    }
  } else {
    // Nothing decoded: the bounding box's edges.
    static const int edges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                     {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    const Box3 box = captureBounds();
    for (int e = 0; e < 12 && !hit; ++e) {
      Point3 line[3] = {box[edges[e][0]], box[edges[e][1]]}; // polyline() needs count + 1
      gw->polyline(2, line, nullptr, nullptr, FALSE, nullptr);
      hit = gw->checkHitCode();
    }
  }
  gw->setRndLimits(limits);
  return hit;
}

// ---- Viewport ----------------------------------------------------------------------------

bool VGSCapture::PrepareDisplay(const MaxSDK::Graphics::UpdateDisplayContext &context) {
  if (!renderItem_) {
    MaxSDK::Graphics::DeviceCaps caps;
    MaxSDK::Graphics::GetIDisplayManager()->GetDeviceCaps(caps);
    if (caps.FeatureLevel < MaxSDK::Graphics::Level5_0)
      return false;
    renderItem_ = new SplatRenderItem();
    update(context.GetDisplayTime());
  }
  return true;
}

bool VGSCapture::UpdatePerNodeItems(const MaxSDK::Graphics::UpdateDisplayContext &context,
                                    MaxSDK::Graphics::UpdateNodeContext &,
                                    MaxSDK::Graphics::IRenderItemContainer &items) {
  MaxSDK::Graphics::CustomRenderItemHandle handle;
  handle.Initialize();
  // Gizmo items are drawn after the scene and the home grid, in display space, which is
  // what SplatRenderItem relies on. The item is deliberately not flagged transparent:
  // Nitrous would then draw it with order-independent transparency instead of the
  // item's own sorted blending.
  handle.SetVisibilityGroup(MaxSDK::Graphics::RenderItemVisible_Gizmo);
  if (viewportMode(context.GetDisplayTime()) == ViewportBox) {
    handle.SetCustomImplementation(new BoxRenderItem(captureBounds()));
  } else {
    if (!renderItem_)
      return false;
    handle.SetCustomImplementation(renderItem_.GetPointer());
  }
  items.AddRenderItem(handle);
  return true;
}

} // namespace vgs
