// Encoding 3 writer: an encoding-0 chunk refitted as bones and tracks (FORMAT.md,
// "Encoding 3: bones and tracks, lossy", "Writing one"). Nothing here is trained: rigid
// bones by k-means and Kabsch, per-track splines by least squares, codebooks by Lloyd.
#include "vgscodec.h"
#include "vgsframe.h"
#include "vgsinternal.h"
#include "vgstracks.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <exception>
#include <limits>
#include <string>
#include <numeric>
#include <thread>

namespace vgs {
namespace {

constexpr double Pi = 3.14159265358979323846;

// ---- threads -------------------------------------------------------------------------
template <class F> void parallelFor(size_t n, size_t threads, F &&f) {
  threads = std::max<size_t>(1, std::min(threads, n / 256 + 1));
  if (threads == 1) {
    f(size_t(0), n, size_t(0));
    return;
  }
  // An exception escaping a thread ends the process: the first one is rethrown here.
  std::vector<std::thread> pool;
  std::vector<std::exception_ptr> failed(threads);
  for (size_t t = 0; t < threads; ++t)
    pool.emplace_back([&, t] {
      try {
        f(n * t / threads, n * (t + 1) / threads, t);
      } catch (...) {
        failed[t] = std::current_exception();
      }
    });
  for (auto &th : pool)
    th.join();
  for (const auto &e : failed)
    if (e)
      std::rethrow_exception(e);
}

// ---- small maths ---------------------------------------------------------------------
struct Quat {
  double x = 0, y = 0, z = 0, w = 1;
};
Quat mul(const Quat &a, const Quat &b) {
  return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
Quat conj(const Quat &q) { return {-q.x, -q.y, -q.z, q.w}; }
double dot(const Quat &a, const Quat &b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
Quat normalized(Quat q) {
  const double n = std::sqrt(std::max(dot(q, q), 1e-300));
  return {q.x / n, q.y / n, q.z / n, q.w / n};
}
Quat expq(const double v[3]) {
  const double t = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  const double s = t < 1e-12 ? 0.5 : std::sin(t / 2) / t;
  return {v[0] * s, v[1] * s, v[2] * s, std::cos(t / 2)};
}
void logq(Quat q, double v[3]) {
  if (q.w < 0)
    q = {-q.x, -q.y, -q.z, -q.w};
  const double s = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
  const double f = s > 1e-12 ? 2 * std::atan2(s, q.w) / s : 2.0;
  v[0] = q.x * f, v[1] = q.y * f, v[2] = q.z * f;
}
void rotate(const Quat &q, const double v[3], double o[3]) {
  const double t[3] = {2 * (q.y * v[2] - q.z * v[1]), 2 * (q.z * v[0] - q.x * v[2]),
                       2 * (q.x * v[1] - q.y * v[0])};
  o[0] = v[0] + q.w * t[0] + (q.y * t[2] - q.z * t[1]);
  o[1] = v[1] + q.w * t[1] + (q.z * t[0] - q.x * t[2]);
  o[2] = v[2] + q.w * t[2] + (q.x * t[1] - q.y * t[0]);
}
// Rotation (as a quaternion) best taking points x to points y, from S = sum (x - mx)(y - my)^T:
// Horn's method, the eigenvector of the largest eigenvalue of a symmetric 4x4.
Quat horn(const double S[9]) {
  const double xx = S[0], xy = S[1], xz = S[2], yx = S[3], yy = S[4], yz = S[5], zx = S[6], zy = S[7], zz = S[8];
  double N[4][4] = {{xx + yy + zz, yz - zy, zx - xz, xy - yx},
                    {yz - zy, xx - yy - zz, xy + yx, zx + xz},
                    {zx - xz, xy + yx, -xx + yy - zz, yz + zy},
                    {xy - yx, zx + xz, yz + zy, -xx - yy + zz}};
  double V[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
  for (int sweep = 0; sweep < 30; ++sweep) {
    double off = 0;
    for (int p = 0; p < 4; ++p)
      for (int q = p + 1; q < 4; ++q)
        off += N[p][q] * N[p][q];
    if (off < 1e-30)
      break;
    for (int p = 0; p < 4; ++p)
      for (int q = p + 1; q < 4; ++q) {
        if (std::abs(N[p][q]) < 1e-300)
          continue;
        const double theta = (N[q][q] - N[p][p]) / (2 * N[p][q]);
        const double t = (theta >= 0 ? 1 : -1) / (std::abs(theta) + std::sqrt(theta * theta + 1));
        const double c = 1 / std::sqrt(t * t + 1), s = t * c;
        for (int k = 0; k < 4; ++k) {
          const double a = N[k][p], b = N[k][q];
          N[k][p] = c * a - s * b, N[k][q] = s * a + c * b;
        }
        for (int k = 0; k < 4; ++k) {
          const double a = N[p][k], b = N[q][k];
          N[p][k] = c * a - s * b, N[q][k] = s * a + c * b;
        }
        for (int k = 0; k < 4; ++k) {
          const double a = V[k][p], b = V[k][q];
          V[k][p] = c * a - s * b, V[k][q] = s * a + c * b;
        }
      }
  }
  int best = 0;
  for (int k = 1; k < 4; ++k)
    if (N[k][k] > N[best][best])
      best = k;
  Quat q{V[1][best], V[2][best], V[3][best], V[0][best]};
  q = normalized(q);
  if (q.w < 0)
    q = {-q.x, -q.y, -q.z, -q.w};
  return q;
}

uint64_t zigzag(int64_t v) { return (uint64_t(v) << 1) ^ uint64_t(v >> 63); }
int64_t field(double v, double step, const char *what) {
  const double q = std::round(v / step);
  if (!(std::abs(q) < double(1 << 20) - 1))
    throw Error(std::string("lossy ") + what + " outside its 21-bit field: " + std::to_string(v));
  return int64_t(q);
}
uint64_t pack21(int64_t a, int64_t b, int64_t c) {
  // A bone's steps are differences of fields, so they can need a bit more than either.
  for (const int64_t v : {a, b, c})
    if (v >= (int64_t(1) << 20) || v < -(int64_t(1) << 20))
      throw Error("lossy step outside its 21-bit field");
  return zigzag(a) | (zigzag(b) << 21) | (zigzag(c) << 42);
}

// 1D codebook of at most 256 sorted entries by Lloyd iterations from quantiles.
std::vector<float> codebook1d(std::vector<float> values, size_t entries = 256) {
  if (values.empty())
    return {0.0f};
  std::sort(values.begin(), values.end());
  entries = std::min(entries, values.size());
  std::vector<double> cb(entries);
  for (size_t i = 0; i < entries; ++i)
    cb[i] = values[std::min(values.size() - 1, size_t((double(i) + 0.5) / double(entries) * double(values.size())))];
  std::vector<double> sum(entries);
  std::vector<uint64_t> count(entries);
  for (int iter = 0; iter < 12; ++iter) {
    std::fill(sum.begin(), sum.end(), 0.0);
    std::fill(count.begin(), count.end(), 0);
    size_t k = 0;
    for (float v : values) {          // values sorted: the nearest entry only moves forward
      while (k + 1 < entries && std::abs(cb[k + 1] - v) <= std::abs(cb[k] - v))
        ++k;
      sum[k] += v;
      ++count[k];
    }
    for (size_t i = 0; i < entries; ++i)
      if (count[i])
        cb[i] = sum[i] / double(count[i]);
    std::sort(cb.begin(), cb.end());
  }
  cb.erase(std::unique(cb.begin(), cb.end()), cb.end());
  std::vector<float> out(cb.size());
  std::transform(cb.begin(), cb.end(), out.begin(), [](double v) { return float(v); });
  return out;
}
uint8_t nearest(const std::vector<float> &cb, float v) {
  const auto it = std::lower_bound(cb.begin(), cb.end(), v);
  size_t i = size_t(it - cb.begin());
  if (i == cb.size())
    return uint8_t(i - 1);
  if (i > 0 && std::abs(cb[i - 1] - v) <= std::abs(cb[i] - v))
    --i;
  return uint8_t(i);
}

// k-means on rows of `dim` floats: centres trained on a sample, then every row assigned.
std::vector<uint32_t> kmeans(const std::vector<float> &rows, size_t dim, size_t k, size_t threads,
                             std::vector<float> *centres) {
  const size_t n = rows.size() / dim;
  k = std::min(k, n);
  centres->assign(k * dim, 0.0f);
  std::vector<uint32_t> label(n, 0);
  if (!k)
    return label;
  const size_t trainCount = std::min<size_t>(n, 32768);
  std::vector<size_t> train(trainCount);
  for (size_t i = 0; i < trainCount; ++i)
    train[i] = i * n / trainCount;
  for (size_t c = 0; c < k; ++c)
    std::memcpy(&(*centres)[c * dim], &rows[train[c * trainCount / k] * dim], dim * sizeof(float));
  auto assign = [&](const std::vector<size_t> *subset, std::vector<uint32_t> &out) {
    const size_t m = subset ? subset->size() : n;
    parallelFor(m, threads, [&](size_t begin, size_t end, size_t) {
      for (size_t i = begin; i < end; ++i) {
        const float *x = &rows[(subset ? (*subset)[i] : i) * dim];
        float best = std::numeric_limits<float>::max();
        uint32_t arg = 0;
        for (size_t c = 0; c < k; ++c) {
          const float *y = &(*centres)[c * dim];
          float d = 0;
          for (size_t j = 0; j < dim; ++j) {
            const float t = x[j] - y[j];
            d += t * t;
          }
          if (d < best)
            best = d, arg = uint32_t(c);
        }
        out[i] = arg;
      }
    });
  };
  auto update = [&](const std::vector<size_t> *subset, const std::vector<uint32_t> &lab) {
    std::vector<double> sum(k * dim, 0.0);
    std::vector<uint64_t> count(k, 0);
    const size_t m = subset ? subset->size() : n;
    for (size_t i = 0; i < m; ++i) {
      const float *x = &rows[(subset ? (*subset)[i] : i) * dim];
      ++count[lab[i]];
      for (size_t j = 0; j < dim; ++j)
        sum[lab[i] * dim + j] += x[j];
    }
    for (size_t c = 0; c < k; ++c)
      if (count[c])
        for (size_t j = 0; j < dim; ++j)
          (*centres)[c * dim + j] = float(sum[c * dim + j] / double(count[c]));
  };
  std::vector<uint32_t> trainLabel(trainCount);
  for (int iter = 0; iter < 8; ++iter) {
    assign(&train, trainLabel);
    update(&train, trainLabel);
  }
  assign(nullptr, label);
  update(nullptr, label);
  assign(nullptr, label);
  return label;
}

uint64_t morton(const int64_t q[3]) {
  uint64_t key = 0;
  for (int b = 0; b < 21; ++b)
    for (int a = 0; a < 3; ++a)
      key |= ((uint64_t(q[a]) >> b) & 1) << (3 * b + a);
  return key;
}

// ---- pages ---------------------------------------------------------------------------
DecodedPage page(uint32_t attribute, uint32_t group, Spec spec, Bytes bytes) {
  DecodedPage p;
  p.descriptor.attribute = attribute;
  p.descriptor.group = group;
  p.descriptor.layer = detail::layer(attribute);
  p.descriptor.spec = std::move(spec);
  p.descriptor.totalRows = p.descriptor.spec.rows;
  p.descriptor.decodedSize = bytes.size();
  p.bytes = std::move(bytes);
  return p;
}
Spec packedSpec(uint64_t rows, uint32_t width, std::vector<int> fields) {
  Spec s;
  s.kind = 2;
  s.family = 0;
  s.width = width;
  s.rows = rows;
  s.fields = std::move(fields);
  return s;
}
Spec bytesSpec(uint64_t rows, size_t columns) {
  Spec s;
  s.kind = 1;
  s.family = 3;
  s.rows = rows;
  s.fields.assign(columns, 0);
  return s;
}
template <class T> void put(Bytes &b, T v) {
  const size_t at = b.size();
  b.resize(at + sizeof v);
  std::memcpy(b.data() + at, &v, sizeof v);
}

} // namespace

DecodedChunk lossyChunk(const DecodedChunk &source, uint32_t shDegree, const LossyOptions &o) {
  const size_t threads = o.threads ? o.threads : std::max<size_t>(1, std::min<size_t>(16, std::thread::hardware_concurrency()));
  // The motion, if any, is carried over as it is: fit the capture in its own space.
  DecodedChunk still = source;
  const DecodedPage *motionPage = nullptr;
  for (const auto &p : source.pages)
    if (p.descriptor.attribute == MotionSamples)
      motionPage = &p;
  still.pages.erase(std::remove_if(still.pages.begin(), still.pages.end(),
                                   [](const DecodedPage &p) { return p.descriptor.attribute == MotionSamples; }),
                    still.pages.end());
  const FrameDecoder decoder(still);
  const uint64_t intervals = source.groups.front().intervals, S = intervals + 1;
  const bool withSh = shDegree > 0;

  // ---- every record at every sample
  std::vector<Frame> frames(static_cast<size_t>(S));
  for (uint64_t s = 0; s < S; ++s) {
    const double nt = s < intervals ? double(s) / double(intervals) : 1.0 - 1e-9;
    decoder.evaluateInto(nt, withSh, &frames[size_t(s)]);
  }
  const uint64_t records = frames[0].count;
  const int coeffs = withSh ? frames[0].shCoefficients : 0;
  const bool withNormals = !frames[0].normal.empty();
  // Lives in intervals: from the active flags, contiguous by construction of encoding 0.
  std::vector<uint32_t> index;                       // record of each track
  std::vector<uint8_t> first, end;
  for (uint64_t r = 0; r < records; ++r) {
    int64_t b = -1, e = -1;
    for (uint64_t s = 0; s < intervals; ++s)
      if (frames[size_t(s)].active[size_t(r)]) {
        if (b < 0)
          b = int64_t(s);
        e = int64_t(s) + 1;
      }
    if (b < 0)
      continue;                                      // never shown: not stored
    index.push_back(uint32_t(r));
    first.push_back(uint8_t(b));
    end.push_back(uint8_t(e));
  }
  const size_t n = index.size();
  auto P = [&](size_t t, uint64_t s, int k) { return double(frames[size_t(s)].position[size_t(index[t]) * 3 + size_t(k)]); };
  auto R = [&](size_t t, uint64_t s) {
    const float *q = &frames[size_t(s)].rotation[size_t(index[t]) * 4];
    return Quat{q[0], q[1], q[2], q[3]};
  };
  auto mid = [&](size_t t) { return uint64_t(first[t]) + (uint64_t(end[t]) - first[t] + 1) / 2; };

  // ---- bones: k-means centres over the mid-life positions
  size_t K = std::max<size_t>(1, std::min<size_t>(o.bones, n));
  std::vector<double> X(n * 3);
  for (size_t t = 0; t < n; ++t)
    for (int k = 0; k < 3; ++k)
      X[t * 3 + size_t(k)] = P(t, mid(t), k);
  std::vector<uint32_t> bone(n, 0);
  {
    std::vector<float> rows(X.size()), centres;
    std::transform(X.begin(), X.end(), rows.begin(), [](double v) { return float(v); });
    if (n)
      bone = kmeans(rows, 3, K, threads, &centres);
  }
  std::vector<double> local = X;                     // position in the bone's rest frame
  // Pose of bone k at sample s: rotation (quaternion) and translation, y = R x + T.
  std::vector<Quat> boneQ(size_t(S) * K);
  std::vector<double> boneT(size_t(S) * K * 3, 0.0);
  auto kabsch = [&]() {
    parallelFor(size_t(S), threads, [&](size_t begin, size_t stop, size_t) {
      std::vector<double> acc(K * 16);
      for (size_t s = begin; s < stop; ++s) {
        std::fill(acc.begin(), acc.end(), 0.0);
        for (size_t t = 0; t < n; ++t) {
          if (s < first[t] || s > end[t])
            continue;
          double *a = &acc[size_t(bone[t]) * 16];
          const double *x = &local[t * 3];
          const double y[3] = {P(t, s, 0), P(t, s, 1), P(t, s, 2)};
          a[0] += 1;
          for (int i = 0; i < 3; ++i) {
            a[1 + i] += x[i];
            a[4 + i] += y[i];
            for (int j = 0; j < 3; ++j)
              a[7 + i * 3 + j] += x[i] * y[j];
          }
        }
        for (size_t k = 0; k < K; ++k) {
          const double *a = &acc[k * 16];
          Quat q;
          double T[3] = {0, 0, 0};
          if (a[0] > 0) {
            double mx[3], my[3], Sm[9];
            for (int i = 0; i < 3; ++i)
              mx[i] = a[1 + i] / a[0], my[i] = a[4 + i] / a[0];
            for (int i = 0; i < 3; ++i)
              for (int j = 0; j < 3; ++j)
                Sm[i * 3 + j] = a[7 + i * 3 + j] - a[0] * mx[i] * my[j];
            q = horn(Sm);
            double rx[3];
            rotate(q, mx, rx);
            for (int i = 0; i < 3; ++i)
              T[i] = my[i] - rx[i];
          }
          boneQ[s * K + k] = q;
          for (int i = 0; i < 3; ++i)
            boneT[(s * K + k) * 3 + size_t(i)] = T[i];
        }
      }
    });
  };
  // Rest position of a track on bone k, and how far its path is from that bone's motion:
  // v_s = R_s^T (p_s - T_s) is constant for a perfect fit; its mean is the rest position
  // and its variance the error.
  auto fitOn = [&](size_t t, size_t k, double rest[3]) {
    double sum[3] = {0, 0, 0}, sq = 0;
    int count = 0;
    for (uint64_t s = first[t]; s <= end[t]; ++s) {
      const double d[3] = {P(t, s, 0) - boneT[(s * K + k) * 3], P(t, s, 1) - boneT[(s * K + k) * 3 + 1],
                           P(t, s, 2) - boneT[(s * K + k) * 3 + 2]};
      double v[3];
      rotate(conj(boneQ[s * K + k]), d, v);
      for (int i = 0; i < 3; ++i)
        sum[i] += v[i], sq += v[i] * v[i];
      ++count;
    }
    for (int i = 0; i < 3; ++i)
      rest[i] = sum[i] / count;
    return sq / count - (rest[0] * rest[0] + rest[1] * rest[1] + rest[2] * rest[2]);
  };
  for (uint32_t iter = 0; iter < o.iterations && n; ++iter) {
    kabsch();
    // Candidates: the bones nearest the track at its mid-life sample.
    std::vector<double> centre(K * 3, 0.0);
    std::vector<double> count(K, 0.0);
    for (size_t t = 0; t < n; ++t) {
      count[bone[t]] += 1;
      for (int i = 0; i < 3; ++i)
        centre[size_t(bone[t]) * 3 + size_t(i)] += local[t * 3 + size_t(i)];
    }
    for (size_t k = 0; k < K; ++k)
      for (int i = 0; i < 3; ++i)
        centre[k * 3 + size_t(i)] /= std::max(count[k], 1.0);
    parallelFor(n, threads, [&](size_t begin, size_t stop, size_t) {
      const size_t C = std::min<size_t>(o.candidates, K);
      std::vector<std::pair<double, uint32_t>> near;
      for (size_t t = begin; t < stop; ++t) {
        const uint64_t s = mid(t);
        near.clear();
        for (size_t k = 0; k < K; ++k) {
          double w[3];
          rotate(boneQ[s * K + k], &centre[k * 3], w);
          double d = 0;
          for (int i = 0; i < 3; ++i) {
            const double e = w[i] + boneT[(s * K + k) * 3 + size_t(i)] - P(t, s, i);
            d += e * e;
          }
          near.push_back({d, uint32_t(k)});
        }
        std::partial_sort(near.begin(), near.begin() + ptrdiff_t(C), near.end());
        double bestErr = 0, bestRest[3];
        uint32_t best = bone[t];
        bestErr = fitOn(t, best, bestRest);
        for (size_t c = 0; c < C; ++c) {
          if (near[c].second == bone[t])
            continue;
          double rest[3];
          const double err = fitOn(t, near[c].second, rest);
          if (err < bestErr)
            bestErr = err, best = near[c].second, std::copy(rest, rest + 3, bestRest);
        }
        bone[t] = best;
        std::copy(bestRest, bestRest + 3, &local[t * 3]);
      }
    });
  }
  if (n)
    kabsch();

  const int deg[3] = {o.rotationDegree, o.opacityDegree, o.colorDegree};
  const int knot[3] = {o.rotationKnot, o.opacityKnot, o.colorKnot};
  struct Track {
    int64_t local[3];
    uint8_t rotation[4];
    uint8_t mode = 0;
    std::vector<double> coefs[3];
    float logScale[3];
  };
  std::vector<Track> tracks;
  std::vector<uint32_t> boneOrder, boneLabel;
  std::vector<int64_t> qRot, qPos;
  std::vector<Quat> poseQ;                           // dequantised, as the reader has them
  std::vector<double> centre, poseO;
  // How far each track, as the reader will evaluate it, lands from the source: see below.
  std::vector<double> miss(n, 0.0);
  for (int pass = 0;; ++pass) {
    // ---- bones quantised: rotation vectors and the bone centre's path
    centre.assign(K * 3, 0.0);
    std::vector<double> count(K, 0.0);
    for (size_t t = 0; t < n; ++t) {
      count[bone[t]] += 1;
      for (int i = 0; i < 3; ++i)
        centre[size_t(bone[t]) * 3 + size_t(i)] += local[t * 3 + size_t(i)];
    }
    for (size_t k = 0; k < K; ++k)
      for (int i = 0; i < 3; ++i)
        centre[k * 3 + size_t(i)] /= std::max(count[k], 1.0);
    // Bones in Morton order of their centres, so tracks sorted by bone are near in space.
    boneOrder.assign(K, 0);
    boneLabel.assign(K, 0);
    {
      double lo[3] = {1e300, 1e300, 1e300};
      for (size_t k = 0; k < K; ++k)
        for (int i = 0; i < 3; ++i)
          lo[i] = std::min(lo[i], centre[k * 3 + size_t(i)]);
      std::vector<uint64_t> key(K);
      for (size_t k = 0; k < K; ++k) {
        int64_t q[3];
        for (int i = 0; i < 3; ++i)
          q[i] = int64_t(std::min(2097151.0, std::max(0.0, (centre[k * 3 + size_t(i)] - lo[i]) / 1e-3)));
        key[k] = morton(q);
      }
      std::iota(boneOrder.begin(), boneOrder.end(), 0u);
      std::stable_sort(boneOrder.begin(), boneOrder.end(), [&](uint32_t a, uint32_t b) { return key[a] < key[b]; });
      for (size_t k = 0; k < K; ++k)
        boneLabel[boneOrder[k]] = uint32_t(k);
    }
    qRot.assign(size_t(S) * K * 3, 0);
    qPos.assign(size_t(S) * K * 3, 0);
    poseQ.assign(size_t(S) * K, Quat{});
    poseO.assign(size_t(S) * K * 3, 0.0);
    for (uint64_t s = 0; s < S; ++s)
      for (size_t k = 0; k < K; ++k) {
        double v[3], o3[3];
        logq(boneQ[s * K + k], v);
        rotate(boneQ[s * K + k], &centre[k * 3], o3);
        double vq[3];
        for (int i = 0; i < 3; ++i) {
          qRot[(s * K + k) * 3 + size_t(i)] = field(v[i], o.qBoneRotation, "bone rotation");
          vq[i] = double(qRot[(s * K + k) * 3 + size_t(i)]) * o.qBoneRotation;
          qPos[(s * K + k) * 3 + size_t(i)] = field(o3[i] + boneT[(s * K + k) * 3 + size_t(i)], o.qBonePosition, "bone position");
          poseO[(s * K + k) * 3 + size_t(i)] = double(qPos[(s * K + k) * 3 + size_t(i)]) * o.qBonePosition;
        }
        // Through float, as the reader holds it.
        const Quat e = expq(vq);
        poseQ[s * K + k] = normalized({float(e.x), float(e.y), float(e.z), float(e.w)});
      }

    // ---- tracks
    tracks.assign(n, Track{});
    parallelFor(n, threads, [&](size_t begin, size_t stop, size_t) {
      std::vector<double> values, B, A, rhs;
      for (size_t t = begin; t < stop; ++t) {
        Track &tr = tracks[t];
        const size_t k = bone[t];
        for (int i = 0; i < 3; ++i)
          tr.local[i] = field(local[t * 3 + size_t(i)] - centre[k * 3 + size_t(i)], o.qLocal, "local position");
        const uint64_t b = first[t], e = end[t], L = e - b + 1, m = b + L / 2;
        // Rotation relative to the bone, sign-continuous about mid-life.
        std::vector<Quat> rel(L);
        for (uint64_t s = b; s <= e; ++s)
          rel[s - b] = mul(conj(poseQ[s * K + k]), normalized(R(t, s)));
        const Quat ref = rel[m - b];
        for (auto &q : rel)
          if (dot(q, ref) < 0)
            q = {-q.x, -q.y, -q.z, -q.w};
        // Base: smallest three of w x y z at 8 bits, dequantised as the reader does.
        Quat base;
        {
          const Quat r = normalized(ref);
          double wxyz[4] = {r.w, r.x, r.y, r.z};
          int big = 0;
          for (int i = 1; i < 4; ++i)
            if (std::abs(wxyz[i]) > std::abs(wxyz[big]))
              big = i;
          if (wxyz[big] < 0)
            for (double &c : wxyz)
              c = -c;
          double dq[4], sum = 0;
          for (int i = 0, j = 0; i < 4; ++i) {
            if (i == big)
              continue;
            const int code = int(std::min(255.0, std::max(0.0, std::round((wxyz[i] / std::sqrt(2.0) + 0.5) * 255))));
            tr.rotation[j++] = uint8_t(code);
            dq[i] = (float(code) / 255.0f - 0.5f) * 1.41421356237f;
            sum += dq[i] * dq[i];
          }
          tr.rotation[3] = uint8_t(big);
          dq[big] = std::sqrt(std::max(0.0, 1 - sum));
          base = normalized({dq[1], dq[2], dq[3], dq[0]});
          // Values per sample: residual rotation vector, opacity, colour.
          values.assign(size_t(L) * 7, 0.0);
          for (uint64_t s = b; s <= e; ++s) {
            // The residual's vector as the reader maps it back: 2 xyz / w, w kept positive.
            Quat d = mul(conj(base), rel[s - b]);
            if (d.w < 0)
              d = {-d.x, -d.y, -d.z, -d.w};
            // Past 170 degrees the vector runs off to infinity; the few tracks that turn that
            // far from their mid-life pose against their bone stop there.
            const double w = std::max(d.w, std::cos(85.0 * Pi / 180) * std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z));
            const double v[3] = {2 * d.x / w, 2 * d.y / w, 2 * d.z / w};
            double *row = &values[(s - b) * 7];
            for (int i = 0; i < 3; ++i)
              row[i] = v[i];
            row[3] = frames[size_t(s)].opacity[index[t]];
            for (int i = 0; i < 3; ++i)
              row[4 + i] = frames[size_t(s)].colorDc[size_t(index[t]) * 3 + size_t(i)];
          }
        }
        const int offset[3] = {0, 3, 4}, width[3] = {3, 1, 3};
        const double tol[3] = {o.toleranceRotation, o.toleranceOpacity, o.toleranceColor};
        for (int sp = 0; sp < 3; ++sp) {
          const int w = width[sp];
          double mean[3] = {0, 0, 0}, dev = 0;
          for (uint64_t s = 0; s < L; ++s)
            for (int i = 0; i < w; ++i)
              mean[i] += values[s * 7 + size_t(offset[sp] + i)] / double(L);
          for (uint64_t s = 0; s < L; ++s) {
            double d = 0;
            for (int i = 0; i < w; ++i) {
              const double x = values[s * 7 + size_t(offset[sp] + i)] - mean[i];
              d = sp == 0 ? d + x * x : std::max(d, std::abs(x));
            }
            dev = std::max(dev, sp == 0 ? std::sqrt(d) : d);
          }
          if (dev < tol[sp]) {
            tr.mode |= uint8_t(1 << sp);
            tr.coefs[sp].assign(mean, mean + w);
            continue;
          }
          // Least squares on the samples of the life, with a ridge towards the life's mean.
          // A basis the samples barely touch (a value of 5e-4 at the edge of a degree-2 life)
          // is otherwise free to take thousands of radians, out of its 21-bit field; this
          // keeps it near the mean and is negligible beside a basis the samples cover.
          const int j0 = int(b) / knot[sp] - deg[sp];
          const size_t M = size_t(detail::splineCount(deg[sp], knot[sp], b, e));
          B.assign(size_t(L) * M, 0.0);
          for (uint64_t s = b; s <= e; ++s)
            for (size_t c = 0; c < M; ++c)
              B[(s - b) * M + c] = detail::splineBasis(deg[sp], float(double(s) / knot[sp] - double(j0) - double(c)));
          A.assign(M * M, 0.0);
          rhs.assign(M * size_t(w), 0.0);
          for (uint64_t s = 0; s < L; ++s)
            for (size_t c = 0; c < M; ++c) {
              for (size_t d = 0; d < M; ++d)
                A[c * M + d] += B[s * M + c] * B[s * M + d];
              for (int i = 0; i < w; ++i)
                rhs[c * size_t(w) + size_t(i)] += B[s * M + c] * values[s * 7 + size_t(offset[sp] + i)];
            }
          constexpr double ridge = 1e-3;
          for (size_t c = 0; c < M; ++c) {
            A[c * M + c] += ridge;
            for (int i = 0; i < w; ++i)
              rhs[c * size_t(w) + size_t(i)] += ridge * mean[i];
          }
          // Cholesky, small and positive definite.
          for (size_t c = 0; c < M; ++c) {
            for (size_t d = 0; d < c; ++d)
              A[c * M + c] -= A[c * M + d] * A[c * M + d];
            A[c * M + c] = std::sqrt(std::max(A[c * M + c], 1e-30));
            for (size_t r = c + 1; r < M; ++r) {
              for (size_t d = 0; d < c; ++d)
                A[r * M + c] -= A[r * M + d] * A[c * M + d];
              A[r * M + c] /= A[c * M + c];
            }
          }
          tr.coefs[sp].assign(M * size_t(w), 0.0);
          for (int i = 0; i < w; ++i) {
            std::vector<double> y(M);
            for (size_t c = 0; c < M; ++c) {
              double v = rhs[c * size_t(w) + size_t(i)];
              for (size_t d = 0; d < c; ++d)
                v -= A[c * M + d] * y[d];
              y[c] = v / A[c * M + c];
            }
            for (size_t c = M; c-- > 0;) {
              double v = y[c];
              for (size_t d = c + 1; d < M; ++d)
                v -= A[d * M + c] * tr.coefs[sp][d * size_t(w) + size_t(i)];
              tr.coefs[sp][c * size_t(w) + size_t(i)] = v / A[c * M + c];
            }
          }
        }
        // Scale: the life's mean log scale.
        for (int i = 0; i < 3; ++i) {
          double sum = 0;
          for (uint64_t s = b; s <= e; ++s)
            sum += std::log(std::max(1e-30f, frames[size_t(s)].scale[size_t(index[t]) * 3 + size_t(i)]));
          tr.logScale[i] = float(sum / double(L));
        }
        // What the reader will make of it at each sample: the centre's distance from the
        // source plus the farthest of its axis tips (three standard deviations), the worst
        // over the life, times the track's highest opacity: what shows.
        double worst = 0, opacity = 0;
        for (uint64_t s = b; s <= e; ++s) {
          double v[3] = {0, 0, 0};
          if (tr.mode & 1) {
            for (int i = 0; i < 3; ++i)
              v[i] = std::round(tr.coefs[0][size_t(i)] / o.qRotation) * o.qRotation;
          } else {
            const int j0 = int(b) / knot[0] - deg[0];
            for (size_t c = 0; c < tr.coefs[0].size() / 3; ++c) {
              const double w = detail::splineBasis(deg[0], float(double(s) / knot[0] - double(j0) - double(c)));
              for (int i = 0; i < 3; ++i)
                v[i] += w * std::round(tr.coefs[0][c * 3 + size_t(i)] / o.qRotation) * o.qRotation;
            }
          }
          const Quat res = normalized({v[0] / 2, v[1] / 2, v[2] / 2, 1});
          const Quat &bq = poseQ[s * K + k];
          const Quat got = normalized(mul(mul(bq, base), res)), want = normalized(R(t, s));
          const double lq[3] = {double(tr.local[0]) * o.qLocal, double(tr.local[1]) * o.qLocal,
                                double(tr.local[2]) * o.qLocal};
          double at[3], d = 0;
          rotate(bq, lq, at);
          for (int i = 0; i < 3; ++i) {
            const double x = poseO[(s * K + k) * 3 + size_t(i)] + at[i] - P(t, s, i);
            d += x * x;
          }
          const float *sc = &frames[size_t(s)].scale[size_t(index[t]) * 3];
          double tip = 0;
          for (int ax = 0; ax < 3; ++ax) {
            double axis[3] = {0, 0, 0}, ua[3], ub[3];
            axis[ax] = 3.0 * sc[ax];
            rotate(got, axis, ua);
            rotate(want, axis, ub);
            tip = std::max(tip, std::sqrt((ua[0] - ub[0]) * (ua[0] - ub[0]) + (ua[1] - ub[1]) * (ua[1] - ub[1]) +
                                          (ua[2] - ub[2]) * (ua[2] - ub[2])));
          }
          worst = std::max(worst, std::sqrt(d) + tip);
          opacity = std::max(opacity, double(frames[size_t(s)].opacity[index[t]]));
        }
        miss[t] = worst * std::min(1.0, opacity);
      }
    });

    // ---- tracks the bones cannot carry get a bone of their own, posed as the track is at
    // every sample: exact up to the bone quantisation, at 16 bytes a sample before coding.
    if (pass == 1 || !n)
      break;
    std::vector<uint32_t> own;
    for (size_t t = 0; t < n; ++t)
      if (miss[t] > o.ownBoneTolerance)
        own.push_back(uint32_t(t));
    if (own.empty())
      break;
    std::stable_sort(own.begin(), own.end(), [&](uint32_t a, uint32_t b) { return miss[a] > miss[b]; });
    own.resize(std::min(own.size(), size_t(65536) - K));
    if (own.empty())
      break;
    {
      const size_t K2 = K + own.size();
      std::vector<Quat> q2(size_t(S) * K2);
      std::vector<double> t2(size_t(S) * K2 * 3, 0.0);
      for (uint64_t s = 0; s < S; ++s)
        for (size_t k = 0; k < K; ++k) {
          q2[s * K2 + k] = boneQ[s * K + k];
          for (int i = 0; i < 3; ++i)
            t2[(s * K2 + k) * 3 + size_t(i)] = boneT[(s * K + k) * 3 + size_t(i)];
        }
      for (size_t j = 0; j < own.size(); ++j) {
        const size_t t = own[j], k = K + j;
        Quat prev{};
        for (uint64_t s = 0; s < S; ++s) {
          const uint64_t at = std::min<uint64_t>(std::max<uint64_t>(s, first[t]), end[t]);
          Quat q = normalized(R(t, at));
          if (s && dot(q, prev) < 0)
            q = {-q.x, -q.y, -q.z, -q.w};
          q2[s * K2 + k] = prev = q;
          for (int i = 0; i < 3; ++i)
            t2[(s * K2 + k) * 3 + size_t(i)] = P(t, at, i);
        }
        bone[t] = uint32_t(k);
        for (int i = 0; i < 3; ++i)
          local[t * 3 + size_t(i)] = 0;
      }
      boneQ = std::move(q2);
      boneT = std::move(t2);
      K = K2;
    }
  }

  // ---- codebooks
  std::vector<float> scaleValues, colorValues;
  for (const auto &tr : tracks) {
    scaleValues.insert(scaleValues.end(), tr.logScale, tr.logScale + 3);
    for (double v : tr.coefs[2])
      colorValues.push_back(float(v));
  }
  const auto scaleBook = codebook1d(scaleValues), colorBook = codebook1d(colorValues);
  std::vector<uint32_t> shLabel;
  std::vector<float> palette, shnBook;
  std::vector<uint8_t> paletteCodes;
  size_t paletteSize = 0;
  if (coeffs && n) {
    std::vector<float> mean(n * size_t(coeffs) * 3, 0.0f);
    parallelFor(n, threads, [&](size_t begin, size_t stop, size_t) {
      for (size_t t = begin; t < stop; ++t) {
        const uint64_t L = uint64_t(end[t]) - first[t] + 1;
        for (uint64_t s = first[t]; s <= end[t]; ++s) {
          const float *src = &frames[size_t(s)].shRest[size_t(index[t]) * size_t(coeffs) * 3];
          for (size_t j = 0; j < size_t(coeffs) * 3; ++j)
            mean[t * size_t(coeffs) * 3 + j] += src[j] / float(L);
        }
      }
    });
    shLabel = kmeans(mean, size_t(coeffs) * 3, o.shPalette, threads, &palette);
    paletteSize = palette.size() / (size_t(coeffs) * 3);
    shnBook = codebook1d(palette);
    for (float v : palette)
      paletteCodes.push_back(nearest(shnBook, v));
  }

  // ---- normals, into each track's own frame at mid-life
  std::vector<uint8_t> normalCodes;
  std::vector<uint8_t> scaleCodes(n * 3);
  for (size_t t = 0; t < n; ++t)
    for (int i = 0; i < 3; ++i)
      scaleCodes[t * 3 + size_t(i)] = nearest(scaleBook, tracks[t].logScale[i]);
  if (withNormals) {
    normalCodes.resize(n * 2);
    for (size_t t = 0; t < n; ++t) {
      const uint64_t s = mid(t);
      const float *nw = &frames[size_t(s)].normal[size_t(index[t]) * 3];
      const double world[3] = {nw[0], nw[1], nw[2]};
      double v[3];
      rotate(conj(normalized(R(t, s))), world, v);
      const float lv[3] = {float(v[0]), float(v[1]), float(v[2])};
      encodeNormal(lv, &scaleCodes[t * 3], &normalCodes[t * 2]);
    }
  }

  // ---- order: clusters of neighbours where each track first shows (detail::clusterOrder,
  // as encoding 0 orders its runs), and inside a cluster by bone, then along a Morton
  // curve through the rest positions, so that rows of one bone stay together.
  std::vector<size_t> order(n);
  std::vector<uint32_t> clusterSizes;
  {
    double lo[3] = {1e300, 1e300, 1e300}, hi[3] = {-1e300, -1e300, -1e300};
    for (size_t t = 0; t < n; ++t)
      for (int i = 0; i < 3; ++i) {
        lo[i] = std::min(lo[i], P(t, first[t], i));
        hi[i] = std::max(hi[i], P(t, first[t], i));
      }
    std::vector<uint32_t> q(n * 3), items(n);
    for (size_t t = 0; t < n; ++t) {
      items[t] = uint32_t(t);
      for (int i = 0; i < 3; ++i) {
        const double span = std::max(hi[i] - lo[i], 1e-9);
        q[t * 3 + size_t(i)] = uint32_t(std::min(2097151.0, std::max(0.0, (P(t, first[t], i) - lo[i]) / span * 2097151.0)));
      }
    }
    detail::clusterOrder(q.data(), items.data(), n, std::min(1024u, std::max(16u, o.clusterRecords)), clusterSizes);
    int64_t localLo[3] = {INT64_MAX, INT64_MAX, INT64_MAX};
    for (const auto &tr : tracks)
      for (int i = 0; i < 3; ++i)
        localLo[i] = std::min(localLo[i], tr.local[i]);
    std::vector<uint64_t> key(n);
    for (size_t t = 0; t < n; ++t) {
      int64_t lq[3];
      for (int i = 0; i < 3; ++i)
        lq[i] = std::min<int64_t>(tracks[t].local[i] - localLo[i], 2097151);
      key[t] = morton(lq);
    }
    size_t at = 0;
    for (uint32_t size : clusterSizes) {
      std::stable_sort(items.begin() + ptrdiff_t(at), items.begin() + ptrdiff_t(at + size), [&](uint32_t a, uint32_t b) {
        return boneLabel[bone[a]] != boneLabel[bone[b]] ? boneLabel[bone[a]] < boneLabel[bone[b]] : key[a] < key[b];
      });
      at += size;
    }
    for (size_t t = 0; t < n; ++t)
      order[t] = items[t];
  }

  // ---- the chunk
  DecodedChunk out;
  Group g0, g1;
  g0.type = 0;
  g0.intervals = intervals;
  g0.counts = {uint64_t(paletteSize), 0, 0, 0, 0, uint64_t(K)};
  g1.type = 1;
  g1.splats = n;
  g1.intervals = intervals;
  out.groups = {g0, g1};
  {
    Bytes p;
    const double v[10] = {o.qLocal, o.qBoneRotation, o.qBonePosition, o.qRotation,
                          double(deg[0]), double(knot[0]), double(deg[1]), double(knot[1]),
                          double(deg[2]), double(knot[2])};
    for (double x : v)
      put(p, x);
    out.pages.push_back(page(TrackParameters, 0, packedSpec(10, 8, {16, 16, 16, 16}), std::move(p)));
  }
  {
    Bytes r, t;
    for (size_t kk = 0; kk < K; ++kk) {
      const size_t k = boneOrder[kk];
      int64_t pr[3] = {0, 0, 0}, pt[3] = {0, 0, 0};
      for (uint64_t s = 0; s < S; ++s) {
        const int64_t *a = &qRot[(s * K + k) * 3], *c = &qPos[(s * K + k) * 3];
        put(r, pack21(a[0] - pr[0], a[1] - pr[1], a[2] - pr[2]));
        put(t, pack21(c[0] - pt[0], c[1] - pt[1], c[2] - pt[2]));
        std::copy(a, a + 3, pr);
        std::copy(c, c + 3, pt);
      }
    }
    out.pages.push_back(page(BoneRotations, 0, packedSpec(K * S, 8, {21, 21, 21, 1}), std::move(r)));
    out.pages.push_back(page(BonePositions, 0, packedSpec(K * S, 8, {21, 21, 21, 1}), std::move(t)));
  }
  auto bookPage = [&](uint32_t id, const std::vector<float> &book) {
    Bytes b;
    for (float v : book)
      put(b, v);
    out.pages.push_back(page(id, 0, packedSpec(book.size(), 4, {16, 16}), std::move(b)));
  };
  bookPage(TrackScaleBook, scaleBook);
  bookPage(TrackColorBook, colorBook);
  if (paletteSize) {
    bookPage(TrackShnBook, shnBook);
    out.pages.push_back(page(TrackShPalette, 0, bytesSpec(paletteSize * size_t(coeffs), 3), paletteCodes));
  }
  if (motionPage) {
    DecodedPage m = *motionPage;
    m.descriptor.group = 0;
    out.pages.push_back(std::move(m));
  }
  if (n) {
    Bytes lives, bones, locals, rotations, scales, modes, labels, normals, rc, oc, cc;
    for (size_t t : order) {
      const Track &tr = tracks[t];
      lives.push_back(first[t]);
      lives.push_back(end[t]);
      put(bones, uint32_t(boneLabel[bone[t]]));
      put(locals, pack21(tr.local[0], tr.local[1], tr.local[2]));
      rotations.insert(rotations.end(), tr.rotation, tr.rotation + 4);
      scales.insert(scales.end(), &scaleCodes[t * 3], &scaleCodes[t * 3] + 3);
      modes.push_back(tr.mode);
      if (paletteSize)
        put(labels, uint32_t(shLabel[t]));
      if (withNormals)
        normals.insert(normals.end(), &normalCodes[t * 2], &normalCodes[t * 2] + 2);
      for (size_t c = 0; c < tr.coefs[0].size(); c += 3)
        put(rc, pack21(field(tr.coefs[0][c], o.qRotation, "rotation coefficient"), field(tr.coefs[0][c + 1], o.qRotation, "rotation coefficient"),
                       field(tr.coefs[0][c + 2], o.qRotation, "rotation coefficient")));
      for (double v : tr.coefs[1])
        oc.push_back(uint8_t(std::min(255.0, std::max(0.0, std::round(v * 255)))));
      for (double v : tr.coefs[2])
        cc.push_back(nearest(colorBook, float(v)));
    }
    out.pages.push_back(page(TrackLives, 1, bytesSpec(n, 2), std::move(lives)));
    out.pages.push_back(page(TrackBones, 1, packedSpec(n, 4, {16, 16}), std::move(bones)));
    out.pages.push_back(page(TrackLocals, 1, packedSpec(n, 8, {21, 21, 21, 1}), std::move(locals)));
    out.pages.push_back(page(TrackRotations, 1, bytesSpec(n, 4), std::move(rotations)));
    out.pages.push_back(page(TrackScales, 1, bytesSpec(n, 3), std::move(scales)));
    out.pages.push_back(page(TrackModes, 1, bytesSpec(n, 1), std::move(modes)));
    // Sized before the bytes are handed over: argument order is the compiler's.
    const uint64_t rotationRows = rc.size() / 8, opacityRows = oc.size(), colorRows = cc.size() / 3;
    out.pages.push_back(page(TrackRotationCoefs, 1, packedSpec(rotationRows, 8, {21, 21, 21, 1}), std::move(rc)));
    out.pages.push_back(page(TrackOpacityCoefs, 1, bytesSpec(opacityRows, 1), std::move(oc)));
    out.pages.push_back(page(TrackColorCoefs, 1, bytesSpec(colorRows, 3), std::move(cc)));
    if (paletteSize)
      out.pages.push_back(page(TrackShLabels, 1, packedSpec(n, 4, {16, 16}), std::move(labels)));
    if (withNormals)
      out.pages.push_back(page(Normals, 1, bytesSpec(n, 2), std::move(normals)));
    // Tracks are stored cluster by cluster; the boxes are measured by the encoder once the
    // chunk is written.
    if (clusterSizes.size() <= 65536) {
      Bytes ids, table(clusterSizes.size() * ClusterWords * 4, 0);
      for (size_t k = 0; k < clusterSizes.size(); ++k) {
        std::memcpy(table.data() + k * ClusterWords * 4, &clusterSizes[k], 4);
        for (uint32_t i = 0; i < clusterSizes[k]; ++i) {
          ids.push_back(uint8_t(k));
          ids.push_back(uint8_t(k >> 8));
        }
      }
      out.pages.push_back(page(ClusterIds, 1, bytesSpec(n, 2), std::move(ids)));
      out.pages.push_back(page(ClusterBoxes, 0, packedSpec(clusterSizes.size() * ClusterWords, 4, {16, 16}), std::move(table)));
    }
  }
  return out;
}

} // namespace vgs
