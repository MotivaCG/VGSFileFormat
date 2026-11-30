#pragma once
/**
 * @file vgsframe.h
 * @brief Rigid capture motion and evaluation of decoded chunks into frames.
 */
#include "vgscodec.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
namespace vgs {
namespace detail { struct TrackChunk; }
/**
 * Rigid motion of a whole capture: world = translation + scale * rotate(rotation, local).
 *
 * Rotation is a unit quaternion, xyzw; scale is uniform and positive. A capture without
 * motion samples behaves as if every sample were the identity.
 *
 * Stored per chunk as the shared attribute MotionSamples: one sample at every sample point
 * of the chunk (intervals + 1), each eight little-endian f64 in the order
 * tx ty tz qx qy qz qw s. Between two samples, translation and scale are interpolated
 * linearly and rotation by spherical linear interpolation along the shorter arc, with the
 * same fraction used for every other attribute.
 *
 * FrameDecoder applies the motion: positions, rotations and scales are moved, and the
 * higher-order spherical harmonics are rotated, so a reader of Frame needs no further
 * step. A renderer that evaluates the stored attributes itself applies motion(t) as a
 * model matrix and evaluates the harmonics with the view direction rotated by the inverse
 * rotation.
 */
struct Motion {
  double translation[3] = {0, 0, 0}; ///< Translation.
  double rotation[4] = {0, 0, 0, 1}; ///< Unit quaternion, xyzw.
  double scale = 1;                  ///< Uniform scale, positive.
  /** @return True when the motion is exactly the identity. */
  bool isIdentity() const;
  /**
   * Writes the motion as a row-major 3x4 matrix, [R*s | t].
   *
   * @param[out] out  Receives the 12 matrix elements.
   */
  void matrix(double out[12]) const;
};
/** Size of one stored motion sample, in bytes (eight f64). */
constexpr uint64_t MotionSampleBytes = 64;
/**
 * Returns the numerical descriptor motion samples are stored with: 8-byte words split
 * into four 16-bit fields, entropy coded losslessly. Its totalRows is samples * 8.
 *
 * @param samples  Number of motion samples.
 * @return The descriptor.
 */
Spec motionSamplesSpec(uint64_t samples);
/**
 * Tells whether a descriptor is the motion samples descriptor for the given row and sample
 * counts.
 *
 * @param spec       Descriptor to check.
 * @param totalRows  The page's total rows.
 * @param samples    The expected number of motion samples.
 * @return True when @p spec matches motionSamplesSpec(@p samples) and @p totalRows.
 */
bool isMotionSamplesSpec(const Spec &spec, uint64_t totalRows, uint64_t samples);
/**
 * Tells whether a capture declares motion. If it does, every chunk carries its samples.
 *
 * @param header  The capture's header.
 * @return True when the capture declares motion.
 */
bool declaresMotion(const Header &header);
/**
 * Serialises motion samples in the stored layout (see Motion).
 *
 * @param samples  The samples, one per sample point of the chunk.
 * @return The stored bytes, MotionSampleBytes per sample.
 */
Bytes packMotionSamples(const std::vector<Motion> &samples);
/**
 * Parses stored motion samples.
 *
 * Validates each sample (finite values, unit rotation within 1e-6, scale in (0, 1e6]) and
 * renormalises the rotation.
 *
 * @param data     Stored bytes.
 * @param size     Size of @p data in bytes.
 * @param samples  Expected number of samples.
 * @return The samples.
 * @throws Error  On invalid input.
 */
std::vector<Motion> unpackMotionSamples(const uint8_t *data, size_t size, uint64_t samples);
/**
 * Interpolates between two motion samples: linearly for translation and scale, and by
 * spherical linear interpolation along the shorter arc for rotation.
 *
 * @param a         Motion at fraction 0.
 * @param b         Motion at fraction 1.
 * @param fraction  Interpolation fraction, 0 to 1.
 */
Motion interpolateMotion(const Motion &a, const Motion &b, double fraction);
/**
 * Computes the spherical harmonic rotation matrices for one rotation, in this format's
 * coefficient order: rotated = M * stored.
 *
 * @param[in]  rotation  Unit quaternion, xyzw.
 * @param[out] band1     Band 1, 3x3, row-major.
 * @param[out] band2     Band 2, 5x5, row-major.
 * @param[out] band3     Band 3, 7x7, row-major.
 */
void shRotationMatrices(const double rotation[4], double band1[9], double band2[25],
                        double band3[49]);

/**
 * Owning frame arrays.
 *
 * Inactive records are retained, so indices stay stable within a chunk; @ref active
 * marks the live ones.
 */
struct Frame {
  double seconds = 0; ///< Time of the frame, in seconds.
  /** Chunk the frame came from, and the sample it starts from. */
  int chunkIndex = 0, sampleIndex = 0;
  float sampleAlpha = 0; ///< Fraction towards the next sample, 0 to 1.
  uint64_t count = 0;    ///< Number of records in every array.
  /**
   * Per-record arrays. position: xyz. rotation: xyzw. scale and opacity: activated.
   * colorDc: RGB, 0.5 + C0 * SH0. shRest: [splat][shCoefficients][RGB], with three, eight
   * or fifteen coefficients for SH degree 1, 2 or 3.
   */
  std::vector<float> position, rotation, scale, opacity, colorDc, shRest;
  /**
   * Outward surface normal of every splat, xyz, in the frame's space. Empty when the
   * capture carries none; zero for a splat of a group written without normals.
   */
  std::vector<float> normal;
  /** Coefficients per splat in shRest; 0 when the frame was evaluated without SH. */
  int shCoefficients = 0;
  std::vector<uint8_t> active; ///< One byte per record; non-zero where the record is live.
};
/**
 * Evaluates frames from the assembled attributes of one decoded chunk.
 *
 * Has no Qt or renderer dependency. Construct once per chunk, then evaluate repeatedly.
 * Throws vgs::Error on invalid data.
 */
class FrameDecoder {
public:
  /**
   * What the decoded chunk passed to the constructor holds, and therefore which requests
   * it can answer.
   *
   * - Frame: the whole frame, with every base attribute and the SH layers if they were
   *   decoded.
   * - Positions: the position attributes alone (see usedByPositions()), which is all
   *   evaluatePositions() reads and about a third of the base layer's decoding. A chunk
   *   built this way answers only evaluatePositions(); evaluate() throws.
   */
  enum class Contents { Frame, Positions };

  /**
   * Tells whether evaluatePositions() reads an attribute. A caller that decodes pages
   * itself and only needs positions keeps these and skips the rest of the base layer.
   *
   * @param attribute  Attribute ID.
   */
  static bool usedByPositions(uint32_t attribute);

  /**
   * Assembles a decoded chunk for evaluation.
   *
   * @param chunk           The decoded chunk.
   * @param secondsPerTick  From the header (timeNumerator / timeDenominator), which the
   *                        encoder takes from the source; the default, 30 Hz, is only a
   *                        fallback.
   * @param contents        What @p chunk holds; see Contents.
   * @throws Error  On invalid data.
   */
  explicit FrameDecoder(const DecodedChunk &chunk, double secondsPerTick = 1.0 / 30.0,
                        Contents contents = Contents::Frame);
  /** @return What the chunk holds. */
  Contents contents() const { return held; }
  /**
   * Evaluates the frame at a normalised time within the chunk.
   *
   * @param normalizedTime  Position within the chunk, in [0, 1).
   * @param includeSh       Whether to evaluate the higher-order SH.
   * @throws Error  When the chunk holds Contents::Positions only, or on invalid data.
   */
  Frame evaluate(double normalizedTime, bool includeSh = true) const;
  /**
   * Parallel-for used by evaluateInto(): runs body(0) to body(count - 1) in any manner and
   * returns when all have finished.
   */
  using Parallel =
      std::function<void(size_t count, const std::function<void(size_t index)> &body)>;
  /**
   * As evaluate(), into a frame the caller keeps.
   *
   * A frame of a quarter of a million splats holds tens of megabytes of arrays, and
   * returning one by value allocates and zero-fills all of them on every call. Passing the
   * same frame back reuses its buffers: resizing a vector to its current size does
   * nothing.
   *
   * With @p pieces above 1, the splats are split into that many ranges and handed to
   * @p parallel. Every splat is computed from shared tables and from nothing another splat
   * writes, so the frame is bit-identical however it is split. With 1, or without
   * @p parallel, everything runs on the calling thread.
   *
   * @param normalizedTime  Position within the chunk, in [0, 1).
   * @param includeSh       Whether to evaluate the higher-order SH.
   * @param[in,out] out     Frame to fill; its buffers are reused.
   * @param pieces          Number of ranges to split the splats into.
   * @param parallel        Optional parallel-for; see Parallel.
   * @throws Error  When the chunk holds Contents::Positions only, or on invalid data.
   */
  void evaluateInto(double normalizedTime, bool includeSh, Frame *out, size_t pieces = 1,
                    const Parallel &parallel = {}) const;
  /**
   * Evaluates positions alone, as [splat][xyz].
   *
   * A renderer that evaluates everything else on the GPU still needs positions on the CPU
   * when it sorts splats by depth there, and reading them back from the GPU costs tens of
   * milliseconds on a phone.
   *
   * @param normalizedTime  Position within the chunk, in [0, 1).
   * @param[out] out        Receives 3 floats per splat; its buffer is reused.
   */
  void evaluatePositions(double normalizedTime, std::vector<float> *out) const;
  /**
   * @return True when the chunk carries motion samples. Every evaluation above has
   *         already applied the motion.
   */
  bool hasMotion() const { return !motionSamples.empty(); }
  /**
   * @param normalizedTime  Position within the chunk, in [0, 1).
   * @return The chunk's motion at that time.
   */
  Motion motion(double normalizedTime) const;

private:
  struct Block {
    uint64_t splats = 0, intervals = 0, shStaticEntries = 0,
             shTemporalEntries = 0, sh0Entries = 0, opacityEntries = 0,
             rotationEntries = 0, positionEntries = 0;
    bool positionPerSample = false, rotationPerSample = false;
    double positionMin = 0, positionMax = 0, trajectoryMin = 0,
           trajectoryMax = 0;
    std::map<std::string, Bytes> arrays;
    uint64_t samples() const { return intervals + 1; }
    const char *array(const char *name) const;
  };
  struct SharedBasis {
    std::vector<float> sh0, opacity, position, rotation;
  };
  std::vector<Block> blocks;
  // Encoding 3: the chunk's tracks, evaluated instead of the blocks' encoding-0 arrays.
  std::shared_ptr<const detail::TrackChunk> tracks;
  std::vector<Motion> motionSamples;
  double secondsPerTick = 1.0 / 30.0;
  Contents held = Contents::Frame;
  void buildBasis(const Block &, uint64_t, float, bool, bool,
                  SharedBasis *) const;
};
} // namespace vgs
