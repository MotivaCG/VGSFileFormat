#pragma once

/*
 * How a frame from vgsbridge becomes the splat buffer Epic's Gaussian Splat renderer reads.
 *
 * Plain C++ on purpose, with nothing of Unreal in it: the plugin compiles it into its
 * module, and tests/unreal_layout.cpp compiles it on its own and checks it against a copy
 * of the renderer's unpacking, so the bytes can be verified without building the engine.
 *
 * The renderer (Engine/Plugins/GaussianSplat, UE 5.9) takes one ByteAddressBuffer per
 * object in one of two layouts, chosen per object, and its shading pass reads them as
 * GaussianSplatShading.usf does:
 *
 *   float      56 bytes: position xyz, scale xyz, rotation xyzw, SH DC rgb, opacity,
 *              then 12 bytes (rgb) per further SH coefficient;
 *   quantized  20 bytes: position 21:21:21 in two words, log scale 11:11:10, rotation
 *              11:11:10 (w rebuilt, kept non-negative), DC rgb + opacity 8:8:8:8, then
 *              4 bytes (8:8:8, low byte unused) per further SH coefficient. Every field is
 *              q * scale + bias, with the scales and biases handed to the renderer beside
 *              the buffer (FGaussianSplatRenderProxy), except the position: since 5.9 it is
 *              relative to the box of its record's cluster (min + q * (max - min) / (2^21 - 1)).
 *
 * Both come with clusters (ClusterRecord): runs of records with a box around them, which the
 * renderer culls, bins and shades by and cannot draw without.
 *
 * Nothing is converted per splat. The renderer applies the object's LocalToWorld to the
 * positions and to the covariance it builds from rotation and scale, and its WorldToLocal
 * to the view direction it evaluates the harmonics with. So the capture's own space stays
 * the object's local space, and the turn from the capture's axes and metres to Unreal's
 * is one matrix (captureToUnreal below) at the front of LocalToWorld. The harmonics are
 * then evaluated in the capture's space, which is the space they were fitted in.
 */

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

namespace vgsunreal {

/* A frame as vgsbridge hands it over (vgsbridge.h, vgsb_frame): flat float arrays,
 * rotations wxyz, radiance = SH DC rgb + activated opacity, sh one plane per coefficient
 * after the DC term. */
struct FrameView {
  size_t count = 0;
  int shCoefficients = 0; // 0, 3, 8 or 15
  const float *positions = nullptr;
  const float *rotations = nullptr;
  const float *scales = nullptr;
  const float *radiance = nullptr;
  const float *sh = nullptr;
};

// Mirrors FGaussianSplatShared in GaussianSplatShared.h.
constexpr uint32_t FloatPositionOffset = 0;
constexpr uint32_t FloatScaleOffset = 12;
constexpr uint32_t FloatRotationOffset = 24;
constexpr uint32_t FloatColorOpacityOffset = 40;
constexpr uint32_t FloatBaseStride = 56;
constexpr uint32_t QuantizedColorOpacityOffset = 16;
constexpr uint32_t QuantizedBaseStride = 20;
constexpr float QuantizedMinLinearScale = 1.0e-8f;

/* The renderer's SH degree for a number of coefficients past the DC term, -1 for a count
 * it cannot draw. */
inline int shDegree(int coefficients) {
  switch (coefficients) {
  case 0: return 0;
  case 3: return 1;
  case 8: return 2;
  case 15: return 3;
  default: return -1;
  }
}

inline uint32_t floatStride(int coefficients) {
  return FloatBaseStride + 12u * uint32_t(coefficients);
}
inline uint32_t quantizedStride(int coefficients) {
  return QuantizedBaseStride + 4u * uint32_t(coefficients);
}


// ---- clusters -------------------------------------------------------------------------

/* The renderer's cluster (VGSSplatCluster.h, a copy of Epic's FGaussianSplatCluster). */
struct ClusterRecord {
  float boundsMin[3];
  uint32_t splatOffset;
  float boundsMax[3];
  uint32_t splatCount;
  uint32_t level = 0;
  float error = 0.0f;
  uint32_t parentIndex = ~0u;
  uint32_t padding = 0;
};
static_assert(sizeof(ClusterRecord) == 48, "the renderer reads three float4s per cluster");

/* How far a splat reaches from its centre, in its largest scale: Epic's cluster bounds
 * (GaussianSplatCommon.h, SplatBoundsScale: sqrt(2) times GAUSSIAN_SPLAT_RADIUS, 2). */
constexpr float SplatBoundsScale = 1.41421356f * 2.0f;
/* Records per cluster where the plugin cuts them itself (CPU frames, captures without
 * clusters): the format's default (vgs::EncodeOptions::clusterRecords). */
constexpr uint32_t RecordsPerCluster = 256;

/* Clusters of `perCluster` consecutive records, each with the box its splats reach. A record
 * with no size (not alive) or a NaN is left out of its box; a cluster with none gets an empty
 * box at the origin. */
inline std::vector<ClusterRecord> sequentialClusters(const FrameView &frame, uint32_t perCluster = RecordsPerCluster) {
  std::vector<ClusterRecord> out;
  perCluster = std::max(perCluster, 1u);
  for (size_t first = 0; first < frame.count; first += perCluster) {
    ClusterRecord c;
    c.splatOffset = uint32_t(first);
    c.splatCount = uint32_t(std::min<size_t>(perCluster, frame.count - first));
    const float big = std::numeric_limits<float>::max();
    float lo[3] = {big, big, big}, hi[3] = {-big, -big, -big};
    for (size_t i = first; i < first + c.splatCount; ++i) {
      const float *p = frame.positions + i * 3, *sc = frame.scales + i * 3;
      const float largest = std::max({std::abs(sc[0]), std::abs(sc[1]), std::abs(sc[2])});
      if (!(largest > 0.0f) || !std::isfinite(largest) || !std::isfinite(p[0] + p[1] + p[2]))
        continue;
      for (int a = 0; a < 3; ++a) {
        lo[a] = std::min(lo[a], p[a] - SplatBoundsScale * largest);
        hi[a] = std::max(hi[a], p[a] + SplatBoundsScale * largest);
      }
    }
    for (int a = 0; a < 3; ++a) {
      c.boundsMin[a] = lo[a] <= hi[a] ? lo[a] : 0.0f;
      c.boundsMax[a] = lo[a] <= hi[a] ? hi[a] : 0.0f;
    }
    out.push_back(c);
  }
  return out;
}

/* The clusters' boxes for the shadow passes (FVGSSplatRenderProxy::ClusterBoxBuffer,
 * VGSSplatClusterBoxes.ush): two uint4 a cluster, min bits + first record, max bits + count. */
inline std::vector<uint32_t> clusterBoxes(const ClusterRecord *clusters, size_t count) {
  std::vector<uint32_t> out(count * 8);
  for (size_t i = 0; i < count; ++i) {
    std::memcpy(&out[i * 8], clusters[i].boundsMin, 12);
    out[i * 8 + 3] = clusters[i].splatOffset;
    std::memcpy(&out[i * 8 + 4], clusters[i].boundsMax, 12);
    out[i * 8 + 7] = clusters[i].splatCount;
  }
  return out;
}

// ---- axes -----------------------------------------------------------------------------

enum class UpAxis {
  /* How captures are written: right handed, X right, Y up, Z towards the viewer. Turned
   * the way Epic's importer turns SPZ files (EGaussianSplatCoordinateSpace::RH_RUB):
   * Unreal (X, Y, Z) = (-z, x, y). */
  Y = 0,
  /* Right handed with Z up, as Blender: Unreal (X, Y, Z) = (x, -y, z), the usual mirror of
   * Y between the two. */
  Z = 1,
};

/* The capture-to-Unreal matrix in Unreal's row-vector convention (v' = v * M): row i is
 * where the capture's axis i lands, in centimetres when unitScale is 100 (captures are in
 * metres). Its determinant is negative: a capture is right handed and Unreal is not. */
inline void captureToUnreal(UpAxis up, float unitScale, float rows[3][3]) {
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c)
      rows[r][c] = 0.0f;
  if (up == UpAxis::Z) {
    rows[0][0] = unitScale;
    rows[1][1] = -unitScale;
    rows[2][2] = unitScale;
  } else {
    rows[0][1] = unitScale;  // capture +X (right) -> Unreal +Y (right)
    rows[1][2] = unitScale;  // capture +Y (up)    -> Unreal +Z (up)
    rows[2][0] = -unitScale; // capture +Z (back)  -> Unreal -X (forward is +X)
  }
}

// ---- intensity --------------------------------------------------------------------------

/*
 * Brightness without touching the renderer, which has no intensity of its own: splats are
 * an emissive of fixed radiance, a white of 1, and a scene lit with physical units exposes
 * them to black.
 *
 * The shader evaluates the harmonics to E, takes s = E + 0.5 as sRGB and makes it linear,
 * ((s + 0.055) / 1.055)^2.4 above s = 0.04045 (GaussianSplatShading.usf, CalculateColor).
 * Scaling that linear value by k is scaling s + 0.055 by m = k^(1/2.4). E is linear in
 * the coefficients, so it is done on them:
 *
 *     every coefficient past DC  * m
 *     DC                         * m  +  (m - 1) * 0.555 / C0
 *
 * Exact wherever both the original and the scaled colour are above sRGB 0.04045, which
 * leaves out only the deepest blacks. The working-colour-space matrix after it is linear and
 * commutes with the scale. Opacity is not touched.
 */
struct Gain {
  float m = 1.0f;        // on every coefficient
  float dcOffset = 0.0f; // added to DC after the scale

  bool identity() const { return m == 1.0f && dcOffset == 0.0f; }
};

constexpr float SHC0 = 0.28209479177387814f;

/* The gain that makes the drawn colour `k` times brighter in linear light. */
inline Gain gainFor(float k) {
  Gain g;
  if (!(k > 0.0f) || k == 1.0f)
    return g;
  g.m = std::pow(k, 1.0f / 2.4f);
  g.dcOffset = (g.m - 1.0f) * 0.555f / SHC0;
  return g;
}

// ---- float layout ---------------------------------------------------------------------

/* Writes records [begin, end) into `buffer`, which holds count * floatStride records. */
inline void packFloat(const FrameView &frame, size_t begin, size_t end, uint8_t *buffer,
                      const Gain &gain = Gain()) {
  const int coefficients = frame.sh ? frame.shCoefficients : 0;
  const size_t stride = floatStride(coefficients);
  const bool scaled = !gain.identity();
  for (size_t i = begin; i < end; ++i) {
    uint8_t *record = buffer + i * stride;
    const float *r = frame.rotations + i * 4; // wxyz
    const float rotation[4] = {r[1], r[2], r[3], r[0]};
    std::memcpy(record + FloatPositionOffset, frame.positions + i * 3, 12);
    std::memcpy(record + FloatScaleOffset, frame.scales + i * 3, 12);
    std::memcpy(record + FloatRotationOffset, rotation, 16);
    if (scaled) {
      const float *c = frame.radiance + i * 4;
      const float color[4] = {c[0] * gain.m + gain.dcOffset, c[1] * gain.m + gain.dcOffset,
                              c[2] * gain.m + gain.dcOffset, c[3]};
      std::memcpy(record + FloatColorOpacityOffset, color, 16);
    } else {
      std::memcpy(record + FloatColorOpacityOffset, frame.radiance + i * 4, 16);
    }
    float *sh = reinterpret_cast<float *>(record + FloatBaseStride);
    for (int k = 0; k < coefficients; ++k) {
      const float *plane = frame.sh + (size_t(k) * frame.count + i) * 3;
      float value[3] = {plane[0] * gain.m, plane[1] * gain.m, plane[2] * gain.m};
      std::memcpy(sh + k * 3, value, 12);
    }
  }
}

// ---- quantized layout -----------------------------------------------------------------

/* Value ranges over a span of records, gathered in parallel and merged. */
struct Ranges {
  float positionMin[3], positionMax[3];
  float logScaleMin[3], logScaleMax[3];
  float colorMin[4], colorMax[4]; // DC rgb, opacity
  float shMin[3], shMax[3];

  static Ranges empty() {
    Ranges r;
    const float big = std::numeric_limits<float>::max();
    for (int c = 0; c < 3; ++c) {
      r.positionMin[c] = r.logScaleMin[c] = r.shMin[c] = big;
      r.positionMax[c] = r.logScaleMax[c] = r.shMax[c] = -big;
    }
    for (int c = 0; c < 4; ++c) {
      r.colorMin[c] = big;
      r.colorMax[c] = -big;
    }
    return r;
  }

  void merge(const Ranges &o) {
    for (int c = 0; c < 3; ++c) {
      positionMin[c] = std::min(positionMin[c], o.positionMin[c]);
      positionMax[c] = std::max(positionMax[c], o.positionMax[c]);
      logScaleMin[c] = std::min(logScaleMin[c], o.logScaleMin[c]);
      logScaleMax[c] = std::max(logScaleMax[c], o.logScaleMax[c]);
      shMin[c] = std::min(shMin[c], o.shMin[c]);
      shMax[c] = std::max(shMax[c], o.shMax[c]);
    }
    for (int c = 0; c < 4; ++c) {
      colorMin[c] = std::min(colorMin[c], o.colorMin[c]);
      colorMax[c] = std::max(colorMax[c], o.colorMax[c]);
    }
  }
};

inline float logScale(float linear) { return std::log(std::max(linear, QuantizedMinLinearScale)); }

inline Ranges measure(const FrameView &frame, size_t begin, size_t end) {
  Ranges r = Ranges::empty();
  const int coefficients = frame.sh ? frame.shCoefficients : 0;
  for (size_t i = begin; i < end; ++i) {
    for (int c = 0; c < 3; ++c) {
      const float p = frame.positions[i * 3 + c];
      r.positionMin[c] = std::min(r.positionMin[c], p);
      r.positionMax[c] = std::max(r.positionMax[c], p);
      const float s = logScale(frame.scales[i * 3 + c]);
      r.logScaleMin[c] = std::min(r.logScaleMin[c], s);
      r.logScaleMax[c] = std::max(r.logScaleMax[c], s);
    }
    for (int c = 0; c < 4; ++c) {
      const float v = frame.radiance[i * 4 + c];
      r.colorMin[c] = std::min(r.colorMin[c], v);
      r.colorMax[c] = std::max(r.colorMax[c], v);
    }
    for (int k = 0; k < coefficients; ++k) {
      const float *plane = frame.sh + (size_t(k) * frame.count + i) * 3;
      for (int c = 0; c < 3; ++c) {
        r.shMin[c] = std::min(r.shMin[c], plane[c]);
        r.shMax[c] = std::max(r.shMax[c], plane[c]);
      }
    }
  }
  return r;
}

/* What the renderer multiplies and adds to each quantized field (value = q * scale +
 * bias): the proxy's ScaleScale/Bias, ColorScale/Bias, SHScale/Bias. The position's are no
 * longer the renderer's (its cluster's box is, see packQuantized); they stay for reference. */
struct Quantization {
  float positionScale[3], positionBias[3];
  float scaleScale[3], scaleBias[3];
  float colorScale[4], colorBias[4];
  float shScale[3], shBias[3];
};

inline Quantization quantization(const Ranges &r) {
  // A field with no finite range (no records, or no harmonics) gets a zero scale, which
  // packs it as 0 and reads it back as its bias.
  const auto step = [](float lo, float hi, float levels, float &scale, float &bias) {
    if (std::isfinite(lo) && std::isfinite(hi) && hi >= lo) {
      scale = (hi - lo) / levels;
      bias = lo;
    } else {
      scale = 0.0f;
      bias = 0.0f;
    }
  };
  Quantization q;
  for (int c = 0; c < 3; ++c) {
    step(r.positionMin[c], r.positionMax[c], float((1u << 21) - 1), q.positionScale[c], q.positionBias[c]);
    step(r.logScaleMin[c], r.logScaleMax[c], float((1u << (c == 2 ? 10 : 11)) - 1), q.scaleScale[c], q.scaleBias[c]);
    step(r.shMin[c], r.shMax[c], 255.0f, q.shScale[c], q.shBias[c]);
  }
  for (int c = 0; c < 4; ++c)
    step(r.colorMin[c], r.colorMax[c], 255.0f, q.colorScale[c], q.colorBias[c]);
  return q;
}

/* The quantized layout takes a gain for free: the packed bytes stay as they are, and the
 * scales and biases the renderer reads them with take it instead. */
inline void applyGain(Quantization &q, const Gain &gain) {
  for (int c = 0; c < 3; ++c) {
    q.colorScale[c] *= gain.m;
    q.colorBias[c] = q.colorBias[c] * gain.m + gain.dcOffset;
    q.shScale[c] *= gain.m;
    q.shBias[c] *= gain.m;
  }
}

// Mirrors FGaussianSplatShared::Quantize.
inline uint32_t quantize(float value, float scale, float bias, uint32_t maxValue) {
  if (scale == 0.0f)
    return 0;
  const float q = std::round((value - bias) / scale);
  if (!(q > 0.0f)) // also NaN
    return 0;
  return q >= float(maxValue) ? maxValue : uint32_t(q);
}

/* A record's position step and origin in its cluster's box, as the renderer reads it
 * (FVGSSplatShared::GetQuantizedPositionScale, with the box's minimum as the bias). */
inline void clusterPositionStep(const ClusterRecord &c, float scale[3], float bias[3]) {
  for (int a = 0; a < 3; ++a) {
    scale[a] = (c.boundsMax[a] - c.boundsMin[a]) / float((1u << 21) - 1);
    bias[a] = c.boundsMin[a];
  }
}

/* Writes records [begin, end) into `buffer`, which holds count * quantizedStride records.
 * `clusters` cover every record, in record order: each position is kept relative to its
 * cluster's box. */
inline void packQuantized(const FrameView &frame, const Quantization &q, size_t begin, size_t end,
                          uint8_t *buffer, const ClusterRecord *clusters, size_t clusterCount) {
  const int coefficients = frame.sh ? frame.shCoefficients : 0;
  const size_t stride = quantizedStride(coefficients);
  constexpr uint32_t mask21 = (1u << 21) - 1, mask11 = (1u << 11) - 1, mask10 = (1u << 10) - 1;
  constexpr float rotationScale11 = 2.0f / 2047.0f, rotationScale10 = 2.0f / 1023.0f;
  // The cluster of `begin`, then onwards with the records.
  size_t cluster = size_t(std::upper_bound(clusters, clusters + clusterCount, begin,
                                           [](size_t record, const ClusterRecord &c) { return record < c.splatOffset; }) - clusters);
  cluster = cluster > 0 ? cluster - 1 : 0;
  float positionScale[3] = {0, 0, 0}, positionBias[3] = {0, 0, 0};
  size_t clusterEnd = 0;
  if (clusterCount > 0) {
    clusterPositionStep(clusters[cluster], positionScale, positionBias);
    clusterEnd = size_t(clusters[cluster].splatOffset) + clusters[cluster].splatCount;
  }
  for (size_t i = begin; i < end; ++i) {
    while (cluster + 1 < clusterCount && i >= clusterEnd) {
      ++cluster;
      clusterPositionStep(clusters[cluster], positionScale, positionBias);
      clusterEnd = size_t(clusters[cluster].splatOffset) + clusters[cluster].splatCount;
    }
    uint32_t words[5];
    const float *p = frame.positions + i * 3;
    const uint32_t px = quantize(p[0], positionScale[0], positionBias[0], mask21);
    const uint32_t py = quantize(p[1], positionScale[1], positionBias[1], mask21);
    const uint32_t pz = quantize(p[2], positionScale[2], positionBias[2], mask21);
    words[0] = pz | (py << 21);
    words[1] = (py >> 11) | (px << 10);

    const float *s = frame.scales + i * 3;
    words[2] = (quantize(logScale(s[0]), q.scaleScale[0], q.scaleBias[0], mask11) << 21) |
               (quantize(logScale(s[1]), q.scaleScale[1], q.scaleBias[1], mask11) << 10) |
               quantize(logScale(s[2]), q.scaleScale[2], q.scaleBias[2], mask10);

    const float *r = frame.rotations + i * 4; // wxyz
    float x = r[1], y = r[2], z = r[3], w = r[0];
    if (w < 0.0f) {
      x = -x; y = -y; z = -z; w = -w;
    }
    const float length = std::sqrt(x * x + y * y + z * z + w * w);
    if (length > 0.0f) {
      x /= length; y /= length; z /= length;
    } else {
      x = y = z = 0.0f;
    }
    words[3] = (quantize(x, rotationScale11, -1.0f, mask11) << 21) |
               (quantize(y, rotationScale11, -1.0f, mask11) << 10) |
               quantize(z, rotationScale10, -1.0f, mask10);

    const float *c = frame.radiance + i * 4;
    words[4] = (quantize(c[0], q.colorScale[0], q.colorBias[0], 255) << 24) |
               (quantize(c[1], q.colorScale[1], q.colorBias[1], 255) << 16) |
               (quantize(c[2], q.colorScale[2], q.colorBias[2], 255) << 8) |
               quantize(c[3], q.colorScale[3], q.colorBias[3], 255);

    uint8_t *record = buffer + i * stride;
    std::memcpy(record, words, sizeof(words));
    for (int k = 0; k < coefficients; ++k) {
      const float *plane = frame.sh + (size_t(k) * frame.count + i) * 3;
      const uint32_t packed = (quantize(plane[0], q.shScale[0], q.shBias[0], 255) << 24) |
                              (quantize(plane[1], q.shScale[1], q.shBias[1], 255) << 16) |
                              (quantize(plane[2], q.shScale[2], q.shBias[2], 255) << 8);
      std::memcpy(record + QuantizedBaseStride + size_t(k) * 4, &packed, 4);
    }
  }
}

} // namespace vgsunreal
