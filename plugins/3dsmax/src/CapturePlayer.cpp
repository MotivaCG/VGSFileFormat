#include "CapturePlayer.h"

#include <units.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>

namespace vgs {

namespace {

/** Wait for an exact frame (scrubbing, rendering). Bounded so a decoder fault cannot hang Max. */
constexpr double ExactWaitMs = 60000.0;

/** The rotation from capture axes to object axes as a wxyz quaternion. */
constexpr float CaptureToObjectTurn[4] = {0.70710678f, 0.70710678f, 0.0f, 0.0f};

double envDouble(const char *name, double fallback) {
  const char *value = std::getenv(name);
  if (value && *value) {
    char *end = nullptr;
    const double parsed = std::strtod(value, &end);
    if (end != value)
      return parsed;
  }
  return fallback;
}

int envInt(const char *name, int fallback) {
  const char *value = std::getenv(name);
  if (value && *value) {
    char *end = nullptr;
    const long parsed = std::strtol(value, &end, 10);
    if (end != value)
      return int(parsed);
  }
  return fallback;
}

/** How long playback waits for a frame before showing the nearest decoded one. */
double playbackWaitMs() { return std::max(0.0, envDouble("VGS_PLAYBACK_WAIT_MS", 250.0)); }

std::string toUtf8(const MSTR &text) { return std::string(text.ToUTF8().data()); }

/** Hamilton product of wxyz quaternions. */
void quatMultiply(const float a[4], const float b[4], float out[4]) {
  out[0] = a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3];
  out[1] = a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2];
  out[2] = a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1];
  out[3] = a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0];
}

/** Rotation matrix of a unit wxyz quaternion, row major. */
void quatMatrix(const float q[4], float m[9]) {
  const float w = q[0], x = q[1], y = q[2], z = q[3];
  m[0] = 1 - 2 * (y * y + z * z);
  m[1] = 2 * (x * y - w * z);
  m[2] = 2 * (x * z + w * y);
  m[3] = 2 * (x * y + w * z);
  m[4] = 1 - 2 * (x * x + z * z);
  m[5] = 2 * (y * z - w * x);
  m[6] = 2 * (x * z - w * y);
  m[7] = 2 * (y * z + w * x);
  m[8] = 1 - 2 * (x * x + y * y);
}

std::atomic<uint64_t> nextSerial{1};

} // namespace

float unitsPerMetre() {
  const double metresPerUnit = GetSystemUnitScale(UNITS_METERS);
  return metresPerUnit > 0 ? float(1.0 / metresPerUnit) : 1.0f;
}

Box3 SplatFrame::bounds() const {
  Box3 box;
  box.Init();
  for (size_t i = 0; i < count; ++i)
    box += Point3(positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]);
  return box;
}

CapturePlayer::~CapturePlayer() { close(); }

bool CapturePlayer::open(const MSTR &path) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (player_ && path == path_)
    return true;
  if (player_) {
    vgsb_close(player_);
    player_ = nullptr;
  }
  path_ = path;
  info_ = {};
  current_.reset();
  error_.clear();
  if (path.isNull())
    return false;

  const int slots = std::clamp(envInt("VGS_SLOTS", 4), 2, 64);
  const int threads = std::max(0, envInt("VGS_THREADS", 0));
  player_ = vgsb_open(toUtf8(path).c_str(), harmonics_ ? 1 : 0, slots, threads);
  if (!player_) {
    const char *why = vgsb_last_error();
    error_ = why ? why : "could not open the capture";
    return false;
  }
  vgsb_get_info(player_, &info_);
  density_ = 1;
  return true;
}

void CapturePlayer::close() {
  std::lock_guard<std::mutex> lock(mutex_);
  if (player_)
    vgsb_close(player_);
  player_ = nullptr;
  path_ = MSTR(); // the next open() reads the file again
  info_ = {};
  current_.reset();
}

bool CapturePlayer::isOpen() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return player_ != nullptr;
}

vgsb_info CapturePlayer::info() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return info_;
}

double CapturePlayer::captureSeconds(const Timeline &line, TimeValue t) const {
  const vgsb_info info = this->info();
  const double duration = info.duration;
  const double elapsed = (TicksToSec(t) - TicksToSec(line.start)) * line.speed;
  double seconds = line.phase * duration + elapsed;

  LoopMode loop = line.loop;
  if (loop == LoopMode::FromCapture)
    loop = info.playback_mode == 1   ? LoopMode::Loop
           : info.playback_mode == 2 ? LoopMode::PingPong
                                     : LoopMode::None;
  if (duration > 0) {
    if (loop == LoopMode::Loop) {
      // The period includes one frame interval, so the last and first frames are not shown
      // back to back.
      const double period = duration + (info.frame_rate > 0 ? 1.0 / info.frame_rate : 0.0);
      seconds = std::fmod(seconds, period);
      if (seconds < 0)
        seconds += period;
    } else if (loop == LoopMode::PingPong) {
      const double period = 2.0 * duration;
      seconds = std::fmod(seconds, period);
      if (seconds < 0)
        seconds += period;
      if (seconds > duration)
        seconds = period - seconds;
    }
  }
  return std::clamp(seconds, 0.0, std::max(duration, 0.0));
}

FramePtr CapturePlayer::fetch(const Request &request) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (!player_)
    return nullptr;

  const float density = std::clamp(request.density, 0.01f, 1.0f);
  if (density != density_) {
    vgsb_set_density(player_, density);
    density_ = density;
    current_.reset();
  }
  if (request.harmonics != harmonics_) {
    vgsb_set_include_sh(player_, request.harmonics ? 1 : 0);
    harmonics_ = request.harmonics;
    current_.reset();
  }
  if (current_ && current_->unitsPerMetre != request.unitsPerMetre)
    current_.reset();
  if (current_ && current_->seconds == request.seconds)
    return current_;

  std::vector<double> schedule;
  schedule.reserve(request.upcoming.size() + 1);
  schedule.push_back(request.seconds);
  schedule.insert(schedule.end(), request.upcoming.begin(), request.upcoming.end());
  vgsb_schedule(player_, schedule.data(), int(schedule.size()));

  vgsb_frame frame{};
  const int status =
      request.playing && current_
          ? vgsb_acquire_between(player_, request.seconds, current_->seconds, playbackWaitMs(), &frame)
          : vgsb_acquire(player_, request.seconds, ExactWaitMs, &frame);
  if (status == VGSB_TIMEOUT)
    return current_;
  if (status != VGSB_OK) {
    const char *why = vgsb_last_error();
    error_ = why ? why : "could not decode the capture";
    return current_;
  }
  if (!(current_ && current_->seconds == frame.seconds))
    current_ = build(frame, request);
  vgsb_release(player_);
  error_.clear();
  return current_;
}

FramePtr CapturePlayer::build(const vgsb_frame &in, const Request &request) {
  auto out = std::make_shared<SplatFrame>();
  const size_t n = size_t(in.count);
  out->serial = nextSerial++;
  out->seconds = in.seconds;
  out->count = n;
  out->unitsPerMetre = request.unitsPerMetre;
  out->antialiased = (vgsb_render_hints(player_) & VGSB_HINT_ANTIALIASED) != 0;
  out->shCoefficients = (in.sh && request.harmonics) ? in.sh_coefficients : 0;

  const float s = request.unitsPerMetre;
  out->positions.resize(n * 3);
  out->rotations.resize(n * 4);
  out->scales.resize(n * 3);
  out->covariance.resize(n * 6);
  out->radiance.assign(in.radiance, in.radiance + n * 4);
  if (out->shCoefficients > 0)
    out->sh.assign(in.sh, in.sh + size_t(out->shCoefficients) * n * 3);
  if (in.normals)
    out->normals.resize(n * 3);

  for (size_t i = 0; i < n; ++i) {
    const float *p = in.positions + i * 3;
    const Point3 position = captureToObject(p[0], p[1], p[2]) * s;
    std::copy_n(&position.x, 3, &out->positions[i * 3]);

    if (in.normals) {
      const float *v = in.normals + i * 3;
      const Point3 normal = captureToObject(v[0], v[1], v[2]);
      std::copy_n(&normal.x, 3, &out->normals[i * 3]);
    }

    float *q = &out->rotations[i * 4];
    quatMultiply(CaptureToObjectTurn, in.rotations + i * 4, q);

    float *scale = &out->scales[i * 3];
    for (int a = 0; a < 3; ++a)
      scale[a] = in.scales[i * 3 + a] * s;

    // Covariance = M M^T with M = R diag(scale): the splat's scaled axes in object space.
    float r[9], m[9];
    quatMatrix(q, r);
    for (int row = 0; row < 3; ++row)
      for (int col = 0; col < 3; ++col)
        m[row * 3 + col] = r[row * 3 + col] * scale[col];
    auto dot = [&m](int a, int b) {
      return m[a * 3] * m[b * 3] + m[a * 3 + 1] * m[b * 3 + 1] + m[a * 3 + 2] * m[b * 3 + 2];
    };
    float *c = &out->covariance[i * 6];
    c[0] = dot(0, 0), c[1] = dot(0, 1), c[2] = dot(0, 2);
    c[3] = dot(1, 1), c[4] = dot(1, 2), c[5] = dot(2, 2);
  }
  return out;
}

} // namespace vgs
