#include "BoxRenderItem.h"

#include <Graphics/DrawContext.h>
#include <inode.h>

namespace vgs {

void BoxRenderItem::Realize(MaxSDK::Graphics::DrawContext &drawContext) {
  ClearLines();
  INode *node = drawContext.GetCurrentNode();
  if (node && !box_.IsEmpty()) {
    Color colour(node->GetWireColor());
    if (node->Selected())
      colour = GetSelColor();
    else if (node->IsFrozen())
      colour = GetFreezeColor();

    // Box3 corners: bit 0 is x, bit 1 is y, bit 2 is z.
    static const int faces[2][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}};
    for (const auto &face : faces) {
      const Point3 loop[4] = {box_[face[0]], box_[face[1]], box_[face[2]], box_[face[3]]};
      AddLineStrip(loop, colour, 4, true, true);
    }
    for (int corner = 0; corner < 4; ++corner) {
      const Point3 edge[2] = {box_[corner], box_[corner + 4]};
      AddLineStrip(edge, colour, 2, false, true);
    }
  }
  SplineRenderItem::Realize(drawContext);
}

} // namespace vgs
