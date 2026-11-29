#include "SplatRenderItem.h"
#include "SplatShader.h"

#include <Graphics/DrawContext.h>
#include <Graphics/IDisplayManager.h>
#include <Graphics/IVirtualDevice.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

using namespace MaxSDK::Graphics;

namespace vgs {

namespace {

/** Floats per instance record: colour rgba, centre xyz, covariance xx xy xz, yy yz zz. */
constexpr size_t RecordFloats = 13;

constexpr float C0 = 0.28209479177387814f;
constexpr float C1 = 0.4886025119029199f;
constexpr float C2[5] = {1.0925484305920792f, -1.0925484305920792f, 0.31539156525252005f,
                         -1.0925484305920792f, 0.5462742152960396f};
constexpr float C3[7] = {-0.5900435899266435f, 2.890611442640554f, -0.4570457994644658f,
                         0.3731763325901154f,  -0.4570457994644658f, 1.445305721320277f,
                         -0.5900435899266435f};

void toFloats(const Matrix44 &m, float out[16]) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      out[r * 4 + c] = m.m[r][c];
}

/** a * b for row-vector matrices (apply a, then b). */
void multiply(const float a[16], const float b[16], float out[16]) {
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      float sum = 0;
      for (int k = 0; k < 4; ++k)
        sum += a[r * 4 + k] * b[k * 4 + c];
      out[r * 4 + c] = sum;
    }
}

Matrix44 fromFloats(const float in[16]) {
  Matrix44 m;
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c)
      m.m[r][c] = in[r * 4 + c];
  return m;
}

/** Splits [0, count) over the cores when there is enough work for it. */
template <class F> void parallelFor(size_t count, F &&body) {
  const unsigned cores = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
  if (count < 32768 || cores == 1) {
    body(size_t(0), count);
    return;
  }
  std::vector<std::thread> workers;
  const size_t step = (count + cores - 1) / cores;
  for (unsigned t = 1; t < cores; ++t) {
    const size_t begin = t * step, end = std::min(count, begin + step);
    if (begin < end)
      workers.emplace_back([&body, begin, end] { body(begin, end); });
  }
  body(size_t(0), std::min(count, step));
  for (std::thread &worker : workers)
    worker.join();
}

/** A float as an unsigned key that sorts in the same order. */
inline uint32_t sortableKey(float value) {
  uint32_t bits;
  std::memcpy(&bits, &value, 4);
  return bits ^ ((bits & 0x80000000u) ? 0xFFFFFFFFu : 0x80000000u);
}

/** Least significant digit radix sort of `order` by `keys`, ascending. */
void radixSort(std::vector<uint32_t> &keys, std::vector<uint32_t> &order,
               std::vector<uint32_t> &keyScratch, std::vector<uint32_t> &orderScratch) {
  const size_t n = keys.size();
  keyScratch.resize(n);
  orderScratch.resize(n);
  for (int shift = 0; shift < 32; shift += 8) {
    size_t counts[257] = {};
    for (size_t i = 0; i < n; ++i)
      ++counts[((keys[i] >> shift) & 0xFF) + 1];
    for (int b = 0; b < 256; ++b)
      counts[b + 1] += counts[b];
    for (size_t i = 0; i < n; ++i) {
      const size_t at = counts[(keys[i] >> shift) & 0xFF]++;
      keyScratch[at] = keys[i];
      orderScratch[at] = order[i];
    }
    keys.swap(keyScratch);
    order.swap(orderScratch);
  }
}

/** The colour of splat `i` seen along `d` (unit, capture frame), spherical harmonics included. */
void evaluateSh(const SplatFrame &f, size_t i, const float d[3], float rgb[3]) {
  const size_t n = f.count;
  const int k = f.shCoefficients;
  const float x = d[0], y = d[1], z = d[2];
  float basis[15];
  int terms = 0;
  if (k >= 3) {
    basis[0] = -C1 * y, basis[1] = C1 * z, basis[2] = -C1 * x;
    terms = 3;
  }
  if (k >= 8) {
    const float xx = x * x, yy = y * y, zz = z * z;
    basis[3] = C2[0] * x * y;
    basis[4] = C2[1] * y * z;
    basis[5] = C2[2] * (2 * zz - xx - yy);
    basis[6] = C2[3] * x * z;
    basis[7] = C2[4] * (xx - yy);
    terms = 8;
    if (k >= 15) {
      basis[8] = C3[0] * y * (3 * xx - yy);
      basis[9] = C3[1] * x * y * z;
      basis[10] = C3[2] * y * (4 * zz - xx - yy);
      basis[11] = C3[3] * z * (2 * zz - 3 * xx - 3 * yy);
      basis[12] = C3[4] * x * (4 * zz - xx - yy);
      basis[13] = C3[5] * z * (xx - yy);
      basis[14] = C3[6] * x * (xx - 3 * yy);
      terms = 15;
    }
  }
  for (int c = 0; c < 3; ++c) {
    float value = C0 * f.radiance[i * 4 + c] + 0.5f;
    for (int t = 0; t < terms; ++t)
      value += basis[t] * f.sh[(size_t(t) * n + i) * 3 + size_t(c)];
    rgb[c] = value;
  }
}

} // namespace

SplatRenderItem::SplatRenderItem() {
  // Stream 0: the corners of a quad. Stream 1, per instance: the splat record.
  MaterialRequiredStreamElement corner;
  corner.SetType(VertexFieldFloat2);
  corner.SetChannelCategory(MeshChannelPosition);
  corner.SetUsageIndex(0);
  corner.SetStreamIndex(0);
  format_.AddStream(corner);

  auto instanceField = [&](VertexFieldType type, MeshChannelCategory category, int usage,
                           size_t offset) {
    MaterialRequiredStreamElement field;
    field.SetType(type);
    field.SetChannelCategory(category);
    field.SetUsageIndex(usage);
    field.SetStreamIndex(1);
    field.SetOffset(int(offset));
    field.SetIsInstanceStream(true);
    format_.AddStream(field);
  };
  instanceField(VertexFieldFloat4, MeshChannelVertexColor, 0, 0);
  instanceField(VertexFieldFloat3, MeshChannelTexcoord, 0, 4 * sizeof(float));
  instanceField(VertexFieldFloat3, MeshChannelTexcoord, 1, 7 * sizeof(float));
  instanceField(VertexFieldFloat3, MeshChannelTexcoord, 2, 10 * sizeof(float));

  // Back to front, non-premultiplied: over.
  TargetBlendState &target = blend_.GetTargetBlendState(0);
  target.SetBlendEnabled(true);
  target.SetSourceBlend(BlendSelectorSourceAlpha);
  target.SetDestinationBlend(BlendSelectorInvSourceAlpha);
  target.SetAlphaSourceBlend(BlendSelectorOne);
  target.SetAlphaDestinationBlend(BlendSelectorInvSourceAlpha);
  // Tested against the scene's depth, never written: splats are translucent.
  depth_.SetDepthEnabled(true);
  depth_.SetDepthWriteEnabled(false);
  raster_.SetCullMode(CullModeNone);
  noColour_.GetTargetBlendState(0).SetBlendEnabled(false);
  noColour_.GetTargetBlendState(0).SetRenderTargetWriteMask(ColorWriteEnableNone);
  depthWrite_.SetDepthEnabled(true);
  depthWrite_.SetDepthWriteEnabled(true);
}

SplatRenderItem::~SplatRenderItem() = default;

void SplatRenderItem::setFrame(FramePtr frame, const DisplaySettings &settings) {
  std::lock_guard<std::mutex> lock(mutex_);
  frame_ = std::move(frame);
  settings_ = settings;
}

size_t SplatRenderItem::GetPrimitiveCount() const { return builtCount_ * 2; }

bool SplatRenderItem::ensureEffect() {
  if (effectTried_)
    return effectOk_;
  effectTried_ = true;
  DeviceCaps caps;
  GetIDisplayManager()->GetDeviceCaps(caps);
  if (caps.FeatureLevel < Level5_0)
    return false;
  effectOk_ = effect_.InitializeWithString(CStr(SplatEffectSource));
  if (!effectOk_)
    return false;

  quad_.Initialize(sizeof(float) * 2, 4);
  if (float *corners = reinterpret_cast<float *>(quad_.Lock(0, 0))) {
    const float values[8] = {-1, 1, 1, 1, -1, -1, 1, -1};
    std::memcpy(corners, values, sizeof(values));
    quad_.Unlock();
  }
  quadIndices_.Initialize(IndexTypeShort, 6);
  if (auto *indices = reinterpret_cast<unsigned short *>(quadIndices_.Lock(0, 0, WriteAcess))) {
    const unsigned short values[6] = {0, 1, 2, 1, 3, 2};
    std::memcpy(indices, values, sizeof(values));
    quadIndices_.Unlock();
  }
  return true;
}

void SplatRenderItem::Realize(DrawContext &) {}

void SplatRenderItem::rebuild(const SplatFrame &f, const float wv[16], const float proj[16]) {
  const size_t n = f.count;
  // Which way the camera looks along view z: the sign w grows with in a perspective
  // projection, or the depth's in an orthographic one.
  const float forward = proj[2 * 4 + 3] != 0 ? (proj[2 * 4 + 3] > 0 ? 1.0f : -1.0f)
                                             : (proj[2 * 4 + 2] >= 0 ? 1.0f : -1.0f);
  keys_.resize(n);
  order_.resize(n);
  parallelFor(n, [&](size_t begin, size_t end) {
    for (size_t i = begin; i < end; ++i) {
      const float *p = &f.positions[i * 3];
      const float z = p[0] * wv[2] + p[1] * wv[6] + p[2] * wv[10] + wv[14];
      // Far first: ascending keys of the negated distance.
      keys_[i] = sortableKey(-forward * z);
      order_[i] = uint32_t(i);
    }
  });
  radixSort(keys_, order_, keyScratch_, scratch_);

  // The eye in object space, to evaluate harmonics along each splat's view direction.
  float eye[3] = {0, 0, 0};
  const bool harmonics = builtSettings_.harmonics && f.shCoefficients > 0 && !f.sh.empty();
  if (harmonics) {
    Matrix3 m(Point3(wv[0], wv[1], wv[2]), Point3(wv[4], wv[5], wv[6]),
              Point3(wv[8], wv[9], wv[10]), Point3(wv[12], wv[13], wv[14]));
    const Point3 at = Inverse(m).GetTrans();
    eye[0] = at.x, eye[1] = at.y, eye[2] = at.z;
  }

  staging_.resize(n * RecordFloats);
  parallelFor(n, [&](size_t begin, size_t end) {
    for (size_t s = begin; s < end; ++s) {
      const size_t i = order_[s];
      float *r = &staging_[s * RecordFloats];
      const float *p = &f.positions[i * 3];
      if (harmonics) {
        // The harmonics are in capture axes: evaluate them along the view direction there.
        const Point3 direction =
            objectToCapture(Normalize(Point3(p[0] - eye[0], p[1] - eye[1], p[2] - eye[2])));
        const float d[3] = {direction.x, direction.y, direction.z};
        evaluateSh(f, i, d, r);
      } else {
        for (int c = 0; c < 3; ++c)
          r[c] = C0 * f.radiance[i * 4 + c] + 0.5f;
      }
      r[3] = f.radiance[i * 4 + 3];
      r[4] = p[0], r[5] = p[1], r[6] = p[2];
      std::memcpy(r + 7, &f.covariance[i * 6], 6 * sizeof(float));
    }
  });

  if (instanceCapacity_ < n) {
    instances_.Release();
    instanceCapacity_ = std::max<size_t>(n + n / 4, 1024);
    instances_.Initialize(RecordFloats * sizeof(float), instanceCapacity_, nullptr,
                          BufferUsageDynamic);
  }
  if (n > 0) {
    if (void *target = instances_.Lock(0, n, WriteAcess)) {
      std::memcpy(target, staging_.data(), n * RecordFloats * sizeof(float));
      instances_.Unlock();
    }
  }
  builtCount_ = n;
}

void SplatRenderItem::Display(DrawContext &drawContext) {
  FramePtr frame;
  DisplaySettings settings;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    frame = frame_;
    settings = settings_;
  }
  if (!frame || frame->count == 0 || !ensureEffect())
    return;

  float world[16], view[16], proj[16], wv[16];
  toFloats(drawContext.GetWorldMatrix(), world);
  toFloats(drawContext.GetViewMatrix(), view);
  toFloats(drawContext.GetProjectionMatrix(), proj);
  multiply(world, view, wv);

  IVirtualDevice &device = drawContext.GetVirtualDevice();
  const Box2 viewport = device.Viewport();
  if (builtSerial_ != frame->serial || !(builtSettings_ == settings) ||
      std::memcmp(builtView_, wv, sizeof(wv)) != 0) {
    builtSettings_ = settings;
    rebuild(*frame, wv, proj);
    builtSerial_ = frame->serial;
    std::memcpy(builtView_, wv, sizeof(wv));
  }
  if (builtCount_ == 0)
    return;

  const float width = float(std::max(1, viewport.w()));
  const float height = float(std::max(1, viewport.h()));

  effect_.SetMatrixParameter(_M("gWorldView"), fromFloats(wv));
  effect_.SetMatrixParameter(_M("gProjection"), fromFloats(proj));
  effect_.SetFloat4Parameter(_M("gViewport"), Point4(width, height, 1.0f / width, 1.0f / height));
  effect_.SetFloat4Parameter(_M("gOptions"), Point4(frame->antialiased ? 1.0f : 0.0f,
                                                    std::max(settings.splatScale, 0.0f), 0.0f,
                                                    0.0f));
  const BlendState blendBefore = device.GetBlendState();
  const DepthStencilState depthBefore = device.GetDepthStencilState();
  const RasterizerState rasterBefore = device.GetRasterizerState();
  device.SetBlendState(blend_);
  device.SetDepthStencilState(depth_);
  device.SetRasterizerState(raster_);

  VertexBufferHandleArray streams;
  streams.append(quad_);
  streams.append(instances_);
  device.SetStreamFormat(format_);
  device.SetVertexStreams(streams);
  device.SetIndexBuffer(quadIndices_);
  effect_.Activate(drawContext);
  effect_.ActivatePass(drawContext, 0);
  device.DrawInstanced(PrimitiveTriangleList, int(builtCount_), 0, 2);

  device.SetBlendState(noColour_);
  device.SetDepthStencilState(depthWrite_);
  effect_.ActivatePass(drawContext, 1);
  device.DrawInstanced(PrimitiveTriangleList, int(builtCount_), 0, 2);
  effect_.PassesFinished(drawContext);
  effect_.Terminate();

  device.SetBlendState(blendBefore);
  device.SetDepthStencilState(depthBefore);
  device.SetRasterizerState(rasterBefore);
}

} // namespace vgs
