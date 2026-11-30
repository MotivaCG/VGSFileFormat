// VGSTools: a MAXScript interface for scripts and tests.
//
//   VGSTools.describe $          title, duration, frame rate, splats and SH degree
//   VGSTools.frameAt $ 10        "<seconds> <splats> <sh coefficients>" at frame 10
//   VGSTools.nativeTest $ 10 true    milliseconds to build the native splats, -1 on failure
//   VGSTools.lastError()         why the last nativeTest failed
//   VGSTools.renderStats $       "<renders started> <native frames built> <filtered> <last error>"
//   VGSTools.snapshot $ 10 true  a new Editable_Point node with frame 10 as native splats
#include "VGSCapture.h"

#include <iFnPub.h>

namespace vgs {

namespace {

constexpr Interface_ID ToolsInterfaceID(0x3a7b51c2, 0x6e0d4f93);

VGSCapture *captureOf(INode *node) {
  if (!node)
    return nullptr;
  Object *object = node->GetObjectRef() ? node->GetObjectRef()->FindBaseObject() : nullptr;
  if (!object || object->ClassID() != VGSCaptureClassID)
    return nullptr;
  return static_cast<VGSCapture *>(object);
}

MSTR lastToolError;

class VGSTools : public FPStaticInterface {
public:
  DECLARE_DESCRIPTOR(VGSTools)
  enum { fn_describe, fn_frameAt, fn_nativeTest, fn_lastError, fn_renderStats, fn_snapshot };

  BEGIN_FUNCTION_MAP
    FN_1(fn_describe, TYPE_TSTR_BV, describe, TYPE_INODE)
    FN_2(fn_frameAt, TYPE_TSTR_BV, frameAt, TYPE_INODE, TYPE_TIMEVALUE)
    FN_3(fn_nativeTest, TYPE_INT, nativeTest, TYPE_INODE, TYPE_TIMEVALUE, TYPE_BOOL)
    FN_0(fn_lastError, TYPE_TSTR_BV, lastError)
    FN_1(fn_renderStats, TYPE_TSTR_BV, renderStats, TYPE_INODE)
    FN_3(fn_snapshot, TYPE_INODE, snapshot, TYPE_INODE, TYPE_TIMEVALUE, TYPE_BOOL)
  END_FUNCTION_MAP

  MSTR describe(INode *node) {
    VGSCapture *capture = captureOf(node);
    return capture ? capture->describe() : MSTR(_M("not a VGS Capture"));
  }
  MSTR frameAt(INode *node, TimeValue t) {
    VGSCapture *capture = captureOf(node);
    return capture ? capture->frameAt(t) : MSTR();
  }
  int nativeTest(INode *node, TimeValue t, BOOL harmonics) {
    VGSCapture *capture = captureOf(node);
    if (!capture) {
      lastToolError = _M("not a VGS Capture");
      return -1;
    }
    MSTR error;
    const int ms = capture->nativeTest(t, harmonics != FALSE, error);
    lastToolError = error;
    return ms;
  }
  MSTR lastError() { return lastToolError; }
  INode *snapshot(INode *node, TimeValue t, BOOL harmonics) {
    VGSCapture *capture = captureOf(node);
    if (!capture) {
      lastToolError = _M("not a VGS Capture");
      return nullptr;
    }
    MSTR error;
    INode *created = capture->snapshot(node, t, harmonics != FALSE, error);
    lastToolError = error;
    return created;
  }
  MSTR renderStats(INode *node) {
    VGSCapture *capture = captureOf(node);
    return capture ? capture->renderStats() : MSTR();
  }
};

VGSTools tools(ToolsInterfaceID, _T("VGSTools"), 0, nullptr, FP_CORE,
    VGSTools::fn_describe, _T("describe"), 0, TYPE_TSTR_BV, 0, 1,
        _T("node"), 0, TYPE_INODE,
    VGSTools::fn_frameAt, _T("frameAt"), 0, TYPE_TSTR_BV, 0, 2,
        _T("node"), 0, TYPE_INODE,
        _T("time"), 0, TYPE_TIMEVALUE,
    VGSTools::fn_nativeTest, _T("nativeTest"), 0, TYPE_INT, 0, 3,
        _T("node"), 0, TYPE_INODE,
        _T("time"), 0, TYPE_TIMEVALUE,
        _T("harmonics"), 0, TYPE_BOOL,
    VGSTools::fn_lastError, _T("lastError"), 0, TYPE_TSTR_BV, 0, 0,
    VGSTools::fn_renderStats, _T("renderStats"), 0, TYPE_TSTR_BV, 0, 1,
        _T("node"), 0, TYPE_INODE,
    VGSTools::fn_snapshot, _T("snapshot"), 0, TYPE_INODE, 0, 3,
        _T("node"), 0, TYPE_INODE,
        _T("time"), 0, TYPE_TIMEVALUE,
        _T("harmonics"), 0, TYPE_BOOL,
    p_end);

} // namespace

} // namespace vgs
