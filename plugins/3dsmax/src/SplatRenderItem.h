// The viewport splat renderer: a Nitrous custom render item that draws one SplatFrame.
//
// For every view it sorts the splats back to front, evaluates their colour (including
// view-dependent spherical harmonics when enabled) and uploads one instance record per
// splat. Nothing is rebuilt while the frame, the view and the settings stay the same.
//
// The item belongs to the gizmo visibility group, whose output Nitrous writes to the
// screen without colour management. The capture's sRGB colours are therefore drawn and
// blended in display space, as the capture was trained and as Max's native splats show
// it. In the shaded group the target holds scene-linear values shown through the
// viewport's view transform (ACES by default), which a custom render item cannot blend
// in display space.
#pragma once

#include "CapturePlayer.h"

#include <Graphics/CustomRenderItemHandle.h>
#include <Graphics/HLSLMaterialHandle.h>
#include <Graphics/ICustomRenderItem.h>
#include <Graphics/IndexBufferHandle.h>
#include <Graphics/MaterialRequiredStreams.h>
#include <Graphics/RenderStates.h>
#include <Graphics/VertexBufferHandle.h>

#include <mutex>
#include <vector>

namespace vgs {

struct DisplaySettings {
  bool harmonics = true; // evaluate the frame's harmonics for the view
  float gain = 1.0f;     // exposure as a linear gain, 2^EV
  /** Whether the uploaded records still hold: the gain is a shader constant. */
  bool operator==(const DisplaySettings &other) const { return harmonics == other.harmonics; }
};

class SplatRenderItem : public MaxSDK::Graphics::ICustomRenderItem {
public:
  SplatRenderItem();
  ~SplatRenderItem() override;

  /** What to draw from now on; null draws nothing. */
  void setFrame(FramePtr frame, const DisplaySettings &settings);

  void Realize(MaxSDK::Graphics::DrawContext &drawContext) override;
  void Display(MaxSDK::Graphics::DrawContext &drawContext) override;
  size_t GetPrimitiveCount() const override;

private:
  bool ensureEffect();
  void rebuild(const SplatFrame &frame, const float worldView[16], const float projection[16]);

  std::mutex mutex_;
  FramePtr frame_;
  DisplaySettings settings_;

  bool effectTried_ = false;
  bool effectOk_ = false;
  MaxSDK::Graphics::HLSLMaterialHandle effect_;
  MaxSDK::Graphics::MaterialRequiredStreams format_;
  MaxSDK::Graphics::VertexBufferHandle quad_;
  MaxSDK::Graphics::IndexBufferHandle quadIndices_;
  MaxSDK::Graphics::VertexBufferHandle instances_;
  size_t instanceCapacity_ = 0;
  MaxSDK::Graphics::BlendState blend_;
  MaxSDK::Graphics::DepthStencilState depth_;
  MaxSDK::Graphics::BlendState noColour_;          // the depth pass writes no colour
  MaxSDK::Graphics::DepthStencilState depthWrite_; // and does write depth
  MaxSDK::Graphics::RasterizerState raster_;

  // What the instance buffer holds now.
  uint64_t builtSerial_ = 0;
  float builtView_[16] = {};
  DisplaySettings builtSettings_;
  size_t builtCount_ = 0;

  std::vector<uint32_t> order_, scratch_;
  std::vector<uint32_t> keys_, keyScratch_;
  std::vector<float> staging_;
};

} // namespace vgs
