// The capture's bounding box as a viewport item, drawn in the node's wire colour.
#pragma once

#include <max.h>
#include <Graphics/Utilities/SplineRenderItem.h>

namespace vgs {

class BoxRenderItem : public MaxSDK::Graphics::Utilities::SplineRenderItem {
public:
  explicit BoxRenderItem(const Box3 &box) : box_(box) {}

  void Realize(MaxSDK::Graphics::DrawContext &drawContext) override;

private:
  Box3 box_;
};

} // namespace vgs
