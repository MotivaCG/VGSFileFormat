#include "InfoPanel.h"
#include "plugin.h"
#include "resource.h"

#include <algorithm>
#include <memory>

#include <objidl.h>
#include <shlwapi.h>
// GDI+ uses min and max, which NOMINMAX takes away.
namespace Gdiplus {
using std::max;
using std::min;
} // namespace Gdiplus
#include <gdiplus.h>

namespace vgs {

namespace {

ULONG_PTR gdiplusToken = 0;
std::unique_ptr<Gdiplus::Bitmap> logo;
bool loadTried = false;

Gdiplus::Bitmap *loadLogo() {
  if (loadTried)
    return logo.get();
  loadTried = true;
  Gdiplus::GdiplusStartupInput input;
  if (Gdiplus::GdiplusStartup(&gdiplusToken, &input, nullptr) != Gdiplus::Ok) {
    gdiplusToken = 0;
    return nullptr;
  }
  HRSRC found = FindResource(hInstance, MAKEINTRESOURCE(IDR_LOGO), RT_RCDATA);
  HGLOBAL loaded = found ? LoadResource(hInstance, found) : nullptr;
  const void *bytes = loaded ? LockResource(loaded) : nullptr;
  const DWORD size = found ? SizeofResource(hInstance, found) : 0;
  if (!bytes || size == 0)
    return nullptr;
  IStream *stream = SHCreateMemStream(static_cast<const BYTE *>(bytes), size);
  if (!stream)
    return nullptr;
  logo.reset(Gdiplus::Bitmap::FromStream(stream));
  stream->Release();
  if (logo && logo->GetLastStatus() != Gdiplus::Ok)
    logo.reset();
  return logo.get();
}

} // namespace

void drawLogo(const DRAWITEMSTRUCT &item) {
  const RECT &box = item.rcItem;
  // The rollout's own background: what it gives its static text.
  HBRUSH background = reinterpret_cast<HBRUSH>(SendMessage(
      GetParent(item.hwndItem), WM_CTLCOLORSTATIC, reinterpret_cast<WPARAM>(item.hDC),
      reinterpret_cast<LPARAM>(item.hwndItem)));
  FillRect(item.hDC, &box, background ? background : GetCustSysColorBrush(COLOR_BTNFACE));
  Gdiplus::Bitmap *image = loadLogo();
  if (!image)
    return;
  const float boxWidth = float(box.right - box.left), boxHeight = float(box.bottom - box.top);
  const float imageWidth = float(image->GetWidth()), imageHeight = float(image->GetHeight());
  if (boxWidth <= 0 || boxHeight <= 0 || imageWidth <= 0 || imageHeight <= 0)
    return;
  const float scale = std::min(boxWidth / imageWidth, boxHeight / imageHeight);
  const float width = imageWidth * scale, height = imageHeight * scale;
  Gdiplus::Graphics graphics(item.hDC);
  graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
  graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
  graphics.DrawImage(image, Gdiplus::RectF(float(box.left) + (boxWidth - width) / 2,
                                           float(box.top) + (boxHeight - height) / 2, width,
                                           height));
}

void releaseLogo() {
  logo.reset();
  if (gdiplusToken)
    Gdiplus::GdiplusShutdown(gdiplusToken);
  gdiplusToken = 0;
  loadTried = false;
}

} // namespace vgs
