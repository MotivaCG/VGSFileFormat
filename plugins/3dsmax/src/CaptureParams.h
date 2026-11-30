// The VGS Capture object's parameters, rollouts and MAXScript interface.
#pragma once

#include <iparamb2.h>
#include <ifnpub.h>

namespace vgs {

// Parameter IDs are saved with scenes: never renumber or reuse one.
enum CaptureParam : ParamID {
  pb_file = 0,
  pb_phase = 1,
  pb_speed = 3,
  pb_loop = 4,
  pb_sh = 7,
  pb_sh_playing = 8,
  pb_viewport_mode = 13,
  pb_render_splats = 14,
};

/** Rollouts, in the order they are shown. */
enum CaptureMap { map_capture, map_viewport, map_info };

/** What draws the capture in the viewport. Saved with scenes: append only. */
enum ViewportRendering { ViewportPlugin = 0, ViewportNative = 1, ViewportBox = 2, ViewportSparse = 3 };

/** How renders get the splats: filtered for the render camera as the viewport draws them,
 * or as stored. Saved with scenes: append only. */
enum RenderSplats { RenderFiltered = 0, RenderOriginal = 1 };

/** Fraction of the splats drawn in Sparse mode. */
constexpr float SparseDensity = 0.01f;

ParamBlockDesc2 &captureParamBlockDesc();

/**
 * Exposes the menu parameters to MAXScript by name (c.viewportRendering = #native) rather
 * than as the parameter block's integer indices.
 */
constexpr Interface_ID CaptureModesInterfaceID(0x5b2e7c41, 0x19d3a6f8);

class ICaptureModes : public FPMixinInterface {
public:
  // Not named FunctionID: that would shadow the SDK type in _dispatch_fn's signature.
  enum FnID {
    fn_getViewportRendering,
    fn_setViewportRendering,
    fn_getLoop,
    fn_setLoop,
    fn_getRenderSplats,
    fn_setRenderSplats,
  };
  enum EnumIDs { enum_viewportRendering, enum_loop, enum_renderSplats };

  BEGIN_FUNCTION_MAP
    PROP_FNS(fn_getViewportRendering, scriptViewportRendering, fn_setViewportRendering,
             setScriptViewportRendering, TYPE_ENUM);
    PROP_FNS(fn_getLoop, scriptLoop, fn_setLoop, setScriptLoop, TYPE_ENUM);
    PROP_FNS(fn_getRenderSplats, scriptRenderSplats, fn_setRenderSplats, setScriptRenderSplats,
             TYPE_ENUM);
  END_FUNCTION_MAP

  FPInterfaceDesc *GetDesc() override;

  virtual int scriptViewportRendering() = 0;
  virtual void setScriptViewportRendering(int mode) = 0;
  virtual int scriptLoop() = 0;
  virtual void setScriptLoop(int mode) = 0;
  virtual int scriptRenderSplats() = 0;
  virtual void setScriptRenderSplats(int mode) = 0;
};

} // namespace vgs
