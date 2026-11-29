#include "CaptureParams.h"
#include "InfoPanel.h"
#include "VGSCapture.h"
#include "resource.h"

#include <AssetManagement/AssetType.h>
#include <iparamm2.h>

namespace vgs {

namespace {

class CaptureClassDesc : public ClassDesc2 {
public:
  int IsPublic() override { return TRUE; }
  void *Create(BOOL) override { return new VGSCapture(); }
  const TCHAR *ClassName() override { return GetString(IDS_CLASS_NAME); }
  const TCHAR *NonLocalizedClassName() override { return _T("VGS Capture"); }
  SClass_ID SuperClassID() override { return GEOMOBJECT_CLASS_ID; }
  Class_ID ClassID() override { return VGSCaptureClassID; }
  const TCHAR *Category() override { return GetString(IDS_CATEGORY); }
  const TCHAR *InternalName() override { return _T("VGSCapture"); }
  HINSTANCE HInstance() override { return hInstance; }
};

CaptureClassDesc classDesc;

FPInterfaceDesc modesDesc(
    CaptureModesInterfaceID, _T("VGSCaptureModes"), 0, &classDesc, FP_MIXIN,
    properties,
        ICaptureModes::fn_getViewportRendering, ICaptureModes::fn_setViewportRendering,
            _T("viewportRendering"), 0, TYPE_ENUM, ICaptureModes::enum_viewportRendering,
        ICaptureModes::fn_getLoop, ICaptureModes::fn_setLoop,
            _T("loop"), 0, TYPE_ENUM, ICaptureModes::enum_loop,
    enums,
        ICaptureModes::enum_viewportRendering, 4,
            _T("plugin"), int(ViewportPlugin),
            _T("native"), int(ViewportNative),
            _T("sparse"), int(ViewportSparse),
            _T("box"), int(ViewportBox),
        ICaptureModes::enum_loop, 4,
            _T("fromCapture"), int(LoopMode::FromCapture),
            _T("noLoop"), int(LoopMode::None),
            _T("loop"), int(LoopMode::Loop),
            _T("pingPong"), int(LoopMode::PingPong),
    p_end);

VGSCapture *ownerOf(IParamMap2 *map) {
  IParamBlock2 *block = map ? map->GetParamBlock() : nullptr;
  return block ? static_cast<VGSCapture *>(block->GetOwner()) : nullptr;
}

class CaptureRollout : public ParamMap2UserDlgProc {
public:
  INT_PTR DlgProc(TimeValue, IParamMap2 *map, HWND, UINT msg, WPARAM wParam, LPARAM) override {
    if (msg == WM_INITDIALOG)
      return TRUE;
    VGSCapture *capture = ownerOf(map);
    if (!capture || msg != WM_COMMAND)
      return FALSE;
    switch (LOWORD(wParam)) {
    case IDC_RELOAD:
      capture->reload();
      capture->refreshInfo();
      return TRUE;
    case IDC_FIT_SCENE:
      capture->fitScene();
      return TRUE;
    }
    return FALSE;
  }
  void DeleteThis() override {}
};

class InfoRollout : public ParamMap2UserDlgProc {
public:
  INT_PTR DlgProc(TimeValue, IParamMap2 *map, HWND hWnd, UINT msg, WPARAM wParam,
                  LPARAM lParam) override {
    switch (msg) {
    case WM_INITDIALOG:
      if (VGSCapture *capture = ownerOf(map))
        SetDlgItemText(hWnd, IDC_INFO, capture->details().data());
      return TRUE;
    case WM_DRAWITEM:
      if (wParam == IDC_LOGO) {
        drawLogo(*reinterpret_cast<const DRAWITEMSTRUCT *>(lParam));
        return TRUE;
      }
      break;
    }
    return FALSE;
  }
  void Update(TimeValue, Interval &, IParamMap2 *map) override {
    if (VGSCapture *capture = ownerOf(map))
      SetDlgItemText(map->GetHWnd(), IDC_INFO, capture->details().data());
  }
  void DeleteThis() override {}
};

CaptureRollout captureRollout;
InfoRollout infoRollout;

constexpr int TimeLimit = 1 << 30;

ParamBlockDesc2 paramBlockDesc(
    0, _T("params"), 0, &classDesc, P_AUTO_CONSTRUCT + P_AUTO_UI + P_MULTIMAP, 0,
    3,
    map_capture, IDD_CAPTURE, IDS_CAPTURE_ROLLOUT, 0, 0, &captureRollout,
    map_viewport, IDD_VIEWPORT, IDS_VIEWPORT_ROLLOUT, 0, 0, nullptr,
    map_info, IDD_INFO, IDS_INFO_ROLLOUT, 0, 0, &infoRollout,

    pb_file, _T("file"), TYPE_FILENAME, 0, IDS_FILE,
        p_ui, map_capture, TYPE_FILEOPENBUTTON, IDC_FILE_BUTTON,
        p_caption, IDS_OPEN_CAPTION,
        p_file_types, IDS_FILE_TYPES,
        p_assetTypeID, MaxSDK::AssetManagement::kOtherAsset,
        p_end,
    pb_phase, _T("phase"), TYPE_FLOAT, P_ANIMATABLE, IDS_PHASE,
        p_default, 0.0f,
        p_range, 0.0f, 1.0f,
        p_ui, map_capture, TYPE_SPINNER, EDITTYPE_FLOAT, IDC_PHASE_EDIT, IDC_PHASE_SPIN, 0.01f,
        p_end,
    pb_start, _T("startFrame"), TYPE_TIMEVALUE, 0, IDS_START,
        p_default, 0,
        p_range, -TimeLimit, TimeLimit,
        p_ui, map_capture, TYPE_SPINNER, EDITTYPE_TIME, IDC_START_EDIT, IDC_START_SPIN, SPIN_AUTOSCALE,
        p_end,
    pb_speed, _T("speed"), TYPE_FLOAT, P_ANIMATABLE, IDS_SPEED,
        p_default, 1.0f,
        p_range, -100.0f, 100.0f,
        p_ui, map_capture, TYPE_SPINNER, EDITTYPE_FLOAT, IDC_SPEED_EDIT, IDC_SPEED_SPIN, 0.01f,
        p_end,
    pb_loop, _T("loopIndex"), TYPE_INT, 0, IDS_LOOP,
        p_default, int(LoopMode::FromCapture),
        p_ui, map_capture, TYPE_INT_COMBOBOX, IDC_LOOP_COMBO, 4,
            IDS_LOOP_CAPTURE, IDS_LOOP_NONE, IDS_LOOP_LOOP, IDS_LOOP_PINGPONG,
        p_vals, int(LoopMode::FromCapture), int(LoopMode::None), int(LoopMode::Loop),
            int(LoopMode::PingPong),
        p_end,
    pb_viewport_mode, _T("viewportRenderingIndex"), TYPE_INT, 0, IDS_VIEWPORT_MODE,
        p_default, int(ViewportPlugin),
        p_ui, map_viewport, TYPE_INT_COMBOBOX, IDC_VIEWPORT_MODE_COMBO, 4,
            IDS_VIEWPORT_PLUGIN, IDS_VIEWPORT_NATIVE, IDS_VIEWPORT_SPARSE, IDS_VIEWPORT_BOX,
        p_vals, int(ViewportPlugin), int(ViewportNative), int(ViewportSparse), int(ViewportBox),
        p_end,
    pb_density, _T("viewportDensity"), TYPE_FLOAT, 0, IDS_DENSITY,
        p_default, 1.0f,
        p_range, 0.01f, 1.0f,
        p_ui, map_viewport, TYPE_SPINNER, EDITTYPE_FLOAT, IDC_DENSITY_EDIT, IDC_DENSITY_SPIN, 0.01f,
        p_end,
    pb_splat_scale, _T("splatScale"), TYPE_FLOAT, 0, IDS_SPLAT_SCALE,
        p_default, 1.0f,
        p_range, 0.01f, 10.0f,
        p_ui, map_viewport, TYPE_SPINNER, EDITTYPE_FLOAT, IDC_SPLAT_SCALE_EDIT, IDC_SPLAT_SCALE_SPIN, 0.01f,
        p_end,
    pb_sh, _T("harmonics"), TYPE_BOOL, 0, IDS_SH,
        p_default, TRUE,
        p_ui, map_viewport, TYPE_SINGLECHECKBOX, IDC_SH_CHECK,
        p_end,
    pb_sh_playing, _T("harmonicsOffWhilePlaying"), TYPE_BOOL, 0, IDS_SH_PLAYING,
        p_default, TRUE,
        p_ui, map_viewport, TYPE_SINGLECHECKBOX, IDC_SH_PLAYING_CHECK,
        p_end,
    p_end);

} // namespace

ParamBlockDesc2 &captureParamBlockDesc() { return paramBlockDesc; }

FPInterfaceDesc *ICaptureModes::GetDesc() { return &modesDesc; }

} // namespace vgs

ClassDesc2 *GetVGSCaptureDesc() { return &vgs::classDesc; }
