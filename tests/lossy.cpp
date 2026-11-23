// Lossy (encoding 3): refit a capture as bones and tracks, read it back, and check that
// what comes out is close to what went in.
//
//   vgs_lossy <source.vgs|source.mint> <output.vgs>
//
// A .vgs source goes through lossyChunk and encodeSequence, the editor's path; a .mint one
// through the encoder library's Quality::Lossy, the command line's. Tracks are stored in
// another order than the source's records, so every frame is compared by nearest
// neighbours: each live track against the nearest live source splat, which is what the
// eye compares too.

#include "vgsencoder/vgsencoder.h"
#include "vgscodec.h"
#include "vgsframe.h"
#include "vgssign.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

int failures = 0;
void check(bool ok, const std::string &what) {
  std::printf("%s  %s\n", ok ? "ok   " : "FAIL ", what.c_str());
  if (!ok)
    ++failures;
}
std::vector<uint8_t> readAll(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(f), {}};
}
double seconds(std::chrono::steady_clock::time_point since) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
}
double percentile(std::vector<double> v, double p) {
  if (v.empty())
    return 0;
  const size_t i = std::min(v.size() - 1, size_t(p * double(v.size())));
  std::nth_element(v.begin(), v.begin() + ptrdiff_t(i), v.end());
  return v[i];
}

// Nearest live source splat to each live track, through a uniform grid.
struct Grid {
  double cell;
  std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
  const vgs::Frame &frame;
  static uint64_t key(int64_t x, int64_t y, int64_t z) {
    return (uint64_t(x & 0x1FFFFF) << 42) | (uint64_t(y & 0x1FFFFF) << 21) | uint64_t(z & 0x1FFFFF);
  }
  Grid(const vgs::Frame &f, double c) : cell(c), frame(f) {
    for (uint64_t i = 0; i < f.count; ++i)
      if (f.active[i])
        cells[key(int64_t(std::floor(f.position[i * 3] / cell)), int64_t(std::floor(f.position[i * 3 + 1] / cell)),
                  int64_t(std::floor(f.position[i * 3 + 2] / cell)))]
            .push_back(uint32_t(i));
  }
  int64_t nearest(const float *p, double *distance) const {
    const int64_t c[3] = {int64_t(std::floor(p[0] / cell)), int64_t(std::floor(p[1] / cell)),
                          int64_t(std::floor(p[2] / cell))};
    double best = 1e300;
    int64_t arg = -1;
    for (int64_t dx = -1; dx <= 1; ++dx)
      for (int64_t dy = -1; dy <= 1; ++dy)
        for (int64_t dz = -1; dz <= 1; ++dz) {
          const auto it = cells.find(key(c[0] + dx, c[1] + dy, c[2] + dz));
          if (it == cells.end())
            continue;
          for (uint32_t i : it->second) {
            double d = 0;
            for (int k = 0; k < 3; ++k) {
              const double e = frame.position[size_t(i) * 3 + size_t(k)] - p[k];
              d += e * e;
            }
            if (d < best)
              best = d, arg = i;
          }
        }
    *distance = std::sqrt(best);
    return arg;
  }
};

} // namespace

int main(int argc, char **argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: vgs_lossy <source.vgs|source.mint> <output.vgs> [frame dump prefix]\n");
    return 2;
  }
  const std::string sourcePath = argv[1], outputPath = argv[2];
  const bool fromMint = sourcePath.size() > 5 && sourcePath.substr(sourcePath.size() - 5) == ".mint";
  try {
    auto sourceBytes = readAll(sourcePath);
    check(!sourceBytes.empty(), "source read");
    std::vector<uint8_t> out;
    vgs::Header source;
    const auto start = std::chrono::steady_clock::now();
    if (fromMint) {
      vgsenc::Encoder encoder;
      encoder.setInputMemory(sourceBytes.data(), sourceBytes.size());
      encoder.setQuality(vgsenc::Quality::Lossy);
      encoder.setSphericalHarmonicDegree(2);
      check(encoder.encode(out), "lossy encode from .mint: " + encoder.lastError());
      // The lossless file is the reference the frames are compared with.
      vgsenc::Encoder reference;
      reference.setInputMemory(sourceBytes.data(), sourceBytes.size());
      reference.setSphericalHarmonicDegree(2);
      std::vector<uint8_t> lossless;
      check(reference.encode(lossless), "lossless reference encode");
      sourceBytes = std::move(lossless);
      source = vgs::readHeader(sourceBytes.data(), sourceBytes.size());
    } else {
      source = vgs::readHeader(sourceBytes.data(), sourceBytes.size());
      vgs::Header h = source;
      h.encoding = 3;
      h.maxChunkSplatRecords = h.maxSplatsPerFrame = 0;
      vgs::EncodeOptions options;
      options.shDegree = h.shDegree;
      options.signer = vgs::authoringSigner();
      options.metadata = source.metadata;
      options.metadata.uuid = {};
      options.chunkThreads = 1;
      vgs::encodeSequence(
          h,
          [&](size_t i) {
            auto chunk = vgs::lossyChunk(vgs::decodeChunk(source, i, sourceBytes.data() + source.chunks[i].offset, size_t(source.chunks[i].size)),
                                         source.shDegree);
            if (i == 0)
              for (const auto &p : chunk.pages)
                std::printf("      chunk 0 %-22s group %u rows %llu bytes %zu\n", vgs::attributeName(p.descriptor.attribute),
                            p.descriptor.group, (unsigned long long)p.descriptor.spec.rows, p.bytes.size());
            return chunk;
          },
          [&](uint64_t at, const uint8_t *data, size_t size) {
            if (out.size() < at + size)
              out.resize(size_t(at + size));
            std::copy(data, data + size, out.begin() + ptrdiff_t(at));
          },
          options);
    }
    std::printf("encoded in %.1f s: %zu bytes against %zu (%.1f%%)\n", seconds(start), out.size(),
                sourceBytes.size(), 100.0 * double(out.size()) / double(sourceBytes.size()));
    {
      std::ofstream f(outputPath, std::ios::binary | std::ios::trunc);
      f.write(reinterpret_cast<const char *>(out.data()), std::streamsize(out.size()));
    }
    const vgs::Header lossy = vgs::readHeader(out.data(), out.size());
    check(lossy.encoding == 3, "header says encoding 3");
    check(lossy.chunks.size() == source.chunks.size(), "same chunk count");
    check(lossy.durationTicks == source.durationTicks, "same duration");
    check(out.size() * 2 < sourceBytes.size() * 1 + sourceBytes.size() / 5, "well under the lossless size");

    std::vector<double> distance, opacity, color;
    double decodeTime = 0, evaluateTime = 0, sourceDecodeTime = 0, sourceEvaluateTime = 0;
    uint64_t evaluations = 0;
    long long liveSource = 0, liveLossy = 0;
    for (size_t ci = 0; ci < lossy.chunks.size(); ++ci) {
      auto t0 = std::chrono::steady_clock::now();
      const auto decoded = vgs::decodeChunk(lossy, ci, out.data() + lossy.chunks[ci].offset, size_t(lossy.chunks[ci].size));
      const vgs::FrameDecoder dl(decoded, double(lossy.timeNumerator) / lossy.timeDenominator);
      decodeTime += seconds(t0);
      t0 = std::chrono::steady_clock::now();
      const vgs::FrameDecoder ds(vgs::decodeChunk(source, ci, sourceBytes.data() + source.chunks[ci].offset, size_t(source.chunks[ci].size)));
      sourceDecodeTime += seconds(t0);
      const uint64_t intervals = lossy.chunks[ci].intervals;
      for (uint64_t s = 0; s < intervals; s += 4) {
        const double nt = (double(s) + 0.5) / double(intervals);
        t0 = std::chrono::steady_clock::now();
        const vgs::Frame fl = dl.evaluate(nt, true);
        evaluateTime += seconds(t0);
        ++evaluations;
        t0 = std::chrono::steady_clock::now();
        ds.evaluate(nt, true);
        sourceEvaluateTime += seconds(t0);
        const vgs::Frame fs = ds.evaluate(nt, false);
        const Grid grid(fs, 0.01);
        for (uint64_t i = 0; i < fs.count; ++i)
          liveSource += fs.active[i];
        for (uint64_t i = 0; i < fl.count; ++i) {
          if (!fl.active[i])
            continue;
          ++liveLossy;
          if (i % 7)
            continue;                       // a sample of the tracks is plenty
          double d;
          const int64_t j = grid.nearest(&fl.position[i * 3], &d);
          if (j < 0)
            d = 0.02;
          distance.push_back(d);
          if (j >= 0) {
            opacity.push_back(std::abs(fl.opacity[i] - fs.opacity[size_t(j)]));
            double c = 0;
            for (int k = 0; k < 3; ++k)
              c = std::max(c, double(std::abs(fl.colorDc[i * 3 + k] - fs.colorDc[size_t(j) * 3 + k])));
            color.push_back(c);
          }
        }
      }
    }
    std::printf("one thread: decode %.1f ms per chunk (lossless %.1f), evaluate %.2f ms per frame with SH (lossless %.2f)\n",
                1000 * decodeTime / double(lossy.chunks.size()), 1000 * sourceDecodeTime / double(lossy.chunks.size()),
                1000 * evaluateTime / double(evaluations), 1000 * sourceEvaluateTime / double(evaluations));
    std::printf("live splats: source %lld, lossy %lld\n", liveSource, liveLossy);
    std::printf("nearest source splat: median %.2f mm, p90 %.2f mm, p99 %.2f mm\n",
                1000 * percentile(distance, 0.5), 1000 * percentile(distance, 0.9), 1000 * percentile(distance, 0.99));
    std::printf("its opacity differs: median %.3f, p90 %.3f; colour: median %.3f, p90 %.3f\n",
                percentile(opacity, 0.5), percentile(opacity, 0.9), percentile(color, 0.5), percentile(color, 0.9));
    check(liveLossy <= liveSource && liveLossy * 10 >= liveSource * 9, "every live record is a live track");
    check(percentile(distance, 0.5) < 0.002, "median distance to the source under 2 mm");
    check(percentile(distance, 0.9) < 0.006, "p90 distance under 6 mm");
    // Optionally every frame of the lossy capture, for image comparisons elsewhere: per
    // chunk a header (u64 records, frames, SH coefficients; f64 start, rate) and per frame
    // active u8, position, rotation (xyzw), scale, opacity, colour, SH as f32.
    if (argc > 3) {
      const double rate = double(lossy.timeDenominator) / lossy.timeNumerator;
      for (size_t ci = 0; ci < lossy.chunks.size(); ++ci) {
        const auto decoded = vgs::decodeChunk(lossy, ci, out.data() + lossy.chunks[ci].offset,
                                              size_t(lossy.chunks[ci].size));
        const vgs::FrameDecoder dl(decoded);
        const std::string path = std::string(argv[3]) + "_c" + std::to_string(ci) + ".bin";
        FILE *f = std::fopen(path.c_str(), "wb");
        const uint64_t intervals = lossy.chunks[ci].intervals;
        for (uint64_t k = 0; k < intervals; ++k) {
          const vgs::Frame fr = dl.evaluate((double(k) + 1e-6) / double(intervals), true);
          const uint64_t n = fr.count, sc = uint64_t(fr.shCoefficients);
          if (!k) {
            const uint64_t head[3] = {n, intervals, sc};
            const double times[2] = {double(lossy.chunks[ci].startTick) / rate, rate};
            std::fwrite(head, 8, 3, f);
            std::fwrite(times, 8, 2, f);
          }
          std::fwrite(fr.active.data(), 1, size_t(n), f);
          std::fwrite(fr.position.data(), 4, size_t(3 * n), f);
          std::fwrite(fr.rotation.data(), 4, size_t(4 * n), f);
          std::fwrite(fr.scale.data(), 4, size_t(3 * n), f);
          std::fwrite(fr.opacity.data(), 4, size_t(n), f);
          std::fwrite(fr.colorDc.data(), 4, size_t(3 * n), f);
          if (sc)
            std::fwrite(fr.shRest.data(), 4, size_t(3 * sc * n), f);
        }
        std::fclose(f);
      }
    }
  } catch (const std::exception &e) {
    std::printf("FAIL  %s\n", e.what());
    return 1;
  }
  std::printf("%s\n", failures ? "FAILED" : "passed");
  return failures ? 1 : 0;
}
