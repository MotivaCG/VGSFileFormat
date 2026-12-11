// SPDX-License-Identifier: LicenseRef-VGS-Decoder-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary VGS Decoder component; not open source.
// Supplied decoder components are free to use, including commercially.
// Integration and redistribution within end-user products are subject to
// the VGS Decoder licence; standalone SDK redistribution is not permitted.
// No ownership or licensing authority is transferred to ScanMeNow,
// The4DScanner or other recipients. See the VGS Decoder LICENSE.md supplied
// with the package for permissions, restrictions and liability terms.

#ifndef VGSDECODER_H
#define VGSDECODER_H

/**
 * @file vgsdecoder.h
 * @brief C++ API for reading VFGS captures (.vgs and .pgs).
 *
 * Opening a capture authenticates it. A successfully constructed Capture guarantees that
 * its structure, metadata and chunk table came unaltered from the authoring pipeline; any
 * authentication failure throws Error(InvalidCapture), whose message is exactly
 * "invalid 4dgs capture".
 *
 * @code
 * vgsdec::Capture capture = vgsdec::Capture::openFile("boxing.vgs");
 * printf("%s by %s, %.2f s\n", capture.metadata().title.c_str(),
 *        capture.metadata().author.c_str(), capture.duration());
 *
 * for (double t = 0; t < capture.duration(); t += 1.0 / 30) {
 *   const vgsdec::Frame &frame = capture.setTime(t);
 *   draw(frame.positions, frame.rotations, frame.scales, frame.colors,
 *        frame.splatCount);
 * }
 * @endcode
 *
 * This library only reads. It cannot write a capture and holds no private key: the
 * container writer and the signing key are compiled into the encoder library only, so
 * this library can be distributed to any party that needs to play a file.
 *
 * A capture can be opened from a path, from a block of memory, or from a Source
 * implemented by the caller (for example over a socket or a CDN). Authentication needs
 * only the first kilobytes of the file, so a streaming reader knows whether a file is
 * genuine before fetching any payload.
 *
 * @par Threading and real-time playback
 * A Capture belongs to one thread. It holds the decoded chunks and the last frame it
 * produced without synchronisation, so calling setTime() on one Capture from two threads
 * is a data race. Two Capture objects over the same file may be used on two threads.
 *
 * @par
 * Evaluating a frame of a quarter of a million splats takes around 16 ms, about half a
 * frame at 30 fps, and decoding a chunk takes around 200 ms once per second. A renderer
 * that calls setTime() and waits spends half its frame budget before drawing, and stalls
 * at every chunk boundary.
 *
 * @par
 * The recommended arrangement is to run the Capture on its own thread and let the
 * renderer draw the most recent completed frame rather than wait for the next one. The
 * display then runs at its own rate regardless of the decoder; smooth playback comes
 * from this decoupling rather than from the decoder fitting inside a frame.
 *
 * @code
 * decode thread:  frame = capture.setTime(t);  publish(copy of frame);
 *                 capture.prepare(capture.chunkAt(t + 1.0), 8);
 * render thread:  draw(latest published frame);
 * @endcode
 *
 * @par
 * Frame arrays belong to the Capture and are replaced by its next setTime(), so data
 * passed between threads must be a copy or a buffer owned by the renderer.
 *
 * @par
 * Capture::prepare() decodes the next chunk a few milliseconds at a time, so the cost of
 * a chunk decode is never paid within a single frame. Without it, one frame per second is
 * late regardless of the thread arrangement.
 */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace vgsdec {

/**
 * Message of every authenticity failure: exactly "invalid 4dgs capture".
 *
 * Every authenticity failure reports this message and nothing more: an altered header,
 * altered metadata, an altered table or chunk directory, a broken, missing or unknown
 * signature, or a truncated file. The message does not identify which check failed, since
 * that information is of no use to a caller and of some use to an attacker.
 *
 * Two failures report a different message, because they concern what the file is rather
 * than its authenticity:
 *
 *   - bytes that are not a VFGS file at all report so, which a loader choosing between
 *     formats needs to know;
 *   - a VFGS file of a version this build does not read reports that, so an application
 *     can ask the user to update rather than report the capture as broken.
 *
 * Neither reveals anything: both are decided from the first eight bytes, which the
 * supplier of the file already knows.
 */
extern const char *const InvalidCapture;

/** Exception thrown by this library: a malformed file, a failed read, a failed signature. */
class Error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

/** Byte source for Capture::openStream(). Implement it to stream from a file, a socket or a CDN. */
class Source {
public:
  virtual ~Source() = default;
  /**
   * Reads a byte range.
   *
   * @param offset     Offset of the first byte.
   * @param size       Number of bytes to read.
   * @param[out] into  Destination; receives exactly @p size bytes.
   * @return False when the range is not available. A short read is a failure, not a
   *         partial success.
   */
  virtual bool read(uint64_t offset, size_t size, uint8_t *into) = 0;
  /** @return Total size in bytes, or 0 when the source does not know it in advance. */
  virtual uint64_t size() const = 0;
  /**
   * Optional direct access to bytes the source already holds.
   *
   * Returns a pointer to `size` bytes at `offset` that stays valid until the next call on
   * this source, or null when the source cannot provide one. A source that already holds
   * the bytes (a mapped file, a downloaded buffer) should implement this: a chunk is tens
   * of megabytes and the decoder reads each one whole, so answering here rather than
   * through read() saves one copy of every chunk.
   */
  virtual const uint8_t *map(uint64_t /*offset*/, size_t /*size*/) { return nullptr; }
};

/** Descriptive metadata of a capture. All strings are UTF-8. */
struct Metadata {
  /** Catalogue identifier, assigned by hand rather than derived from the capture. */
  std::string id;
  /** Descriptive fields. */
  std::string title, author, projectName, takeName, captureStudio, copyright,
      softwareName, softwareVersion;
  std::vector<std::string> tags; ///< Free-form tags.
};

/** One chunk of the timeline, located without decoding anything. */
struct ChunkInfo {
  /** First tick, interval count, splat records, and location of the chunk in the file. */
  uint64_t startTick = 0, intervals = 0, splats = 0, offset = 0, size = 0;
  /** Box containing every live position in the chunk: minXYZ then maxXYZ. */
  float bounds[6] = {};
  /** The chunk's time span, in seconds. */
  double startSeconds = 0, endSeconds = 0;
};

/**
 * Number of decoded chunks kept during playback.
 *
 * Decoding a chunk is the expensive operation; keeping a few decoded lets a player step
 * back a second, or run slightly ahead, without decoding again. Keeping too many exhausts
 * memory on constrained devices, so the cache has a budget.
 *
 * @ref behind and @ref ahead describe the shape of the window, but the budget is their sum
 * plus the chunk being played. Nothing is evicted while the total fits, even if one side
 * exceeds its own share: near the end of a timeline there is nothing ahead to keep, and
 * evicting what is behind would only cause it to be decoded again on the way back.
 *
 * A capture starts with one chunk on either side: three chunks held, and about one second
 * of backward stepping without decoding. Larger values pay off only when something decodes
 * ahead of playback rather than on demand; smooth playback depends on the bytes being
 * downloaded, not on decoding them twice.
 *
 * The WebAssembly build adds a 192 MB ceiling, because a browser cannot know the machine
 * it runs on; a native build has none, leaving the choice to the embedding application.
 * Both are build options (VGS_CACHE_BEHIND, VGS_CACHE_AHEAD, VGS_CACHE_MAX_BYTES), and
 * Capture::setCachePolicy() overrides them at runtime.
 */
struct CachePolicy {
  size_t behind = 1; ///< Decoded chunks to keep before the one being played.
  size_t ahead = 1;  ///< Decoded chunks to keep after the one being played.
  /**
   * Ceiling on the decoded chunks held, in bytes; 0 means no ceiling. The chunk being
   * played is never evicted, so a single chunk larger than the ceiling still plays.
   */
  uint64_t maxBytes = 0;
};

/** The signature a capture carries, after it has been verified. */
struct Signature {
  uint32_t algorithm = 0; ///< 1: Ed25519.
  uint32_t keyId = 0;     ///< Identifier of the signing key.
  uint64_t signedBytes = 0; ///< Number of bytes covered by the signature.
};

/**
 * Neighbouring records of one chunk and the box they stay in, for culling, binning and
 * sorting a few hundred boxes instead of every splat. Captures written since clusters were
 * added to the format (FORMAT.md, Clusters) carry them; older ones have none.
 *
 * A cluster's records are entries @ref first to first + count - 1 of the chunk's cluster
 * record list (Frame::clusterRecords, ChunkData::clusterRecords), which holds every record
 * of the chunk once, cluster by cluster, each cluster's in ascending order. A renderer that
 * draws record clusterRecords[i] at slot i has every cluster in one contiguous range.
 */
struct Cluster {
  uint64_t first = 0; ///< First entry of the cluster in the chunk's cluster record list.
  uint64_t count = 0; ///< Number of records.
  /**
   * Box every live position of these records stays in over the whole chunk: minXYZ then
   * maxXYZ, in the same space as Frame::positions. Its minimum is above its maximum when
   * none of them is alive in the chunk.
   */
  float bounds[6] = {};
};

/**
 * One instant of the capture, as plain arrays ready to upload or iterate.
 *
 * The pointers belong to the Capture and are replaced by the next setTime(); copy any
 * data that must persist. Every array has splatCount entries of the stated width, indexed
 * identically, so element i of each array describes the same splat.
 */
struct Frame {
  double seconds = 0; ///< Time of this instant, in seconds.
  /**
   * Number of records in this frame's arrays. Records that are not alive at this instant
   * are kept rather than removed, so an index identifies the same splat for the whole
   * chunk and a renderer can keep its buffers stable; @ref active marks the live ones.
   */
  uint64_t splatCount = 0;
  /** Number of live records: the count to size a draw call with. */
  uint64_t activeCount = 0;

  const float *positions = nullptr;  ///< 3 per splat, xyz.
  const float *rotations = nullptr;  ///< 4 per splat, xyzw.
  const float *scales = nullptr;     ///< 3 per splat, activated.
  const float *opacities = nullptr;  ///< 1 per splat, activated.
  const float *colors = nullptr;     ///< 3 per splat, RGB from the SH DC term.

  /** 3 per coefficient per splat, or null when the frame was decoded without them. */
  const float *sphericalHarmonics = nullptr;
  /** Coefficients per splat in sphericalHarmonics: 3, 8 or 15 for degree 1, 2 or 3. */
  int shCoefficients = 0;

  /** 1 per splat: non-zero where the record is alive at this instant. */
  const uint8_t *active = nullptr;

  /** Index of the chunk this instant came from. */
  size_t chunkIndex = 0;

  /**
   * 3 per splat: the outward surface normal, for renderers that light splats; null when
   * the capture carries none. Unit length, in the same space as @ref positions.
   */
  const float *normals = nullptr;

  /** The chunk's clusters; null when it has none. See Cluster. */
  const Cluster *clusters = nullptr;
  size_t clusterCount = 0; ///< Number of entries in @ref clusters.
  /** Every record of the chunk, cluster by cluster (@ref splatCount entries); null without clusters. */
  const uint32_t *clusterRecords = nullptr;
};

/**
 * How much of the work this library performs; the most significant choice a caller
 * makes.
 *
 * With `Floats`, a chunk is decompressed and evaluated: setTime() returns plain arrays of
 * positions, rotations, scales, opacities and colours. This costs about 16 ms per frame
 * for a quarter of a million splats: half a frame at 30 fps, and more than a whole frame
 * on a headset at 90 fps.
 *
 * With `Packed`, a chunk is decompressed and nothing more. The result is handed over as
 * buffers to upload, and each frame only reports where the current time falls between two
 * of the chunk's samples. Decompression costs the same in both modes; `Packed` omits the
 * evaluation.
 *
 * `Packed` moves the evaluation to the caller; it does not remove it. This library does
 * not touch a GPU: it contains no shader and uses no graphics API. `Packed` is intended
 * for a renderer that interpolates and activates in its own vertex shader, on data the GPU
 * needs anyway, and the buffers and the sample pair are shaped for that purpose. Taking
 * `Packed` and then evaluating on the CPU gains nothing over `Floats`.
 *
 * Use `Floats` for computation (an exporter, a physics body, a collision mesh) and
 * `Packed` for drawing, only when the shader performs the evaluation. In that case the
 * per-frame CPU cost no longer depends on the splat count or on the number of captures
 * playing.
 *
 * `Packed` requires the shader to know how the attributes are encoded, as described in
 * FORMAT.md. `Floats` keeps that knowledge inside the library.
 */
enum class Output {
  Floats, ///< Decompress and evaluate on the CPU; frames are plain arrays.
  Packed  ///< Decompress only; buffers are evaluated by the caller's shader.
};

/**
 * One array of a prepared chunk, as stored, ready to upload.
 *
 * @ref kind and @ref width describe how to read an element; FORMAT.md, under the
 * numerical descriptor, defines each kind. An attribute larger than one page arrives as
 * several buffers with the same @ref attribute and ascending @ref firstRow.
 */
struct Buffer {
  uint32_t attribute = 0; ///< Attribute ID.
  uint32_t group = 0;     ///< Group index within the chunk.
  /** 0 base, 1 static spherical harmonics, 2 temporal. */
  uint32_t layer = 0;
  /** First row of this buffer, its row count, and the attribute's total rows. */
  uint64_t firstRow = 0, rows = 0, totalRows = 0;
  uint32_t kind = 0, width = 0; ///< Numerical descriptor kind and width.
  const uint8_t *data = nullptr; ///< Buffer contents.
  uint64_t size = 0;             ///< Size of @ref data in bytes.
};

/** A group of splats within a chunk, and the ranges its values are reconstructed against. */
struct GroupData {
  uint32_t type = 0, flags = 0;     ///< Group type and flags, as stored.
  uint64_t splats = 0, intervals = 0; ///< Splat records and intervals.
  /**
   * Number of entries in each of the chunk's shared tables, in order: static spherical
   * harmonics, temporal spherical harmonics, base colour, opacity, rotation, position.
   * Only the first group, which holds the tables, fills these in.
   *
   * A shader needs them to size the textures it uploads the tables into and to index
   * them, so they are provided rather than left to be inferred from buffer sizes.
   */
  uint64_t counts[6] = {};
  /** Ranges the group's position and trajectory values are reconstructed against. */
  double positionMin = 0, positionMax = 0, trajectoryMin = 0, trajectoryMax = 0;
};

/** Everything a shader needs about one prepared chunk. Valid until the chunk is evicted. */
struct ChunkData {
  size_t chunkIndex = 0; ///< Index of the chunk.
  /** Samples in this chunk; a frame falls between two of them. */
  uint64_t sampleCount = 0;
  const GroupData *groups = nullptr; ///< Groups of the chunk.
  size_t groupCount = 0;             ///< Number of entries in @ref groups.
  const Buffer *buffers = nullptr;   ///< Buffers of the chunk.
  size_t bufferCount = 0;            ///< Number of entries in @ref buffers.
  /** Total size of all buffers, in bytes: the cost of uploading the chunk. */
  uint64_t totalBytes = 0;
  /**
   * The chunk's clusters, read from its cluster buffers (which are among @ref buffers
   * too); null when it has none. See Cluster.
   */
  const Cluster *clusters = nullptr;
  size_t clusterCount = 0; ///< Number of entries in @ref clusters.
  /** Every record of the chunk, cluster by cluster; null without clusters. */
  const uint32_t *clusterRecords = nullptr;
  uint64_t clusterRecordCount = 0; ///< Number of entries in @ref clusterRecords.
};

/**
 * Default playback behaviour intended by the capture's author: play once and hold the
 * last frame, loop, or play forward and backward. A player starts the capture this way
 * unless its user chooses otherwise.
 */
enum class PlaybackMode { Once = 0, Loop = 1, PingPong = 2 };

/**
 * Reserved; not used by any player yet. How the performer moved while captured. A walking
 * capture stays where it was captured; Capture::movingSpeed() gives the speed at which to
 * carry it along.
 */
enum class MotionType { InPlace = 0, Walking = 1 };

/**
 * Rendering hints, as bits; a renderer honours the ones it can and ignores the rest.
 *
 * AntialiasedSplats: the capture was trained with anti-aliasing (Mip-Splatting's
 * screen-space filter). Where a renderer widens a sub-pixel splat to a pixel, it lowers
 * that splat's opacity by the same factor (as PlayCanvas' gsplat antiAlias does);
 * otherwise the needle-shaped splats such training produces appear as solid lines.
 */
enum RenderHint : uint32_t { AntialiasedSplats = 1 };

/**
 * How much of a chunk to decode. Each level includes everything the previous one does.
 *
 * `examples/vgspagecost.cpp` measures the cost of each level on a given capture.
 */
enum class Detail {
  /**
   * The position attributes alone: what positionsAt() reads, and nothing else. Intended
   * for a renderer that evaluates everything on the GPU but sorts splats by depth on the
   * CPU (WebGL, which has no compute shaders to sort with), and therefore needs positions
   * on the CPU every frame and nothing more. On the captures measured it costs about a
   * third of decoding the base layer. A chunk prepared this way serves positionsAt();
   * setTime() on it decodes the chunk again, fully.
   */
  Positions,
  Base, ///< Everything a frame needs at base colour.
  Full  ///< Base plus the spherical harmonic layers, as setTime(seconds, true) requires.
};

/**
 * One page of a chunk as its directory describes it, before anything is decoded: which
 * attribute it holds and what it costs to store and to decode. Intended for tools that
 * analyse where a capture's bytes and time go; playback never needs it.
 */
struct PageInfo {
  /** The format's name for the attribute, as spelled in FORMAT.md. */
  std::string attribute;
  uint32_t attributeId = 0; ///< Attribute ID.
  uint32_t group = 0;       ///< Group index within the chunk.
  /** 0 base, 1 static spherical harmonics, 2 temporal. */
  uint32_t layer = 0;
  uint64_t firstRow = 0, rows = 0; ///< First row and row count of the page.
  /** Bytes in the file, and bytes once decompressed. */
  uint64_t storedSize = 0, decodedSize = 0;
  /** Whether Detail::Positions decodes this page. */
  bool usedByPositions = false;
};

/**
 * Rigid motion of the whole capture at an instant: world = translation + scale *
 * rotate(local).
 *
 * A capture can carry motion, such as a performer walking across a set, as one rigid
 * motion with uniform scale per sample rather than baked into every splat. In Floats mode
 * no action is needed: setTime() and positionsAt() return positions, rotations and scales
 * already moved, and spherical harmonics already rotated. In Packed mode the buffers hold
 * the capture in its own space; a shader applies @ref matrix as a model matrix, multiplies
 * each splat's rotation by @ref rotation and its scale by @ref scale, and evaluates the
 * harmonics with the view direction rotated by the inverse rotation.
 *
 * A capture without motion reports the identity at every instant.
 */
struct Motion {
  double translation[3] = {0, 0, 0}; ///< Translation.
  /** A unit quaternion, xyzw. */
  double rotation[4] = {0, 0, 0, 1};
  double scale = 1; ///< Uniform scale.
  /** The same transform as a 4x4 column-major matrix, ready to use as a model matrix. */
  float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

/** Where a time falls between a chunk's samples: everything a frame needs in Packed mode. */
struct Instant {
  size_t chunkIndex = 0;            ///< Index of the chunk.
  uint32_t sampleA = 0, sampleB = 0; ///< The two samples the time falls between.
  /** 0 at sampleA, 1 at sampleB. */
  float alpha = 0;
};

/**
 * Parallel-for supplied by the host: runs body(0) to body(count - 1) in any manner and
 * returns when all have finished.
 *
 * A library that creates its own threads competes with those of the application: eight
 * captures with four threads each on an eight-core machine means thirty-two threads
 * competing with the renderer. When one of these is installed, the decoder creates no
 * threads at all; the work goes to the host's existing task system, shared by every
 * capture.
 *
 * `body` is safe to call from several threads at once: each call receives a different
 * index and touches different data.
 */
using ParallelFor = std::function<void(size_t count, const std::function<void(size_t index)> &body)>;

/**
 * An open, authenticated capture.
 *
 * Movable, not copyable. Not thread-safe: use each instance from one thread at a time
 * (see the file overview). Methods report failures by throwing Error.
 */
class Capture {
public:
  /** Releases the capture, its decoded chunks and any source it owns. */
  ~Capture();
  /**
   * Moves a capture.
   *
   * @param other  Capture to move from; it may then only be destroyed or assigned to.
   */
  Capture(Capture &&other) noexcept;
  /**
   * Moves a capture.
   *
   * @param other  Capture to move from; it may then only be destroyed or assigned to.
   * @return This capture.
   */
  Capture &operator=(Capture &&other) noexcept;

  /**
   * Opens a capture from a file, read as needed rather than all at once.
   *
   * @param path  File path.
   * @return The authenticated capture.
   * @throws Error  When the file cannot be opened or read, is not a VFGS file of this
   *                version, or fails authentication (InvalidCapture).
   */
  static Capture openFile(const std::string &path);

  /**
   * Opens a capture already in memory. Nothing is copied.
   *
   * @param data  The whole file. Borrowed; must outlive the returned object.
   * @param size  Size of @p data in bytes.
   * @return The authenticated capture.
   * @throws Error  When the data is not a VFGS file of this version, is malformed, or
   *                fails authentication (InvalidCapture).
   */
  static Capture openMemory(const uint8_t *data, size_t size);

  /**
   * Opens a capture from a source, reading only what authentication requires.
   *
   * @param source  Byte source. Borrowed; must outlive the capture.
   * @return The authenticated capture.
   * @throws Error  When a read fails, the data is not a VFGS file of this version, is
   *                malformed, or fails authentication (InvalidCapture).
   */
  static Capture openStream(Source &source);

  /**
   * Tells whether the first bytes of a file look like a capture this build can read
   * (magic and version), without opening it and without throwing. Useful for choosing a
   * loader; says nothing about whether the file is genuine.
   *
   * @param data  Start of the file; may be null.
   * @param size  Bytes available; at least 8 are needed for a true result.
   */
  static bool looksLikeCapture(const uint8_t *data, size_t size);

  /**
   * Number of bytes from the start of a file that authentication needs.
   *
   * @param data  Start of the file.
   * @param size  Bytes available.
   * @throws Error  On a malformed prefix, a file that is not VFGS, or an unsupported version.
   */
  static uint64_t structuralSize(const uint8_t *data, size_t size);

  /** @return The format version this build reads. */
  static uint32_t formatVersion();

  /** @name Capture metadata
   *  What the capture states about itself. Available as soon as it is open.
   */
  ///@{

  /** @return The descriptive metadata. */
  const Metadata &metadata() const;
  /** @return The capture's identifier: 16 raw bytes, owned by the capture. */
  const uint8_t *uuid() const;
  /** @return The identifier as 8-4-4-4-12 lowercase hexadecimal. */
  std::string uuidText() const;
  /** @return Creation time, in milliseconds since the Unix epoch, UTC. */
  uint64_t createdMillis() const;
  /** @return The verified signature. */
  const Signature &signature() const;
  /** @return The capture's format version (the only version this build accepts). */
  uint32_t version() const;
  /**
   * @return True when every attribute's pages are stored without entropy coding, as
   *         declared per attribute in the header.
   */
  bool isUncompressed() const;
  /**
   * @return True when the capture was saved lossy (encoding 3: bones and tracks;
   *         FORMAT.md). Floats frames are read the same way either way. Packed buffers
   *         then hold that encoding's attributes, which a shader written for the lossless
   *         ones cannot evaluate; such a renderer must use Output::Floats.
   */
  bool isLossy() const;

  ///@}

  /** @name Timeline */
  ///@{

  /** @return The last time that can be requested, in seconds. Time runs from 0 to this value. */
  double duration() const;
  /** @return Number of frames. */
  uint64_t frameCount() const;
  /** @return Frames per second of the capture's own timebase. */
  double frameRate() const;
  /** @return Start of this capture on an external timeline, in seconds. */
  double startSeconds() const;
  /** @return The default playback behaviour; see PlaybackMode. */
  PlaybackMode playbackMode() const;
  /** @return Reserved: how the performer moved while captured; see MotionType. */
  MotionType motionType() const;
  /** @return Reserved: speed of a walking capture, in its own units per second; 0 in place. */
  float movingSpeed() const;
  /** @return RenderHint bits. */
  uint32_t renderHints() const;
  /** @return True when the AntialiasedSplats hint is set: draw with anti-aliasing compensation. */
  bool antialiased() const { return renderHints() & AntialiasedSplats; }
  /** @return Spherical harmonic degree, 0 to 3. */
  uint32_t shDegree() const;
  /** @return Largest number of splat records in any frame. */
  uint64_t maxSplatsPerFrame() const;
  /** @return Total file size, in bytes. */
  uint64_t fileSize() const;
  /** @return The capture's box over every frame: 6 doubles, minXYZ then maxXYZ. */
  const double *bounds() const;

  /** @return Number of chunks. */
  size_t chunkCount() const;
  /**
   * @param index  Chunk index, less than chunkCount().
   * @return The chunk's description.
   * @throws Error  When @p index is out of range.
   */
  const ChunkInfo &chunk(size_t index) const;
  /**
   * @param seconds  Time in seconds.
   * @return The index of the chunk covering @p seconds, or chunkCount() when there is
   *         none.
   */
  size_t chunkAt(double seconds) const;

  ///@}

  /** @name Multithreading
   *
   *  Two operations parallelise well. Decompressing a chunk: its pages are independent,
   *  and decoding them concurrently divides the cost by about the number of cores
   *  assigned. Evaluating a frame in Floats mode: every splat is computed independently,
   *  so setTime() splits the splats into as many ranges as there are threads. The frame
   *  is bit-identical however it is split; on a quarter of a million splats with
   *  harmonics, 27 ms on one core measured 6 ms on eight.
   *
   *  Disabled by default, because the host is better placed than the decoder to decide
   *  how cores are used.
   *
   *  Several captures playing at once are already parallel without this: give each its
   *  own Capture on its own thread and they scale with the available cores, because they
   *  share nothing. Spreading one capture over more cores makes it finish sooner; it does
   *  not reduce the total work.
   *
   *  Keep (number of captures) x (threads per capture) at about the number of cores:
   *
   *  - More captures than cores: leave this disabled. The machine is already fully used,
   *    and a second level of parallelism adds scheduling overhead and risk without
   *    benefit.
   *  - Fewer captures than cores: enable it. One prominent capture on eight cores is the
   *    intended case.
   *
   *  Doing both nests one parallel-for inside another. A task system designed for nesting,
   *  as most engine task graphs and work-stealing schedulers are, runs the inner work on
   *  the calling thread rather than waiting for a free one. A simple pool with a blocking
   *  join can deadlock: every worker holds an outer task and waits on inner tasks that no
   *  thread is left to run. When parallelising per capture, set the thread count to 1.
   */
  ///@{

  /**
   * Sets how many pages may be decompressed at once, and how many ranges setTime()
   * evaluates a frame in. 1, the default, keeps everything on the calling thread.
   *
   * Without a parallel-for installed, the decoder runs the work on threads of its own,
   * created for each batch and joined at its end. With one installed, this is only the
   * number of pieces of work handed to it at a time.
   *
   * @param count  Thread or piece count; 0 is treated as 1.
   */
  void setThreadCount(unsigned count);
  /** @return The current thread count. */
  unsigned threadCount() const;

  /**
   * Installs the parallel-for the work runs on. With one installed the decoder creates
   * no threads; without one it creates its own. In both cases setThreadCount() decides
   * how many pieces run at a time.
   *
   * @param parallelFor  The host's parallel-for; an empty function removes it.
   */
  void setParallelFor(ParallelFor parallelFor);

  ///@}

  /** @name Output mode */
  ///@{

  /**
   * Chooses between evaluating on the CPU and handing the data to a shader. Changing the
   * mode drops every decoded chunk, because the two modes keep different data.
   *
   * @param output  The output mode; Output::Floats by default.
   */
  void setOutput(Output output);
  /** @return The current output mode. */
  Output output() const;

  /**
   * Returns a prepared chunk's data, to upload.
   *
   * The pointers belong to the capture and stay valid until the chunk is evicted, which
   * isChunkCached() reports.
   *
   * @param chunkIndex  Chunk index.
   * @throws Error  When not in Output::Packed mode, or when prepare() has not finished
   *                that chunk.
   */
  const ChunkData &chunkData(size_t chunkIndex) const;

  /**
   * Locates `seconds` between the samples of its chunk. Times are clamped to
   * [0, duration()].
   *
   * Performs no decoding, no allocation and no lookup beyond the chunk table. This is the
   * entire per-frame CPU work in Packed mode.
   *
   * @param seconds  Time in seconds.
   * @throws Error  When the capture has no chunk at that time.
   */
  Instant instantAt(double seconds) const;

  /**
   * @return True when the capture moves as a whole; see Motion. Known as soon as the
   *         capture is open.
   */
  bool hasMotion() const;

  /**
   * Returns the capture's motion at `seconds`.
   *
   * Interpolated between the same two samples and with the same fraction instantAt()
   * reports, so it never drifts from the rest of a Packed frame. Returns the identity for
   * a capture without motion, without requiring anything decoded.
   *
   * @param seconds  Time in seconds.
   * @throws Error  When the capture has motion and the chunk at that time is not held, in
   *                either mode. It is held after setTime(), positionsAt() or a prepare()
   *                that returned true, since the samples travel with the chunk.
   */
  Motion motionAt(double seconds) const;

  ///@}

  /** @name Playback */
  ///@{

  /**
   * Decodes the instant at `seconds` and returns it.
   *
   * Consecutive times inside one chunk reuse the decoded chunk, so playing forward costs
   * one chunk decode per chunk rather than one per frame. The number of decoded chunks
   * kept on either side is set by setCachePolicy().
   *
   * @param seconds                    Time in seconds; clamped to [0, duration()].
   * @param includeSphericalHarmonics  False skips the higher-order colour layers, which
   *                                   are most of the work when they are not needed.
   * @return The frame. Its arrays belong to the capture and are replaced by the next call.
   * @throws Error  In Output::Packed mode, for a time that is not a number, or on
   *                malformed or unauthenticated chunk data.
   */
  const Frame &setTime(double seconds, bool includeSphericalHarmonics = true);

  /**
   * Returns positions alone for the instant at `seconds`, as 3 floats per splat.
   *
   * Decodes no more than required: Detail::Positions, unless the chunk is already held
   * with more, in which case that is used as it is. A renderer that evaluates everything
   * else on the GPU still needs positions on the CPU when it sorts splats by depth there,
   * and reading them back from the GPU costs tens of milliseconds per frame on a phone.
   *
   * @param seconds          Time in seconds; clamped to [0, duration()].
   * @param[out] splatCount  Optional; receives the number of splats.
   * @return Positions owned by the capture and replaced by the next call, or null when
   *         there are none. The length is 3 * splatCount.
   * @throws Error  Under the same conditions as setTime().
   */
  const float *positionsAt(double seconds, uint64_t *splatCount = nullptr);

  /**
   * Decodes a chunk incrementally, so that no single call blocks for long.
   *
   * This is what keeps playback smooth. Decoding a chunk takes around 150 to 200 ms and a
   * frame at 30 fps lasts 33 ms, so a player that decodes a chunk when playback reaches it
   * drops frames at every boundary, however fast the decoder and however early the bytes
   * were downloaded. Spread over the second of playback before it, the same work is not
   * visible.
   *
   * @code
   * // once per frame, after drawing, with the remaining time
   * capture.prepare(capture.chunkAt(now + 1.0), 4.0);
   * @endcode
   *
   * Requesting a different chunk, or the same chunk at a different detail, abandons the
   * work in progress. Requesting a chunk already decoded at that detail returns true
   * without doing anything.
   *
   * `budgetMilliseconds` is advisory: at least one batch of pages is always decoded, so a
   * budget of zero still makes progress.
   *
   * Choose the budget so the work finishes before playback arrives. A chunk takes roughly
   * 200 ms to decode and covers about a second, so at 30 fps a budget under 7 ms does not
   * finish in time and the boundary drops a frame anyway. 8 ms leaves a margin and still
   * fits in a 33 ms frame alongside evaluating one, which takes about 16 ms.
   *
   * @param chunkIndex          Chunk index, from chunkAt().
   * @param budgetMilliseconds  Time this call may spend.
   * @param detail              How much of the chunk to decode: Full or Base for what
   *                            setTime() will request, Positions for a caller that only
   *                            uses positionsAt(). Decoding less than a later call needs
   *                            makes that call decode the chunk again.
   * @retval true   The chunk is fully decoded; setTime() on it will not block.
   * @retval false  More work remains; call again on the next frame.
   * @throws Error  When @p chunkIndex is out of range, or on malformed or unauthenticated
   *                chunk data.
   */
  bool prepare(size_t chunkIndex, double budgetMilliseconds, Detail detail = Detail::Full);

  /**
   * Legacy overload of prepare(size_t, double, Detail). Retained for source compatibility
   * with existing code.
   *
   * @param chunkIndex                 Chunk index, from chunkAt().
   * @param budgetMilliseconds         Time this call may spend.
   * @param includeSphericalHarmonics  True for Detail::Full, false for Detail::Base.
   * @return As prepare(size_t, double, Detail).
   */
  bool prepare(size_t chunkIndex, double budgetMilliseconds, bool includeSphericalHarmonics) {
    return prepare(chunkIndex, budgetMilliseconds,
                   includeSphericalHarmonics ? Detail::Full : Detail::Base);
  }

  /** @return Progress of the chunk being prepared, 0 to 1; 0 when none is in progress. */
  double preparedFraction() const;

  /** @return The time last requested, after clamping. */
  double time() const;
  /** @return The instant last decoded. Empty until the first setTime(). */
  const Frame &frame() const;

  ///@}

  /** @name Cache */
  ///@{

  /**
   * Sets how many decoded chunks to keep on either side of the one being played. Applied
   * on the next setTime(); it never evicts by itself, so tightening it while paused takes
   * effect when playback resumes.
   *
   * @param policy  The new policy.
   */
  void setCachePolicy(const CachePolicy &policy);
  /** @return The current cache policy. */
  const CachePolicy &cachePolicy() const;

  /**
   * Lists the pages of a chunk from its directory, in stored order.
   *
   * Reads the chunk's bytes to reach the directory (through the Source when streaming)
   * but decodes none of them, and does not change what is cached.
   *
   * @param chunkIndex  Chunk index.
   * @throws Error  When @p chunkIndex is out of range, or on a malformed or
   *                unauthenticated directory.
   */
  std::vector<PageInfo> pages(size_t chunkIndex) const;

  /**
   * @param index  Chunk index.
   * @return True when the chunk is currently decoded, at any level.
   */
  bool isChunkCached(size_t index) const;
  /**
   * @param index   Chunk index.
   * @param detail  Detail level required.
   * @return True when the chunk is held with at least @p detail, which decides whether a
   *         call that needs that much will decode. A chunk prepared for positions is
   *         cached, but setTime() on it still decodes, and a streaming reader has to
   *         supply its bytes again.
   */
  bool isChunkCached(size_t index, Detail detail) const;
  /** @return Number of decoded chunks held. */
  size_t cachedChunkCount() const;
  /** @return Approximate memory held by the decoded chunks, in bytes. */
  uint64_t cachedBytes() const;

  /**
   * Drops every decoded chunk, any preparation in progress and the last frame. Intended
   * for a player that has seeked away and wants the memory back.
   */
  void releaseCache();

  ///@}

  /** @name Embedded payloads
   *  A capture can carry an audio track, a thumbnail, two independent JSON blocks and, for
   *  a still (.pgs), a proxy mesh. Each getter fetches the bytes and checks them against
   *  the signed table before returning them, so the result is as authentic as the frames;
   *  a mismatch throws Error(InvalidCapture).
   */
  ///@{

  /** Audio track format. The container stores the track as delivered and never transcodes it. */
  enum class AudioFormat { None = 0, Mp3 = 1, Aac = 2, Opus = 3, Wav = 4 };
  /** Thumbnail image format. */
  enum class ImageFormat { None = 0, Png = 1, Jpeg = 2, Webp = 3 };

  /** @return True when the capture carries an audio track. */
  bool hasAudio() const;
  /** @return The audio format, or AudioFormat::None. */
  AudioFormat audioFormat() const;
  /** @return The audio track as delivered, or empty when the capture carries none. */
  std::vector<uint8_t> audio() const;

  /** @return True when the capture carries a thumbnail. */
  bool hasThumbnail() const;
  /** @return The thumbnail format, or ImageFormat::None. */
  ImageFormat thumbnailFormat() const;
  /** @return The thumbnail image bytes, or empty when the capture carries none. */
  std::vector<uint8_t> thumbnail() const;

  /** @return True when the capture carries the first JSON block. */
  bool hasMetadataJson() const;
  /** @return The free-form JSON block as UTF-8, or empty when there is none. */
  std::string metadataJson() const;

  /** @return True when the capture carries the second JSON block. */
  bool hasMetadataJson2() const;
  /**
   * @return The second JSON block as UTF-8, or empty when there is none. There are two
   *         blocks because one belongs to whoever produced the capture and the other to
   *         whoever uses it, and neither should have to parse the other.
   */
  std::string metadataJson2() const;

  /**
   * @return True when the capture carries a proxy mesh. A still (.pgs) may carry a mesh
   *         of its subject: one glTF 2.0 binary (.glb), in the capture's own space and
   *         units, for what splats do poorly in an engine (casting shadows, collision,
   *         picking) and, with its textures, as a stand-in where splats are not wanted.
   */
  bool hasProxyMesh() const;
  /** @return The proxy mesh (.glb bytes), or empty when there is none. */
  std::vector<uint8_t> proxyMesh() const;

  /**
   * Identifies an embedded payload for locate(). Needed only by a reader that fetches
   * ranges itself instead of letting the getters above read through its Source; mainly a
   * browser, which cannot answer a synchronous read.
   */
  enum class Payload { Audio, Thumbnail, MetadataJson, MetadataJson2, ProxyMesh };
  /** Location of a payload in the file. */
  struct Location {
    uint64_t offset = 0, size = 0; ///< Offset and size in bytes; both 0 when absent.
  };
  /**
   * @param payload  The payload to locate.
   * @return Where the payload sits in the file; offset and size 0 when it is absent.
   */
  Location locate(Payload payload) const;

  ///@}

private:
  Capture();
  size_t selectChunk(double seconds, uint32_t mask);
  bool hasEntry(uint32_t type) const;
  uint32_t extraFormat(uint32_t type) const;
  uint64_t extraOffset(uint32_t type) const;
  uint64_t extraSize(uint32_t type) const;
  std::vector<uint8_t> extra(uint32_t type) const;
  struct State;
  std::unique_ptr<State> state;
};

} // namespace vgsdec
#endif
