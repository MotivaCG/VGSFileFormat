#include "SplatColour.h"

#include <ColorManagement/ColorConverter.h>
#include <ColorManagement/IColorPipeline.h>
#include <ColorManagement/IColorPipelineMgr.h>
#include <ColorManagement/IModeSettings.h>

#include <algorithm>
#include <cmath>

namespace vgs {

namespace {

/** Grid points per channel of the inverse table. */
constexpr int Size = 33;

/** The largest linear value the inverse may give. ACES's inverse reaches 16.3 at display
 * white (0.30 at mid grey, against 0.21 for sRGB alone); blended with darker splats in
 * sRGB, such values make thin white splats glow. 4 is ACES's 0.95 or so. */
constexpr float MaxLinear = 4.0f;

/** How far apart the samples of jacobian() are. */
constexpr float Step = 0.5f / float(Size - 1);

float decodeSrgb(float v) {
  return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}

float encodeSrgb(float v) {
  return v <= 0.0031308f ? 12.92f * v : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

float clamp01(float v) { return std::clamp(v, 0.0f, 1.0f); }

} // namespace

std::shared_ptr<const InverseViewTable> InverseViewTable::forFrameBuffer() {
  using namespace MaxSDK::ColorManagement;
  IColorPipelineMgr *manager = IColorPipelineMgr::GetInstance();
  if (!manager || manager->GetColorPipelineMode() == ColorPipelineMode::kUNMANAGED)
    return nullptr;
  std::unique_ptr<IColorPipeline> view =
      manager->GetDefaultViewingPipeline(DisplayViewTarget::kFRAME_BUFFER, true);
  std::unique_ptr<IColorPipeline> toLinear = manager->GetPipeline_RenderingSpaceToLinSRGB();
  if (!view || !toLinear)
    return nullptr;

  const size_t count = size_t(Size) * Size * Size;
  std::vector<Color> display(count), rendering(count);
  for (int b = 0, i = 0; b < Size; ++b)
    for (int g = 0; g < Size; ++g)
      for (int r = 0; r < Size; ++r, ++i)
        display[i] = Color(r, g, b) / float(Size - 1);
  auto table = std::make_shared<InverseViewTable>();
  table->values_.resize(count);
  view->GetColorConverter<Color, Color>()->ConvertLine(display.data(), rendering.data(), count);
  toLinear->GetColorConverter<Color, Color>()->ConvertLine(rendering.data(), table->values_.data(),
                                                           count);

  // A view that only encodes sRGB leaves nothing to undo.
  float largest = 0;
  for (size_t i = 0; i < count; ++i) {
    Color &value = table->values_[i];
    for (int c = 0; c < 3; ++c) {
      value[c] = std::clamp(value[c], 0.0f, MaxLinear);
      largest = std::max(largest, std::abs(encodeSrgb(value[c]) - display[i][c]));
    }
  }
  return largest < 0.002f ? nullptr : table;
}

Color InverseViewTable::lookup(const Color &display) const {
  float cell[3], t[3];
  int at[3];
  for (int c = 0; c < 3; ++c) {
    cell[c] = clamp01(display[c]) * float(Size - 1);
    at[c] = std::min(int(cell[c]), Size - 2);
    t[c] = cell[c] - float(at[c]);
  }
  auto value = [&](int dr, int dg, int db) -> const Color & {
    return values_[(size_t(at[2] + db) * Size + size_t(at[1] + dg)) * Size + size_t(at[0] + dr)];
  };
  Color out(0, 0, 0);
  for (int corner = 0; corner < 8; ++corner) {
    const int dr = corner & 1, dg = (corner >> 1) & 1, db = (corner >> 2) & 1;
    const float weight = (dr ? t[0] : 1 - t[0]) * (dg ? t[1] : 1 - t[1]) * (db ? t[2] : 1 - t[2]);
    out += weight * value(dr, dg, db);
  }
  return out;
}

SplatGrade::SplatGrade(float intensityEV, std::shared_ptr<const InverseViewTable> inverse)
    : gain_(std::exp2(intensityEV)), inverse_(std::move(inverse)) {}

Color SplatGrade::apply(const Color &colour) const {
  if (identity())
    return colour;
  Color linear;
  if (inverse_)
    linear = inverse_->lookup(colour);
  else
    for (int c = 0; c < 3; ++c)
      linear[c] = decodeSrgb(std::max(colour[c], 0.0f));
  Color out;
  for (int c = 0; c < 3; ++c)
    out[c] = encodeSrgb(std::max(linear[c] * gain_, 0.0f));
  return out;
}

ColourJacobian SplatGrade::jacobian(const Color &colour) const {
  ColourJacobian out{};
  for (int j = 0; j < 3; ++j) {
    if (identity()) {
      out.m[j][j] = 1;
      continue;
    }
    Color below = colour, above = colour;
    below[j] -= Step;
    above[j] += Step;
    const Color difference = apply(above) - apply(below);
    for (int i = 0; i < 3; ++i)
      out.m[i][j] = difference[i] / (2 * Step);
  }
  return out;
}

} // namespace vgs
