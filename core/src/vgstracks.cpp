// Encoding 3 reader: bones and tracks (FORMAT.md, "Encoding 3: bones and tracks, lossy").
// The normative arithmetic of that section; FrameDecoder calls into it.
#include "vgstracks.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace vgs {
namespace detail {
namespace {

template <class T> T load(const uint8_t *p) {
  T v;
  std::memcpy(&v, p, sizeof v);
  return v;
}
int64_t unzigzag(uint64_t z) { return int64_t(z >> 1) ^ -int64_t(z & 1); }
// One of the three 21-bit zigzag fields of a `21 21 21 1` word.
int64_t field21(uint64_t word, int k) { return unzigzag((word >> (21 * k)) & 0x1FFFFFu); }

const Bytes &array(const TrackSource &g, const char *name, uint64_t bytes) {
  const auto it = g.arrays->find(name);
  if (it == g.arrays->end() || it->second.size() != bytes)
    throw Error(std::string("invalid attribute shape: ") + name);
  return it->second;
}
const Bytes *optionalArray(const TrackSource &g, const char *name) {
  const auto it = g.arrays->find(name);
  return it == g.arrays->end() ? nullptr : &it->second;
}

// Unit quaternion (xyzw) of a rotation vector.
void quatExp(const double v[3], double q[4]) {
  const double theta = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  const double s = theta < 1e-12 ? 0.5 : std::sin(theta / 2) / theta;
  q[0] = v[0] * s, q[1] = v[1] * s, q[2] = v[2] * s, q[3] = std::cos(theta / 2);
}
// A track's residual rotation from its vector: (v / 2, 1) normalised. Exact for the
// encoder's inverse, v = 2 xyz / w, and no trigonometry per track per frame.
inline void residualQuat(const float v[3], float q[4]) {
  const float n = 1 / std::sqrt(1 + 0.25f * (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
  q[0] = 0.5f * v[0] * n, q[1] = 0.5f * v[1] * n, q[2] = 0.5f * v[2] * n, q[3] = n;
}
// a * b, xyzw.
inline void quatMul(const float a[4], const float b[4], float o[4]) {
  const float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
  const float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
  const float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
  const float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
  o[0] = x, o[1] = y, o[2] = z, o[3] = w;
}
inline void rotate(const float q[4], const float v[3], float o[3]) {
  // v + 2w (q x v) + 2 q x (q x v)
  const float t[3] = {2 * (q[1] * v[2] - q[2] * v[1]), 2 * (q[2] * v[0] - q[0] * v[2]),
                      2 * (q[0] * v[1] - q[1] * v[0])};
  o[0] = v[0] + q[3] * t[0] + (q[1] * t[2] - q[2] * t[1]);
  o[1] = v[1] + q[3] * t[1] + (q[2] * t[0] - q[0] * t[2]);
  o[2] = v[2] + q[3] * t[2] + (q[0] * t[1] - q[1] * t[0]);
}
// Shorter-arc slerp, normalised lerp when nearly equal (as motion samples).
inline void slerp(const float *a, const float *b, float f, float o[4]) {
  float d = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
  const float sign = d < 0 ? -1.0f : 1.0f;
  d *= sign;
  float wa = 1 - f, wb = f * sign;
  if (d < 0.9999995f) {
    const float theta = std::acos(std::min(d, 1.0f)), s = std::sin(theta);
    wa = std::sin((1 - f) * theta) / s;
    wb = std::sin(f * theta) / s * sign;
  }
  float n = 0;
  for (int k = 0; k < 4; ++k) {
    o[k] = wa * a[k] + wb * b[k];
    n += o[k] * o[k];
  }
  n = 1 / std::sqrt(std::max(n, 1e-30f));
  for (int k = 0; k < 4; ++k)
    o[k] *= n;
}

// Interval, fraction and sample time exactly as encoding 0 computes them.
struct Instant {
  uint64_t interval;
  float alpha, u;
};
Instant instant(double normalized, uint64_t intervals) {
  if (!std::isfinite(normalized) || normalized < 0 || normalized >= 1)
    throw Error("time must be in [0,1)");
  const float sampleTime = float(normalized) * float(intervals);
  const uint64_t frame = std::min<uint64_t>(uint64_t(std::floor(sampleTime)), intervals - 1);
  return {frame, sampleTime - float(frame), sampleTime};
}

// Every bone's pose at the instant: quaternion xyzw and origin.
void bonePoses(const TrackChunk &c, const Instant &at, std::vector<float> *q, std::vector<float> *o) {
  q->resize(size_t(c.bones * 4));
  o->resize(size_t(c.bones * 3));
  bonePosesAt(c, at.interval, at.alpha, q->data(), o->data());
}

// Value of a track's spline at sample time u, `width` components.
inline void spline(const float *coefs, int width, int degree, int knot, uint8_t first, bool constant,
                   float u, float *out) {
  for (int k = 0; k < width; ++k)
    out[k] = 0;
  if (constant) {
    for (int k = 0; k < width; ++k)
      out[k] = coefs[k];
    return;
  }
  const float x = u / float(knot);
  const int j0 = int(first) / knot - degree, fx = int(std::floor(x));
  for (int j = fx - degree; j <= fx; ++j) {
    const float w = splineBasis(degree, x - float(j));
    if (w == 0)
      continue;
    const float *c = coefs + (j - j0) * width;
    for (int k = 0; k < width; ++k)
      out[k] += w * c[k];
  }
}

} // namespace

void bonePosesAt(const TrackChunk &c, uint64_t interval, float alpha, float *rotations,
                 float *origins) {
  const uint64_t samples = c.intervals + 1;
  interval = std::min<uint64_t>(interval, c.intervals - 1);
  for (uint64_t b = 0; b < c.bones; ++b) {
    const uint64_t s = b * samples + interval;
    slerp(&c.boneRotation[size_t(s * 4)], &c.boneRotation[size_t((s + 1) * 4)], alpha,
          rotations + b * 4);
    for (int k = 0; k < 3; ++k) {
      const float a = c.boneOrigin[size_t(s * 3 + k)], z = c.boneOrigin[size_t((s + 1) * 3 + k)];
      origins[b * 3 + k] = a + (z - a) * alpha;
    }
  }
}

bool isTrackChunk(const std::map<std::string, Bytes> &shared) {
  return shared.count("track_parameters") != 0;
}

std::shared_ptr<const TrackChunk> buildTrackChunk(const std::vector<TrackSource> &groups,
                                                  bool positionsOnly) {
  if (groups.size() < 2)
    throw Error("no splat groups");
  auto c = std::make_shared<TrackChunk>();
  c->positionsOnly = positionsOnly;
  const TrackSource &shared = groups.front();
  c->intervals = shared.intervals;
  if (!c->intervals || c->intervals > 255)
    throw Error("invalid interval count");
  const uint64_t samples = c->intervals + 1;
  const uint64_t palette = shared.counts[0];
  c->bones = shared.counts[5];
  if (!c->bones || c->bones > 65536 || palette > 65536 || shared.counts[1] || shared.counts[2] ||
      shared.counts[3] || shared.counts[4])
    throw Error("invalid track dictionary");
  // ---- parameters
  double q[4];
  {
    const Bytes &p = array(shared, "track_parameters", 80);
    double v[10];
    for (int i = 0; i < 10; ++i)
      v[i] = load<double>(p.data() + i * 8);
    for (int i = 0; i < 4; ++i) {
      if (!std::isfinite(v[i]) || !(v[i] > 0))
        throw Error("invalid track quantisation step");
      q[i] = v[i];
    }
    for (int s = 0; s < 3; ++s) {
      const double d = v[4 + 2 * s], k = v[5 + 2 * s];
      if ((d != 1 && d != 2) || !(k >= 1 && k <= 255) || k != std::floor(k))
        throw Error("invalid track spline");
      c->degree[s] = int(d);
      c->knot[s] = int(k);
    }
  }
  const double qLocal = q[0], qBoneRotation = q[1], qBonePosition = q[2], qRotation = q[3];
  // ---- bones: integer sums of the steps along each bone's samples
  {
    const Bytes &r = array(shared, "bone_rotations", c->bones * samples * 8);
    const Bytes &t = array(shared, "bone_positions", c->bones * samples * 8);
    c->boneRotation.resize(size_t(c->bones * samples * 4));
    c->boneOrigin.resize(size_t(c->bones * samples * 3));
    const int64_t limit = int64_t(1) << 40;
    for (uint64_t b = 0; b < c->bones; ++b) {
      int64_t rs[3] = {}, ts[3] = {};
      for (uint64_t s = 0; s < samples; ++s) {
        const uint64_t row = b * samples + s;
        const uint64_t rw = load<uint64_t>(r.data() + row * 8), tw = load<uint64_t>(t.data() + row * 8);
        if ((rw >> 63) || (tw >> 63))
          throw Error("invalid bone row");
        double v[3];
        for (int k = 0; k < 3; ++k) {
          rs[k] += field21(rw, k);
          ts[k] += field21(tw, k);
          if (rs[k] > limit || rs[k] < -limit || ts[k] > limit || ts[k] < -limit)
            throw Error("bone outside its range");
          v[k] = double(rs[k]) * qBoneRotation;
          c->boneOrigin[size_t(row * 3 + k)] = float(double(ts[k]) * qBonePosition);
        }
        double quat[4];
        quatExp(v, quat);
        for (int k = 0; k < 4; ++k)
          c->boneRotation[size_t(row * 4 + k)] = float(quat[k]);
      }
    }
  }
  // ---- books
  std::vector<float> scaleBook, colorBook, shnBook;
  auto book = [&](const char *name, std::vector<float> *out) {
    const Bytes *b = optionalArray(shared, name);
    if (!b || b->empty() || b->size() % 4 || b->size() > 1024)
      throw Error(std::string("invalid attribute shape: ") + name);
    out->resize(b->size() / 4);
    for (size_t i = 0; i < out->size(); ++i) {
      (*out)[i] = load<float>(b->data() + i * 4);
      if (!std::isfinite((*out)[i]))
        throw Error(std::string("invalid book value: ") + name);
    }
  };
  if (!positionsOnly) {
    book("track_scale_book", &scaleBook);
    book("track_color_book", &colorBook);
    for (float &v : scaleBook)
      v = std::exp(v);
  }
  uint64_t shCoefficients = 0;
  if (!positionsOnly && optionalArray(shared, "track_sh_palette")) {
    book("track_shn_book", &shnBook);
    const Bytes &pal = *optionalArray(shared, "track_sh_palette");
    if (!palette || pal.size() % (palette * 3))
      throw Error("invalid attribute shape: track_sh_palette");
    shCoefficients = pal.size() / (palette * 3);
    if (shCoefficients != 3 && shCoefficients != 8 && shCoefficients != 15)
      throw Error("invalid SH palette");
    c->shCoefficients = int(shCoefficients);
    c->palette.resize(pal.size());
    for (size_t i = 0; i < pal.size(); ++i) {
      if (pal[i] >= shnBook.size())
        throw Error("SH book index out of range");
      c->palette[i] = shnBook[pal[i]];
    }
  }
  // ---- tracks
  uint64_t total = 0;
  for (size_t gi = 1; gi < groups.size(); ++gi) {
    if (groups[gi].intervals != c->intervals || groups[gi].splats > 10000000)
      throw Error("invalid splat group");
    total += groups[gi].splats;
  }
  c->tracks = total;
  c->bone.resize(size_t(total));
  c->first.resize(size_t(total));
  c->end.resize(size_t(total));
  c->local.resize(size_t(total * 3));
  if (!positionsOnly) {
    c->modes.resize(size_t(total));
    c->base.resize(size_t(total * 4));
    c->scale.resize(size_t(total * 3));
    c->rotationAt.resize(size_t(total));
    c->opacityAt.resize(size_t(total));
    c->colorAt.resize(size_t(total));
    if (shCoefficients)
      c->shLabel.resize(size_t(total));
  }
  bool anyNormals = false;
  for (size_t gi = 1; gi < groups.size(); ++gi)
    anyNormals = anyNormals || optionalArray(groups[gi], "normals");
  if (anyNormals && !positionsOnly) {
    c->normals.assign(size_t(total * 2), 0);
    c->scaleIndices.assign(size_t(total * 3), 0);
  }
  uint64_t at = 0;
  for (size_t gi = 1; gi < groups.size(); ++gi) {
    const TrackSource &g = groups[gi];
    const uint64_t n = g.splats;
    const Bytes &lives = array(g, "track_lives", n * 2);
    const Bytes &bones = array(g, "track_bones", n * 4);
    const Bytes &locals = array(g, "track_locals", n * 8);
    for (uint64_t i = 0; i < n; ++i) {
      const uint8_t b = lives[size_t(i * 2)], e = lives[size_t(i * 2 + 1)];
      const uint32_t bone = load<uint32_t>(bones.data() + i * 4);
      const uint64_t lw = load<uint64_t>(locals.data() + i * 8);
      if (b >= e || e > c->intervals || bone >= c->bones || (lw >> 63))
        throw Error("invalid track");
      c->first[size_t(at + i)] = b;
      c->end[size_t(at + i)] = e;
      c->bone[size_t(at + i)] = bone;
      for (int k = 0; k < 3; ++k)
        c->local[size_t((at + i) * 3 + k)] = float(double(field21(lw, k)) * qLocal);
    }
    if (!positionsOnly) {
      const Bytes &rotations = array(g, "track_rotations", n * 4);
      const Bytes &scales = array(g, "track_scales", n * 3);
      const Bytes &modes = array(g, "track_modes", n);
      // Coefficient counts first: they size the coefficient arrays the reader checks.
      uint64_t rotationRows = 0, opacityRows = 0, colorRows = 0;
      std::vector<uint32_t> counts(size_t(n * 3));
      for (uint64_t i = 0; i < n; ++i) {
        const uint8_t mode = modes[size_t(i)];
        if (mode > 7)
          throw Error("invalid track mode");
        const uint64_t b = c->first[size_t(at + i)], e = c->end[size_t(at + i)];
        uint64_t *rows[3] = {&rotationRows, &opacityRows, &colorRows};
        for (int s = 0; s < 3; ++s) {
          const uint64_t k = (mode >> s) & 1 ? 1 : splineCount(c->degree[s], c->knot[s], b, e);
          counts[size_t(i * 3 + s)] = uint32_t(k);
          *rows[s] += k;
        }
      }
      const Bytes &rc = array(g, "track_rotation_coefs", rotationRows * 8);
      const Bytes &oc = array(g, "track_opacity_coefs", opacityRows);
      const Bytes &cc = array(g, "track_color_coefs", colorRows * 3);
      const uint64_t rBase = c->rotationCoefs.size() / 3, oBase = c->opacityCoefs.size(),
                     cBase = c->colorCoefs.size() / 3;
      c->rotationCoefs.reserve(size_t((rBase + rotationRows) * 3));
      c->opacityCoefs.reserve(size_t(oBase + opacityRows));
      c->colorCoefs.reserve(size_t((cBase + colorRows) * 3));
      for (uint64_t k = 0; k < rotationRows; ++k) {
        const uint64_t w = load<uint64_t>(rc.data() + k * 8);
        if (w >> 63)
          throw Error("invalid rotation coefficient");
        for (int a = 0; a < 3; ++a)
          c->rotationCoefs.push_back(float(double(field21(w, a)) * qRotation));
      }
      for (uint64_t k = 0; k < opacityRows; ++k)
        c->opacityCoefs.push_back(float(oc[size_t(k)]) / 255.0f);
      for (uint64_t k = 0; k < colorRows * 3; ++k) {
        if (cc[size_t(k)] >= colorBook.size())
          throw Error("colour book index out of range");
        c->colorCoefs.push_back(colorBook[cc[size_t(k)]]);
      }
      uint64_t r = rBase, o = oBase, col = cBase;
      for (uint64_t i = 0; i < n; ++i) {
        const size_t t = size_t(at + i);
        c->modes[t] = modes[size_t(i)];
        c->rotationAt[t] = uint32_t(r);
        c->opacityAt[t] = uint32_t(o);
        c->colorAt[t] = uint32_t(col);
        r += counts[size_t(i * 3)];
        o += counts[size_t(i * 3 + 1)];
        col += counts[size_t(i * 3 + 2)];
        // Base rotation: smallest three of w x y z, the largest at `mode`.
        const uint8_t *code = rotations.data() + i * 4;
        if (code[3] > 3)
          throw Error("invalid track rotation");
        float wxyz[4], sum = 0;
        for (int k = 0, j = 0; k < 4; ++k) {
          if (k == code[3])
            continue;
          wxyz[k] = (float(code[j++]) / 255.0f - 0.5f) * 1.41421356237f;
          sum += wxyz[k] * wxyz[k];
        }
        wxyz[code[3]] = std::sqrt(std::max(0.0f, 1 - sum));
        const float norm = 1 / std::sqrt(std::max(wxyz[0] * wxyz[0] + wxyz[1] * wxyz[1] +
                                                      wxyz[2] * wxyz[2] + wxyz[3] * wxyz[3],
                                                  1e-30f));
        c->base[t * 4] = wxyz[1] * norm, c->base[t * 4 + 1] = wxyz[2] * norm;
        c->base[t * 4 + 2] = wxyz[3] * norm, c->base[t * 4 + 3] = wxyz[0] * norm;
        // A constant residual is folded into the base once, not composed every frame.
        if (c->modes[t] & 1) {
          float residual[4], folded[4];
          residualQuat(&c->rotationCoefs[size_t(c->rotationAt[t]) * 3], residual);
          quatMul(&c->base[t * 4], residual, folded);
          std::memcpy(&c->base[t * 4], folded, sizeof folded);
        }
        for (int k = 0; k < 3; ++k) {
          const uint8_t si = scales[size_t(i * 3 + k)];
          if (si >= scaleBook.size())
            throw Error("scale book index out of range");
          c->scale[t * 3 + size_t(k)] = scaleBook[si];
        }
      }
      if (shCoefficients) {
        const Bytes &labels = array(g, "track_sh_labels", n * 4);
        for (uint64_t i = 0; i < n; ++i) {
          const uint32_t l = load<uint32_t>(labels.data() + i * 4);
          if (l >= palette)
            throw Error("SH palette index out of range");
          c->shLabel[size_t(at + i)] = l;
        }
      }
      if (const Bytes *normals = optionalArray(g, "normals")) {
        if (normals->size() != n * 2)
          throw Error("invalid attribute shape: normals");
        std::memcpy(c->normals.data() + at * 2, normals->data(), size_t(n * 2));
        std::memcpy(c->scaleIndices.data() + at * 3, scales.data(), size_t(n * 3));
      }
    }
    at += n;
  }
  return c;
}

void evaluateTracks(const TrackChunk &c, double normalized, bool includeSh, const Motion *motion,
                    Frame *out, size_t pieces, const FrameDecoder::Parallel &parallel) {
  if (c.positionsOnly)
    throw Error("this chunk was decoded for positions only");
  const Instant at = instant(normalized, c.intervals);
  std::vector<float> boneQ, boneO;
  bonePoses(c, at, &boneQ, &boneO);
  const uint64_t total = c.tracks;
  out->chunkIndex = 0;
  out->sampleIndex = int(at.interval);
  out->sampleAlpha = at.alpha;
  out->count = total;
  out->position.resize(size_t(total * 3));
  out->rotation.resize(size_t(total * 4));
  out->scale.resize(size_t(total * 3));
  out->opacity.resize(size_t(total));
  out->colorDc.resize(size_t(total * 3));
  out->active.resize(size_t(total));
  out->normal.assign(c.normals.empty() ? 0 : size_t(total * 3), 0.0f);
  const bool evaluateSh = includeSh && c.shCoefficients;
  out->shCoefficients = includeSh ? c.shCoefficients : 0;
  if (evaluateSh)
    out->shRest.resize(size_t(total * uint64_t(c.shCoefficients) * 3));
  else
    out->shRest.clear();

  double m[12] = {};
  float turn[4] = {0, 0, 0, 1}, motionScale = 1;
  bool rotateSh = false;
  float shBand[3][49] = {};
  if (motion) {
    motion->matrix(m);
    for (int k = 0; k < 4; ++k)
      turn[k] = float(motion->rotation[k]);
    motionScale = float(motion->scale);
    rotateSh = evaluateSh && !(turn[0] == 0 && turn[1] == 0 && turn[2] == 0);
    if (rotateSh) {
      double band[3][49];
      shRotationMatrices(motion->rotation, band[0], band[1], band[2]);
      for (int b = 0; b < 3; ++b)
        for (int k = 0; k < 49; ++k)
          shBand[b][k] = float(band[b][k]);
    }
  }
  const int coefficients = c.shCoefficients;

  const auto range = [&](uint64_t begin, uint64_t end) {
    for (uint64_t t = begin; t < end; ++t) {
      const uint8_t b = c.first[size_t(t)], e = c.end[size_t(t)], mode = c.modes[size_t(t)];
      const bool active = b <= at.interval && at.interval < e;
      out->active[size_t(t)] = active;
      // An inactive track is evaluated where its life is nearest, so every value is defined.
      const float u = std::min(std::max(at.u, float(b)), float(e));
      const float *bq = boneQ.data() + c.bone[size_t(t)] * 4;
      const float *bo = boneO.data() + c.bone[size_t(t)] * 3;
      float p[3];
      rotate(bq, &c.local[size_t(t * 3)], p);
      for (int k = 0; k < 3; ++k)
        p[k] += bo[k];
      float o = 0, col[3], q[4];
      if (mode & 1)
        quatMul(bq, &c.base[size_t(t * 4)], q);
      else {
        float r[3], residual[4], q1[4];
        spline(&c.rotationCoefs[size_t(c.rotationAt[size_t(t)]) * 3], 3, c.degree[0], c.knot[0], b,
               false, u, r);
        residualQuat(r, residual);
        quatMul(bq, &c.base[size_t(t * 4)], q1);
        quatMul(q1, residual, q);
      }
      spline(&c.opacityCoefs[size_t(c.opacityAt[size_t(t)])], 1, c.degree[1], c.knot[1], b,
             (mode >> 1) & 1, u, &o);
      spline(&c.colorCoefs[size_t(c.colorAt[size_t(t)]) * 3], 3, c.degree[2], c.knot[2], b,
             (mode >> 2) & 1, u, col);
      const float *s = &c.scale[size_t(t * 3)];
      float *P = out->position.data() + t * 3, *Q = out->rotation.data() + t * 4,
            *S = out->scale.data() + t * 3;
      if (motion) {
        for (int row = 0; row < 3; ++row)
          P[row] = float(m[row * 4] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3]);
        quatMul(turn, q, Q);
        for (int k = 0; k < 3; ++k)
          S[k] = s[k] * motionScale;
      } else {
        for (int k = 0; k < 3; ++k)
          P[k] = p[k], S[k] = s[k];
        for (int k = 0; k < 4; ++k)
          Q[k] = q[k];
      }
      const float n = 1 / std::sqrt(std::max(Q[0] * Q[0] + Q[1] * Q[1] + Q[2] * Q[2] + Q[3] * Q[3], 1e-30f));
      for (int k = 0; k < 4; ++k)
        Q[k] *= n;
      out->opacity[size_t(t)] = active ? std::min(1.0f, std::max(0.0f, o)) : 0.0f;
      for (int k = 0; k < 3; ++k)
        out->colorDc[size_t(t * 3 + k)] = col[k];
      if (evaluateSh) {
        float *dst = out->shRest.data() + t * uint64_t(coefficients) * 3;
        std::memcpy(dst, &c.palette[size_t(c.shLabel[size_t(t)]) * size_t(coefficients) * 3],
                    size_t(coefficients) * 3 * sizeof(float));
        if (rotateSh)
          for (int band = 0; band < 3; ++band) {
            const int firstCoef = band == 0 ? 0 : band == 1 ? 3 : 8, size = 3 + 2 * band;
            if (firstCoef + size > coefficients)
              break;
            float source[7][3];
            for (int k = 0; k < size; ++k)
              for (int ch = 0; ch < 3; ++ch)
                source[k][ch] = dst[(firstCoef + k) * 3 + ch];
            for (int row = 0; row < size; ++row)
              for (int ch = 0; ch < 3; ++ch) {
                float v = 0;
                for (int k = 0; k < size; ++k)
                  v += shBand[band][row * size + k] * source[k][ch];
                dst[(firstCoef + row) * 3 + ch] = v;
              }
          }
      }
      if (!c.normals.empty()) {
        float v[3];
        decodeNormal(&c.normals[size_t(t * 2)], &c.scaleIndices[size_t(t * 3)], v);
        rotate(Q, v, out->normal.data() + t * 3);
      }
    }
  };
  constexpr uint64_t perPiece = 16384;
  const size_t useful = size_t(std::max<uint64_t>(1, total / perPiece));
  const size_t split = parallel ? std::min(pieces, useful) : 1;
  if (split <= 1) {
    range(0, total);
    return;
  }
  parallel(split, [&](size_t piece) { range(total * piece / split, total * (piece + 1) / split); });
}

void evaluateTrackPositions(const TrackChunk &c, double normalized, const Motion *motion,
                            std::vector<float> *out) {
  const Instant at = instant(normalized, c.intervals);
  std::vector<float> boneQ, boneO;
  bonePoses(c, at, &boneQ, &boneO);
  double m[12] = {};
  if (motion)
    motion->matrix(m);
  out->resize(size_t(c.tracks * 3));
  for (uint64_t t = 0; t < c.tracks; ++t) {
    const float *bq = boneQ.data() + c.bone[size_t(t)] * 4, *bo = boneO.data() + c.bone[size_t(t)] * 3;
    float p[3];
    rotate(bq, &c.local[size_t(t * 3)], p);
    for (int k = 0; k < 3; ++k)
      p[k] += bo[k];
    float *P = out->data() + t * 3;
    if (motion)
      for (int row = 0; row < 3; ++row)
        P[row] = float(m[row * 4] * p[0] + m[row * 4 + 1] * p[1] + m[row * 4 + 2] * p[2] + m[row * 4 + 3]);
    else
      P[0] = p[0], P[1] = p[1], P[2] = p[2];
  }
}

} // namespace detail
} // namespace vgs
