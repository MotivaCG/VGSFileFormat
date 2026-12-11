// Clusters (FORMAT.md, Clusters): every chunk of a capture carries them, they take every
// record once, and every live position at every frame lies in its cluster's box.
// Also reports how tight they are: the box over the chunk against the box at each frame.
//
//   vgs_clusters <capture.vgs> [chunks]
#include "vgsdecoder/vgsdecoder.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char **argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: vgs_clusters <capture.vgs> [chunks]\n");
    return 2;
  }
  try {
    auto capture = vgsdec::Capture::openFile(argv[1]);
    const size_t chunks = std::min(capture.chunkCount(), argc > 2 ? size_t(std::atoi(argv[2])) : capture.chunkCount());
    const double fps = capture.frameRate();
    size_t failures = 0, clusterTotal = 0, records = 0, outside = 0, smallest = SIZE_MAX, largest = 0;
    double unionDiagonal = 0, frameDiagonal = 0;
    size_t unionCount = 0, frameCount = 0;
    for (size_t ci = 0; ci < chunks; ++ci) {
      const auto &info = capture.chunk(ci);
      std::vector<std::vector<float>> tight;
      for (uint64_t f = 0; f < info.intervals; ++f) {
        const double t = info.startSeconds + double(f) / fps;
        const auto &frame = capture.setTime(t, false);
        if (frame.chunkIndex != ci)
          continue;
        if (!frame.clusters) {
          std::printf("FAIL: chunk %zu has no clusters\n", ci);
          return 1;
        }
        if (f == 0) {
          uint64_t next = 0;
          std::vector<uint8_t> taken(size_t(frame.splatCount), 0);
          for (uint64_t i = 0; i < frame.splatCount; ++i) {
            const uint32_t r = frame.clusterRecords[i];
            if (r >= frame.splatCount || taken[r]++) {
              std::printf("FAIL: chunk %zu record list repeats or overflows at %llu\n", ci, (unsigned long long)i);
              ++failures;
              break;
            }
          }
          for (size_t k = 0; k < frame.clusterCount; ++k) {
            const auto &c = frame.clusters[k];
            if (c.first != next || !c.count) {
              std::printf("FAIL: chunk %zu cluster %zu does not follow on\n", ci, k);
              ++failures;
            }
            next = c.first + c.count;
            smallest = std::min<size_t>(smallest, size_t(c.count));
            largest = std::max<size_t>(largest, size_t(c.count));
            if (c.bounds[0] <= c.bounds[3]) {
              double d = 0;
              for (int a = 0; a < 3; ++a)
                d += double(c.bounds[a + 3] - c.bounds[a]) * (c.bounds[a + 3] - c.bounds[a]);
              unionDiagonal += std::sqrt(d);
              ++unionCount;
            }
          }
          if (next != frame.splatCount) {
            std::printf("FAIL: chunk %zu clusters cover %llu of %llu records\n", ci,
                        (unsigned long long)next, (unsigned long long)frame.splatCount);
            ++failures;
          }
          clusterTotal += frame.clusterCount;
          records += size_t(frame.splatCount);
        }
        for (size_t k = 0; k < frame.clusterCount; ++k) {
          const auto &c = frame.clusters[k];
          float lo[3] = {INFINITY, INFINITY, INFINITY}, hi[3] = {-INFINITY, -INFINITY, -INFINITY};
          bool any = false;
          for (uint64_t e = c.first; e < c.first + c.count && e < frame.splatCount; ++e) {
            const uint64_t r = frame.clusterRecords[e];
            if (!frame.active[r])
              continue;
            any = true;
            for (int a = 0; a < 3; ++a) {
              const float v = frame.positions[r * 3 + size_t(a)];
              lo[a] = std::min(lo[a], v), hi[a] = std::max(hi[a], v);
              const float slack = 1e-5f * (1 + std::abs(v));
              if (v < c.bounds[a] - slack || v > c.bounds[a + 3] + slack)
                ++outside;
            }
          }
          if (any) {
            double d = 0;
            for (int a = 0; a < 3; ++a)
              d += double(hi[a] - lo[a]) * (hi[a] - lo[a]);
            frameDiagonal += std::sqrt(d);
            ++frameCount;
          }
        }
      }
    }
    if (outside) {
      std::printf("FAIL: %zu coordinates outside their cluster's box\n", outside);
      ++failures;
    }
    std::printf("%zu chunks, %zu clusters, %zu..%zu records (mean %.0f)\n", chunks, clusterTotal,
                smallest, largest, clusterTotal ? double(records) / double(clusterTotal) : 0.0);
    std::printf("mean box diagonal: %.1f cm over the chunk, %.1f cm at a frame\n",
                unionCount ? 100 * unionDiagonal / double(unionCount) : 0.0,
                frameCount ? 100 * frameDiagonal / double(frameCount) : 0.0);
    return failures ? 1 : 0;
  } catch (const std::exception &e) {
    std::printf("FAIL: %s\n", e.what());
    return 1;
  }
}
