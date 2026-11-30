// A capture being played, and the instants it hands over in the object space of its node.
//
// The bridge (plugins/vgsbridge) decodes ahead of the playhead on its own threads and
// hands over one instant at a time in the capture's frame: metres, Y up, wxyz quaternions,
// activated scales and opacities. CapturePlayer converts each instant once into a
// SplatFrame in object space (system units, Z up), which the viewport renderer and the
// native splats then share.
#pragma once

#include <vgsbridge.h>

#include <max.h>

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vgs {

/** The Loop menu. FromCapture follows the playback mode stored in the capture. */
enum class LoopMode { FromCapture = 0, None = 1, Loop = 2, PingPong = 3 };

/** How scene time maps to capture time. */
struct Timeline {
  double phase = 0; // 0..1: the point of the capture shown at scene time 0
  double speed = 1; // negative plays backwards
  LoopMode loop = LoopMode::FromCapture;
};

/** One instant of a capture in object space. Immutable once built. */
struct SplatFrame {
  uint64_t serial = 0;    // unique per frame built, for downstream caches
  double seconds = 0;     // capture time
  size_t count = 0;
  int shCoefficients = 0;   // planes in `sh` beyond the DC term
  float unitsPerMetre = 1;  // the scale the frame was built with
  bool antialiased = false; // trained with anti-aliasing (VGSB_HINT_ANTIALIASED)

  std::vector<float> positions;  // 3 per splat, system units
  std::vector<float> rotations;  // 4 per splat, wxyz, object axes
  std::vector<float> scales;     // 3 per splat, system units, along the splat's own axes
  std::vector<float> covariance; // 6 per splat: xx xy xz yy yz zz, system units squared
  std::vector<float> radiance;   // 4 per splat: SH DC term rgb, activated opacity
  std::vector<float> sh;         // shCoefficients planes of 3 * count floats, capture axes
  std::vector<float> normals;    // 3 per splat, unit, object axes; empty if the capture has none

  Box3 bounds() const;
};

using FramePtr = std::shared_ptr<const SplatFrame>;

/** System units per metre, from the scene's unit setup. */
float unitsPerMetre();

/** Capture axes (Y up) to object axes (Z up): +90 degrees about X. */
inline Point3 captureToObject(float x, float y, float z) { return Point3(x, -z, y); }
/** Object axes to capture axes. */
inline Point3 objectToCapture(const Point3 &p) { return Point3(p.x, p.z, -p.y); }

/** The SH DC constant: a DC term `dc` gives the colour 0.5 + ShC0 * dc. */
constexpr float ShC0 = 0.28209479177387814f;

/**
 * The real SH basis of degrees 1 to 3 along `direction` (unit), as in 3D Gaussian
 * Splatting, in the order of a frame's planes.
 * @return The terms filled: 0, 3, 8 or 15, as many as `coefficients` holds.
 */
int shBasis(const Point3 &direction, int coefficients, float basis[15]);

/** A linear map of the 15 SH coefficients beyond DC: out[j] = sum over k of m[j][k] in[k]. */
using ShRotation = std::array<std::array<float, 15>, 15>;

/** The turn of SH coefficients from capture axes to object axes (captureToObject), which
 * keeps each splat's view-dependent colour while directions are taken in object axes. */
const ShRotation &captureToObjectSh();

/**
 * The colour of splat `i` of `frame` seen along `direction` (unit, capture axes): its DC
 * term plus whatever harmonics the frame holds, sRGB-encoded as the capture was trained.
 * @param[out] rgb The colour, unclamped.
 */
void splatColour(const SplatFrame &frame, size_t i, const Point3 &direction, float rgb[3]);

/** Plays one capture file. Thread-safe: the viewport and a render may call it at once. */
class CapturePlayer {
public:
  CapturePlayer() = default;
  ~CapturePlayer();
  CapturePlayer(const CapturePlayer &) = delete;
  CapturePlayer &operator=(const CapturePlayer &) = delete;

  /** Opens `path`, or keeps the player already open on it. On failure, see error(). */
  bool open(const MSTR &path);
  /** Closes the capture; the next open() reads the file again even if the path is the same. */
  void close();
  bool isOpen() const;
  const MSTR &path() const { return path_; }
  /** Why the last open or fetch failed; empty if it did not. */
  const std::string &error() const { return error_; }
  /** The capture's metadata; zeroed when nothing is open. */
  vgsb_info info() const;

  /** Capture time at scene time `t`, after phase, start, speed and looping. */
  double captureSeconds(const Timeline &line, TimeValue t) const;

  struct Request {
    double seconds = 0;
    bool playing = false;         // during playback a nearby decoded frame is acceptable
    std::vector<double> upcoming; // capture times playback will ask for next
    float density = 1;
    bool harmonics = true;
    float unitsPerMetre = 1;
  };

  /**
   * The frame for `request`. During playback, returns the previous frame when the new one
   * is not decoded in time. Null when nothing is open or decoding failed.
   */
  FramePtr fetch(const Request &request);

private:
  FramePtr build(const vgsb_frame &frame, const Request &request);

  mutable std::mutex mutex_;
  vgsb_player *player_ = nullptr;
  MSTR path_;
  vgsb_info info_{};
  std::string error_;
  float density_ = 1;
  bool harmonics_ = true;
  FramePtr current_;
};

} // namespace vgs
