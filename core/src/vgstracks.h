// Encoding 3 (FORMAT.md, "Encoding 3: bones and tracks, lossy"): a chunk's tracks, ready
// to evaluate. FrameDecoder holds one of these instead of its encoding-0 blocks when the
// chunk carries track attributes.
#pragma once
#include "vgsframe.h"
#include <array>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace vgs {
namespace detail {

// One decoded group as FrameDecoder assembled it: its directory fields and its arrays by
// attribute name.
struct TrackSource {
  uint64_t splats = 0, intervals = 0;
  std::array<uint64_t, 6> counts{};
  const std::map<std::string, Bytes> *arrays = nullptr;
};

struct TrackChunk {
  uint64_t intervals = 0, bones = 0, tracks = 0;
  int degree[3] = {}, knot[3] = {};               // rotation, opacity, colour splines
  bool positionsOnly = false;
  // Per bone and sample: unit quaternion xyzw and origin.
  std::vector<float> boneRotation, boneOrigin;
  // Per track, in frame order (groups in order, tracks in stored order).
  std::vector<uint32_t> bone;
  std::vector<uint8_t> first, end, modes;
  std::vector<float> local, base, scale;          // xyz, xyzw, activated xyz
  std::vector<uint32_t> rotationAt, opacityAt, colorAt;  // first coefficient of each spline
  // Coefficients, dequantised: rotation vectors (rad), opacities, colours.
  std::vector<float> rotationCoefs, opacityCoefs, colorCoefs;
  // Higher-order SH: palette entry per track and the palette's values.
  int shCoefficients = 0;
  std::vector<uint32_t> shLabel;
  std::vector<float> palette;                     // [entry][coefficient][rgb]
  // Optional normals: two bytes per track and the track's scale indices that frame them.
  std::vector<uint8_t> normals, scaleIndices;
};

// Whether a decoded chunk is encoding 3, read off its arrays.
bool isTrackChunk(const std::map<std::string, Bytes> &shared);
// Validates every shape, range and count before anything is evaluated; throws vgs::Error.
std::shared_ptr<const TrackChunk> buildTrackChunk(const std::vector<TrackSource> &,
                                                  bool positionsOnly);
// motion: the chunk's motion at this instant, or null for none.
void evaluateTracks(const TrackChunk &, double normalized, bool includeSh, const Motion *motion,
                    Frame *, size_t pieces, const FrameDecoder::Parallel &);
void evaluateTrackPositions(const TrackChunk &, double normalized, const Motion *motion,
                            std::vector<float> *);
// Every bone's pose between samples `interval` and `interval + 1`: rotations xyzw into
// `rotations` (bones * 4), origins into `origins` (bones * 3). What a GPU evaluator takes as
// its per-frame basis.
void bonePosesAt(const TrackChunk &, uint64_t interval, float alpha, float *rotations,
                 float *origins);

// The uniform B-spline basis of FORMAT.md: N_1 and N_2 over their support.
inline float splineBasis(int degree, float x) {
  if (degree == 1)
    return x >= 0 && x < 1 ? x : x >= 1 && x < 2 ? 2 - x : 0.0f;
  if (x >= 0 && x < 1) return 0.5f * x * x;
  if (x >= 1 && x < 2) return 0.5f * (-2 * x * x + 6 * x - 3);
  if (x >= 2 && x < 3) return 0.5f * (3 - x) * (3 - x);
  return 0.0f;
}
// Coefficients of a non-constant spline of this degree and spacing over intervals [b, e).
inline uint64_t splineCount(int degree, int knot, uint64_t b, uint64_t e) {
  return e / uint64_t(knot) - b / uint64_t(knot) + uint64_t(degree) + 1;
}

} // namespace detail
} // namespace vgs
