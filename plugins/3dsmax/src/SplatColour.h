// The brightness of the splats: the capture's exposure and, for renders, the inverse of the
// frame buffer's view transform.
//
// Captures are trained on sRGB-encoded images, and their splats give off a fixed light: a
// white of the capture is 1. The viewport shows those values unchanged. Renders go through
// Max's colour management: V-Ray blends the splats in sRGB and decodes the result to linear
// (its default for sRGB-trained splats), and the frame buffer then applies its display and
// view transform, ACES by default, whose tone curve darkens the mid-tones and keeps whites
// below 1. Invert View Transform puts the inverse of that transform into the splat colours,
// so that the render shows them as captured.
//
// The renderers blend the splat colours before decoding them, so a curve applied to each
// splat is exact where one splat colour dominates a pixel and approximate where splats of
// different colours mix. Near white the inverse grows steeply; it is capped (see
// SplatColour.cpp) so that thin white splats blended with dark ones do not glow.
#pragma once

#include <max.h>

#include <memory>
#include <vector>

namespace vgs {

/** The inverse of the frame buffer's display and view transform, tabulated: from display
 * values (sRGB-encoded) to linear sRGB. */
class InverseViewTable {
public:
  /**
   * The table for the frame buffer's current display and view.
   * @return Null when colour management has no view transform to undo (Unmanaged, or a
   *         view that only encodes sRGB). Main thread only: it builds a colour pipeline.
   */
  static std::shared_ptr<const InverseViewTable> forFrameBuffer();

  /** Linear sRGB for the display value `display`, clamped to [0, 1] per channel. */
  Color lookup(const Color &display) const;

private:
  std::vector<Color> values_; // Size^3, red fastest
};

/** A 3x3 matrix: row i holds the derivatives of output channel i. */
struct ColourJacobian {
  float m[3][3];
};

/** Exposure and view transform applied to sRGB-encoded splat colours. */
class SplatGrade {
public:
  /** The identity: colours as captured. */
  SplatGrade() = default;

  /**
   * @param intensityEV Brightness in stops: each +1 doubles the light the splats give off.
   * @param inverse     The view transform to undo, or null to leave the colours to it.
   */
  explicit SplatGrade(float intensityEV, std::shared_ptr<const InverseViewTable> inverse = nullptr);

  /** @return True when apply() returns its argument. */
  bool identity() const { return gain_ == 1.0f && !inverse_; }

  /** @return The exposure as a linear gain, 2^EV. */
  float gain() const { return gain_; }

  /** @return `colour` (sRGB-encoded) graded, sRGB-encoded. */
  Color apply(const Color &colour) const;

  /** @return The derivatives of apply() at `colour`, to grade small terms added to it (the
   *          view-dependent harmonics). */
  ColourJacobian jacobian(const Color &colour) const;

  bool operator==(const SplatGrade &other) const {
    return gain_ == other.gain_ && inverse_ == other.inverse_;
  }

private:
  float gain_ = 1.0f;
  std::shared_ptr<const InverseViewTable> inverse_;
};

} // namespace vgs
