#pragma once

// A line-for-line C++ twin of plugins/unreal/VGS/Shaders/Private/VGSPacked.usf, the compute
// shader that evaluates a packed chunk (vgsb_acquire_packed) into the float splat records
// Epic's Gaussian Splat renderer reads. The shader cannot run without Unreal; this can, so
// tests/unreal_packed.cpp checks it against the frames vgsbridge evaluates on the CPU. A
// change to one is a change to the other.
//
// The shader itself is a port of the VGS editor's packed viewport (editor/viewport.cpp,
// packedRecord), which reads the same arrays.

#include "vgsbridge.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace vgspacked {

struct Float3 { float x = 0, y = 0, z = 0; };
struct Float4 { float x = 0, y = 0, z = 0, w = 0; };

/** One record as the shader writes it, before the layout's bytes. */
struct Record {
  bool alive = false;
  Float3 position, scale;
  Float4 rotation; // xyzw, unit
  Float3 dc;       // the SH DC term, not the colour
  float opacity = 0;
  Float3 sh[15];
  // The outward normal in the capture's axes, when the chunk carries one for the splat, and
  // the word the shader writes for it: octahedral, 16 bits a component biased so that 0 is
  // "no normal" (the renderer then takes the shortest axis).
  bool hasNormal = false;
  Float3 normal;
  uint32_t normalWord = 0;
};

/** What the shader gets besides the chunk's buffers: the instant, and what the component adds. */
struct Instant {
  uint32_t frame = 0;
  float alpha = 0, normalized = 0;
  const float *basis = nullptr;
  // Intensity (VGSSplatLayout.h, Gain) and density (vgsbridge's framepack.h, keeps).
  float gain = 1, dcOffset = 0;
  uint32_t densityThreshold = 0xFFFFFFFFu; // a record stays when its hash is below this
  bool thinned = false;
  float densityExponent = 1;
};

inline float asFloat(uint32_t bits) { float f; std::memcpy(&f, &bits, 4); return f; }

inline Float3 unpackPosition(uint32_t wx, uint32_t wy, float lo, float hi) {
  const uint32_t z = (wx >> 1) & 0x1FFFFFu, y = (wx >> 22) | ((wy & 0x7FFu) << 10), x = wy >> 11;
  const float scale = (hi - lo) / 2097151.0f;
  return {float(x) * scale + lo, float(y) * scale + lo, float(z) * scale + lo};
}

// Smallest three, stored wxyz, returned xyzw; the low bit negates the whole quaternion.
inline Float4 unpackQuat(uint32_t w) {
  const uint32_t largest = w >> 30;
  const float k = 0.70710678118654752f;
  const float sx = (float((w >> 20) & 1023u) / 1023.0f * 2.0f - 1.0f) * k;
  const float sy = (float((w >> 10) & 1023u) / 1023.0f * 2.0f - 1.0f) * k;
  const float sz = (float((w >> 1) & 511u) / 511.0f * 2.0f - 1.0f) * k;
  const float o = std::sqrt(std::max(0.0f, 1.0f - (sx * sx + sy * sy + sz * sz)));
  Float4 q; // wxyz in x, y, z, w
  if (largest == 0u) q = {o, sx, sy, sz};
  else if (largest == 1u) q = {sx, o, sy, sz};
  else if (largest == 2u) q = {sx, sy, o, sz};
  else q = {sx, sy, sz, o};
  const float sign = (w & 1u) != 0u ? -1.0f : 1.0f;
  return {q.y * sign, q.z * sign, q.w * sign, q.x * sign};
}

// One of five 12-bit residual codes in a 64-bit word; codes 3 and 4 straddle the halves.
inline uint32_t residualCode(uint32_t wx, uint32_t wy, int k) {
  return k < 2 ? (wx >> uint32_t(12 * k)) & 4095u
       : k == 2 ? ((wx >> 24) | ((wy & 15u) << 8)) & 4095u
                : (wy >> uint32_t(12 * k - 32)) & 4095u;
}

inline const float *basisAt(const vgsb_packed_chunk &c, const Instant &at, int table, uint32_t i) {
  return at.basis + size_t(uint32_t(c.basis_offset[table]) + i) * 4;
}

// vgsbridge's framepack.h, keeps.
inline uint32_t densityHash(uint32_t record) {
  uint32_t x = record * 0x9E3779B1u;
  x ^= x >> 16;
  x *= 0x85EBCA6Bu;
  x ^= x >> 13;
  x *= 0xC2B2AE35u;
  x ^= x >> 16;
  return x;
}

// vgs::decodeNormal (vgscodec.h): the code is in the splat's axes ordered by scale index,
// shortest first, ties to the lower axis; a hemi-octahedral map of that axis's hemisphere.
inline Float3 decodeNormal(uint32_t code, uint32_t scaleIndices) {
  const uint32_t s[3] = {scaleIndices & 255u, (scaleIndices >> 8) & 255u, (scaleIndices >> 16) & 255u};
  int a0 = 0, a1 = 1, a2 = 2; // insertion sort by scale index, stable
  if (s[a1] < s[a0]) std::swap(a0, a1);
  if (s[a2] < s[a1]) { std::swap(a1, a2); if (s[a1] < s[a0]) std::swap(a0, a1); }
  const float u = float(code & 255u) / 255.0f * 2 - 1, v = float((code >> 9) & 127u) / 127.0f * 2 - 1;
  const float px = (u + v) * 0.5f, py = (u - v) * 0.5f;
  float z = std::max(0.0f, 1 - std::fabs(px) - std::fabs(py));
  if ((code >> 8) & 1u) z = -z;
  const float norm = std::max(std::sqrt(px * px + py * py + z * z), 1e-20f);
  float local[3];
  local[a1] = px / norm, local[a2] = py / norm, local[a0] = z / norm;
  return {local[0], local[1], local[2]};
}

// v turned by q (xyzw): v + 2w (q x v) + 2 q x (q x v), as vgsframe.cpp turns normals.
inline Float3 rotate(const Float4 &q, const Float3 &v) {
  const Float3 t = {2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
  return {v.x + q.w * t.x + (q.y * t.z - q.z * t.y), v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
          v.z + q.w * t.z + (q.x * t.y - q.y * t.x)};
}

// Octahedral, each component in [-1, 1] mapped to 1..65535 so that a word of 0 stays free.
inline uint32_t packNormal(const Float3 &n) {
  const float l1 = std::max(std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z), 1e-20f);
  float x = n.x / l1, y = n.y / l1;
  if (n.z < 0) {
    const float ox = (1 - std::fabs(y)) * (x >= 0 ? 1.0f : -1.0f), oy = (1 - std::fabs(x)) * (y >= 0 ? 1.0f : -1.0f);
    x = ox, y = oy;
  }
  const auto q = [](float value) {
    return uint32_t(std::min(std::max(value * 0.5f + 0.5f, 0.0f), 1.0f) * 65534.0f + 0.5f) + 1u;
  };
  return q(x) | (q(y) << 16);
}

inline Float3 unpackNormal(uint32_t w) {
  float x = (float(w & 65535u) - 1.0f) / 65534.0f * 2 - 1, y = (float(w >> 16) - 1.0f) / 65534.0f * 2 - 1;
  const float z = 1 - std::fabs(x) - std::fabs(y);
  if (z < 0) {
    const float ox = (1 - std::fabs(y)) * (x >= 0 ? 1.0f : -1.0f), oy = (1 - std::fabs(x)) * (y >= 0 ? 1.0f : -1.0f);
    x = ox, y = oy;
  }
  const float l = std::max(std::sqrt(x * x + y * y + z * z), 1e-20f);
  return {x / l, y / l, z / l};
}

// ---- Encoding 3 (a lossy capture): VGSPacked.usf's MainTracksCS --------------------------

// a * b, xyzw.
inline Float4 quatMul(const Float4 &a, const Float4 &b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

// The uniform B-splines of FORMAT.md, Encoding 3.
inline float splineBasis(uint32_t degree, float x) {
  if (degree == 1u)
    return x >= 0 && x < 1 ? x : x >= 1 && x < 2 ? 2 - x : 0.0f;
  if (x >= 0 && x < 1) return 0.5f * x * x;
  if (x >= 1 && x < 2) return 0.5f * (-2 * x * x + 6 * x - 3);
  if (x >= 2 && x < 3) return 0.5f * (3 - x) * (3 - x);
  return 0.0f;
}

// A spline of `width` components whose first coefficient is at `at`, at sample time u.
inline void spline(const vgsb_packed_chunk &c, uint32_t at, uint32_t width, uint32_t degree, uint32_t knot,
                   uint32_t first, bool constant, float u, float *out) {
  for (uint32_t k = 0; k < width; ++k)
    out[k] = constant ? c.track_coefs[at + k] : 0.0f;
  if (constant)
    return;
  const float x = u / float(knot);
  const int j0 = int(first / knot) - int(degree), fx = int(std::floor(x));
  for (int j = fx - int(degree); j <= fx; ++j) {
    const float w = splineBasis(degree, x - float(j));
    const uint32_t m = uint32_t(j - j0);
    for (uint32_t k = 0; k < width; ++k)
      out[k] += w * c.track_coefs[at + m * width + k];
  }
}

inline Record evaluateTrack(const vgsb_packed_chunk &c, const Instant &at, uint32_t index) {
  Record r;
  const uint32_t *w = c.tracks + size_t(index) * 16;
  const uint32_t bone = w[0] & 0xFFFFu, first = (w[0] >> 16) & 255u, end = w[0] >> 24, mode = w[1] & 255u;
  if (at.frame < first || at.frame >= end)
    return r;
  if (at.thinned && densityHash(index) >= at.densityThreshold)
    return r;
  r.alive = true;
  const float u = std::min(std::max(float(at.frame) + at.alpha, float(first)), float(end));
  const float *bq = basisAt(c, at, 0, bone), *bo = basisAt(c, at, 1, bone);
  const Float4 boneQ = {bq[0], bq[1], bq[2], bq[3]};
  const Float3 local = {asFloat(w[5]), asFloat(w[6]), asFloat(w[7])};
  const Float3 turned = rotate(boneQ, local);
  r.position = {bo[0] + turned.x, bo[1] + turned.y, bo[2] + turned.z};

  const Float4 base = {asFloat(w[8]), asFloat(w[9]), asFloat(w[10]), asFloat(w[11])};
  Float4 q = quatMul(boneQ, base);
  if ((mode & 1u) == 0u) {
    float v[3];
    spline(c, w[2], 3, uint32_t(c.track_splines[0]), uint32_t(c.track_splines[1]), first, false, u, v);
    // (v / 2, 1) normalised: the residual rotation (FORMAT.md, res).
    const float n = 1.0f / std::sqrt(1.0f + 0.25f * (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
    q = quatMul(q, {0.5f * v[0] * n, 0.5f * v[1] * n, 0.5f * v[2] * n, n});
  }
  const float length = std::max(std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w), 1e-20f);
  r.rotation = {q.x / length, q.y / length, q.z / length, q.w / length};

  float opacity = 0, colour[3];
  spline(c, w[3], 1, uint32_t(c.track_splines[2]), uint32_t(c.track_splines[3]), first, (mode & 2u) != 0u, u, &opacity);
  spline(c, w[4], 3, uint32_t(c.track_splines[4]), uint32_t(c.track_splines[5]), first, (mode & 4u) != 0u, u, colour);
  opacity = std::min(std::max(opacity, 0.0f), 1.0f);
  if (at.thinned)
    opacity = 1.0f - std::pow(std::max(0.0f, 1.0f - opacity), at.densityExponent);
  r.opacity = opacity;
  const float C0 = 0.28209479177387814f;
  r.dc = {(colour[0] - 0.5f) / C0 * at.gain + at.dcOffset, (colour[1] - 0.5f) / C0 * at.gain + at.dcOffset,
          (colour[2] - 0.5f) / C0 * at.gain + at.dcOffset};
  const float SmallestScale = 1e-6f;
  r.scale = {std::max(asFloat(w[12]), SmallestScale), std::max(asFloat(w[13]), SmallestScale),
             std::max(asFloat(w[14]), SmallestScale)};

  if (w[15] & 0x10000u) {
    // The code's axes come with it, shortest first, already ordered by scale.
    const uint32_t code = w[15] & 0xFFFFu, a0 = (w[15] >> 17) & 3u, a1 = (w[15] >> 19) & 3u, a2 = (w[15] >> 21) & 3u;
    const float cu = float(code & 255u) / 255.0f * 2 - 1, cv = float((code >> 9) & 127u) / 127.0f * 2 - 1;
    const float px = (cu + cv) * 0.5f, py = (cu - cv) * 0.5f;
    float z = std::max(0.0f, 1 - std::fabs(px) - std::fabs(py));
    if ((code >> 8) & 1u) z = -z;
    const float norm = std::max(std::sqrt(px * px + py * py + z * z), 1e-20f);
    float n[3];
    n[a1] = px / norm, n[a2] = py / norm, n[a0] = z / norm;
    r.hasNormal = true;
    r.normal = rotate(r.rotation, {n[0], n[1], n[2]});
    r.normalWord = packNormal(r.normal);
  }

  const uint32_t label = w[1] >> 8;
  for (int co = 0; co < c.sh_coefficients; ++co) {
    const float *e = c.books + size_t(label * uint32_t(c.sh_coefficients) + uint32_t(co)) * 4;
    r.sh[co] = {e[0] * at.gain, e[1] * at.gain, e[2] * at.gain};
  }
  return r;
}

inline Record evaluate(const vgsb_packed_chunk &c, const Instant &at, uint32_t index) {
  if (c.encoding == 3)
    return evaluateTrack(c, at, index);
  Record r;
  const uint32_t *A = c.splat_a + size_t(index) * 4, *B = c.splat_b + size_t(index) * 4,
                 *C = c.splat_c + size_t(index) * 4;
  const int frame = int(at.frame);
  if (frame < int(A[3] >> 24) || frame + 1 > int(C[3] >> 24))
    return r; // not alive at this instant
  if (at.thinned && densityHash(index) >= at.densityThreshold)
    return r;
  r.alive = true;

  int group = c.group_count - 1;
  for (int g = 0; g < c.group_count; ++g)
    if (float(index) < c.group_a[g * 4]) { group = g; break; }
  const uint32_t local = index - (group == 0 ? 0u : uint32_t(c.group_a[(group - 1) * 4]));
  const uint32_t flags = uint32_t(c.group_a[group * 4 + 1]);
  const float lo = c.group_a[group * 4 + 2], hi = c.group_a[group * 4 + 3];

  Float3 p;
  if (flags & 1u) {
    const uint32_t base = uint32_t(c.group_b[group * 4]) + local * uint32_t(c.samples);
    const uint32_t *w0 = c.position_samples + size_t(base + at.frame) * 2, *w1 = w0 + 2;
    const Float3 p0 = unpackPosition(w0[0], w0[1], lo, hi), p1 = unpackPosition(w1[0], w1[1], lo, hi);
    // Normalised chunk time, as the runtime does.
    p = {p0.x + (p1.x - p0.x) * at.normalized, p0.y + (p1.y - p0.y) * at.normalized,
         p0.z + (p1.z - p0.z) * at.normalized};
  } else {
    p = unpackPosition(A[0], A[1], lo, hi);
    const uint32_t terms = C[2] & 255u;
    for (uint32_t k = 0; k < 4 && k < terms; ++k) {
      const uint32_t *term = c.position_terms + size_t(C[0] + k) * 2;
      const float *b = basisAt(c, at, 0, term[0]);
      const float weight = asFloat(term[1]);
      p.x += b[0] * weight;
      p.y += b[1] * weight;
      p.z += b[2] * weight;
    }
  }

  Float4 q;
  if (flags & 2u) {
    const uint32_t base = uint32_t(c.group_b[group * 4 + 1]) + local * uint32_t(c.samples);
    const Float4 q0 = unpackQuat(c.rotation_samples[base + at.frame]);
    const Float4 q1 = unpackQuat(c.rotation_samples[base + at.frame + 1]);
    const float s = (q0.x * q1.x + q0.y * q1.y + q0.z * q1.z + q0.w * q1.w) < 0.0f ? -1.0f : 1.0f;
    q = {q0.x + (q1.x * s - q0.x) * at.alpha, q0.y + (q1.y * s - q0.y) * at.alpha,
         q0.z + (q1.z * s - q0.z) * at.alpha, q0.w + (q1.w * s - q0.w) * at.alpha};
  } else {
    const Float4 base = unpackQuat(A[2]);
    Float4 residual;
    const uint32_t terms = (C[2] >> 8) & 255u;
    for (uint32_t k = 0; k < 5 && k < terms; ++k) {
      const float *b = basisAt(c, at, 3, c.rotation_terms[C[1] + k]);
      residual.x += b[0];
      residual.y += b[1];
      residual.z += b[2];
      residual.w += b[3];
    }
    const float n2 = residual.x * residual.x + residual.y * residual.y + residual.z * residual.z +
                     residual.w * residual.w;
    if (n2 < 1e-12f) {
      q = base;
    } else {
      const float inv = 1.0f / std::sqrt(n2);
      residual = {residual.x * inv, residual.y * inv, residual.z * inv, residual.w * inv};
      // residual * base, xyzw
      const Float3 cr = {residual.y * base.z - residual.z * base.y, residual.z * base.x - residual.x * base.z,
                         residual.x * base.y - residual.y * base.x};
      q = {residual.w * base.x + base.w * residual.x + cr.x, residual.w * base.y + base.w * residual.y + cr.y,
           residual.w * base.z + base.w * residual.z + cr.z,
           residual.w * base.w - (residual.x * base.x + residual.y * base.y + residual.z * base.z)};
    }
  }
  const float length = std::max(std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w), 1e-20f);
  r.rotation = {q.x / length, q.y / length, q.z / length, q.w / length};

  if (c.normals && (c.normals[index] & 0x10000u)) {
    r.hasNormal = true;
    r.normal = rotate(r.rotation, decodeNormal(c.normals[index] & 0xFFFFu, A[3]));
    r.normalWord = packNormal(r.normal);
  }

  Float3 sh0 = {c.luts[(C[3] & 255u) * 2 + 1], c.luts[((C[3] >> 8) & 255u) * 2 + 1],
                c.luts[((C[3] >> 16) & 255u) * 2 + 1]};
  float opacity = 0;
  for (int k = 0; k < 5; ++k) {
    const float *b = basisAt(c, at, 1, uint32_t(k) * uint32_t(c.sh0_stride) + residualCode(B[0], B[1], k));
    sh0.x += b[0];
    sh0.y += b[1];
    sh0.z += b[2];
    opacity += basisAt(c, at, 2, uint32_t(k) * uint32_t(c.opacity_stride) + residualCode(B[2], B[3], k))[0];
  }
  // The optional per-splat opacity factor in the words' top nibbles: 2^(-code/16).
  const float factor = std::exp2(-float((B[3] >> 28) | ((B[1] >> 28) << 4)) / 16.0f);
  opacity = std::min(std::max(opacity, 0.0f), 1.0f) * factor;
  if (at.thinned)
    opacity = 1.0f - std::pow(std::max(0.0f, 1.0f - opacity), at.densityExponent);
  r.opacity = opacity;

  const float SmallestScale = 1e-6f;
  r.scale = {std::max(c.luts[(A[3] & 255u) * 2], SmallestScale),
             std::max(c.luts[((A[3] >> 8) & 255u) * 2], SmallestScale),
             std::max(c.luts[((A[3] >> 16) & 255u) * 2], SmallestScale)};
  r.position = p;
  r.dc = {sh0.x * at.gain + at.dcOffset, sh0.y * at.gain + at.dcOffset, sh0.z * at.gain + at.dcOffset};

  // One word per plane carries three coefficients' codebook indices.
  const uint32_t splats = uint32_t(c.splats);
  const uint32_t booksTemporal = uint32_t(c.sh_planes) * 3u * uint32_t(c.entries_static);
  for (int co = 0; co < c.sh_coefficients; ++co) {
    const uint32_t word = uint32_t(co / 3) * splats + index;
    const uint32_t shift = uint32_t(20 - 10 * (co % 3));
    const uint32_t si = (c.sh_static[word] >> shift) & 1023u, ti = (c.sh_temporal[word] >> shift) & 1023u;
    const float *s = c.books + size_t(uint32_t(co) * uint32_t(c.entries_static) + si) * 4;
    const float *t = c.books + size_t(booksTemporal + at.frame * uint32_t(c.sh_planes) * 3u * uint32_t(c.entries_temporal) +
                                      uint32_t(co) * uint32_t(c.entries_temporal) + ti) * 4;
    r.sh[co] = {(s[0] + t[0]) * at.gain, (s[1] + t[1]) * at.gain, (s[2] + t[2]) * at.gain};
  }
  return r;
}

} // namespace vgspacked
