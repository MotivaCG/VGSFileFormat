// SPDX-License-Identifier: LicenseRef-VGS-Encoder-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See ../../LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#ifndef VGSENCODER_H
#define VGSENCODER_H

/**
 * @file vgsencoder.h
 * @brief C++ API for writing VFGS captures (.vgs) from a MINT capture.
 *
 * A single Encoder object is configured with setters and then run:
 *
 * @code
 * vgsenc::Encoder encoder;
 * encoder.setInputFile("boxing.mint");
 * encoder.setCoding(vgsenc::Coding::Compressed);
 * encoder.setSphericalHarmonicDegree(2);
 * encoder.setAuthor("SMN|The4DSCanner");
 * encoder.setProgressCallback([](int percent, const char *stage) {
 *   printf("%3d%% %s\n", percent, stage);
 *   return true;                       // false cancels the encode
 * });
 * if (!encoder.write("boxing.vgs"))
 *   fprintf(stderr, "%s\n", encoder.lastError().c_str());
 * @endcode
 *
 * The identifier has no setter: it is derived from the metadata and the contents when the
 * file is written, so the same take always produces the same identifier and two different
 * takes never collide. Read it with Encoder::uuid() after a successful run.
 *
 * No function throws. Every call that can fail returns false and stores a description in
 * Encoder::lastError(), which also allows the C interface in vgsencoder_c.h to be a thin
 * wrapper.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vgsenc {

/**
 * Page storage: entropy coded, or stored as is (faster to read, larger). Both produce a
 * .vgs; readers learn which from the header.
 */
enum class Coding { Compressed, Uncompressed };

/**
 * Page contents: the source values, or a lossy refit of them (rigid bones and slow
 * per-splat curves; FORMAT.md, "Encoding 3") at about 40% of the size, which also decodes
 * faster. Independent of Coding; readers learn which from the header.
 */
enum class Quality { Lossless, Lossy };

/** Audio track format. The container stores the track as delivered. */
enum class AudioFormat { Mp3 = 1, Aac = 2, Opus = 3, Wav = 4 };

/**
 * Default playback behaviour a player uses unless its user chooses otherwise: play once
 * and hold the last frame, loop, or play forward and backward. Loop unless set.
 */
enum class PlaybackMode { Once = 0, Loop = 1, PingPong = 2 };

/**
 * How the performer moved while captured. Reserved: no reader uses it yet, and captures
 * are written InPlace unless set. A walking capture stays where it was captured, and its
 * moving speed gives the speed at which a player should carry it along.
 */
enum class MotionType { InPlace = 0, Walking = 1 };
/**
 * Rendering hints, as bits. AntialiasedSplats: trained with anti-aliasing, so a renderer
 * lowers a sub-pixel splat's opacity as it widens it.
 */
enum RenderHint : uint32_t { AntialiasedSplats = 1 };

/** Thumbnail image format. */
enum class ImageFormat { Png = 1, Jpeg = 2, Webp = 3 };

/**
 * Progress callback, called on the thread running the encode.
 *
 * `percent` runs from 0 to 100; `stage` is a short description of the current step, for a
 * status line. Return false to cancel: the encode then fails with "cancelled" and writes
 * nothing.
 */
using ProgressFn = std::function<bool(int percent, const char *stage)>;

/**
 * Converts a MINT capture into a VFGS file.
 *
 * Configure with the setters, then call write() or encode(). Use an instance from one
 * thread at a time; only cancel() may be called from another thread. Movable, not
 * copyable.
 */
class Encoder {
public:
  /** Creates an encoder with default settings and no input. */
  Encoder();
  ~Encoder();
  /**
   * Moves an encoder.
   *
   * @param other  Encoder to move from; it may then only be destroyed or assigned to.
   */
  Encoder(Encoder &&other) noexcept;
  /**
   * Moves an encoder.
   *
   * @param other  Encoder to move from; it may then only be destroyed or assigned to.
   * @return This encoder.
   */
  Encoder &operator=(Encoder &&other) noexcept;

  /** @name Input */
  ///@{

  /**
   * Sets the MINT capture to convert. The file is only checked for readability here; it
   * is read when the encode runs. Replaces any input set with setInputMemory().
   *
   * @param path  File path.
   * @return False when the file cannot be opened; see lastError().
   */
  bool setInputFile(const std::string &path);
  /**
   * Sets the MINT capture to convert from memory. Replaces any input file.
   *
   * @param data  The .mint bytes. Borrowed; must outlive the encode.
   * @param size  Size of @p data in bytes.
   */
  void setInputMemory(const uint8_t *data, size_t size);

  ///@}

  /** @name Output settings */
  ///@{

  /**
   * Sets the page storage. Coding::Compressed unless set.
   *
   * @param coding  Page storage.
   */
  void setCoding(Coding coding);
  /**
   * Sets the page contents. Quality::Lossless unless set.
   *
   * @param quality  Page contents.
   */
  void setQuality(Quality quality);
  /**
   * Enables the experimental entropy search for smaller lossless pages.
   *
   * Slower to encode; does not optimise decode time and may choose larger tables. The
   * stream syntax stays compatible. Disabled by default; the standard search is
   * recommended for normal exports.
   *
   * @param enabled  True to enable.
   */
  void setEntropySearch(bool enabled);
  /**
   * Sets the highest spherical harmonic degree to keep.
   *
   * The source carries degree 3; writing less drops whole planes of coefficients, which
   * account for about a third of the file.
   *
   * @param degree  0 to 3; higher values are clamped to 3.
   */
  void setSphericalHarmonicDegree(uint32_t degree);
  /**
   * Sets where this capture begins on an external timeline, for synchronisation with
   * other media.
   *
   * @param tick  Start, in ticks.
   */
  void setStartTick(uint64_t tick);
  /**
   * Sets the default playback behaviour. PlaybackMode::Loop unless set.
   *
   * @param mode  Default playback behaviour.
   */
  void setPlaybackMode(PlaybackMode mode);
  /**
   * Reserved: sets how the performer moved while captured. MotionType::InPlace unless set.
   *
   * @param type  How the performer moved.
   */
  void setMotionType(MotionType type);
  /**
   * Reserved: sets the speed of a walking capture. 0 unless set.
   *
   * @param speed  Speed, in the capture's own units per second.
   */
  void setMovingSpeed(float speed);
  /**
   * Sets the rendering hints, as RenderHint bits. 0 unless set.
   *
   * @param hints  RenderHint bits.
   */
  void setRenderHints(uint32_t hints);
  /**
   * Sets the target rows per page, rounded to complete coding blocks. Default 65536;
   * accepted range 1024 to 1048576. A value outside the range makes the encode fail.
   *
   * @param rows  Target rows per page.
   */
  void setPageRows(uint32_t rows);
  /**
   * Enables the experimental split of temporal SH into complete sample blocks near the
   * page row target.
   *
   * Smaller tasks can improve scheduling but do not guarantee faster full decoding or
   * lower memory use. Disabled by default; decoded values and syntax are unchanged.
   *
   * @param enabled  True to enable.
   */
  void setTemporalShPageSplit(bool enabled);
  /**
   * Stores each group's splats in spatial (Morton) order, which makes the file about 2%
   * smaller. Enabled by default; readers get the same splats in a different order.
   *
   * @param enabled  False to keep the source order.
   */
  void setSpatialOrder(bool enabled);
  /**
   * Sets the lossy SH pruning tolerance; disabled by default (0).
   *
   * Each splat keeps the lowest spherical harmonic degree whose dropped bands stay within
   * this RMS of the original, and the dropped coefficients point at the codebook entries
   * nearest zero. Every reader decodes the result unchanged; the file is smaller.
   *
   * @param tolerance  RMS tolerance; negative values are treated as 0.
   */
  void setShPruneTolerance(float tolerance);
  /**
   * Sets the number of chunk workers. Callbacks still run on the calling thread.
   *
   * @param threads  0 selects up to eight hardware threads (default), 1 is serial, 2 to 64
   *                 sets a limit. A value above 64 makes the encode fail.
   */
  void setChunkThreads(uint32_t threads);
  /**
   * Sets the estimated concurrent chunk working set; default 8 GiB. An oversized chunk
   * runs alone. Retained source and output data and part of the allocator overhead are not
   * included.
   *
   * @param bytes  Budget in bytes.
   */
  void setChunkMemoryBudget(uint64_t bytes);

  ///@}

  /** @name Metadata
   *  All strings are UTF-8 and at most 1024 bytes; a longer string makes the encode fail.
   *  The identifier is not set here: see uuid().
   */
  ///@{

  /**
   * Sets the catalogue identifier, chosen by the caller. Defaults to the input file's name
   * without directory or extension ("capture" for input from memory).
   *
   * @param id  Catalogue identifier, UTF-8.
   */
  void setId(std::string id);
  /**
   * Sets the title. Defaults to the input file's name, as for setId().
   *
   * @param title  Title, UTF-8.
   */
  void setTitle(std::string title);
  /**
   * Sets the author.
   *
   * @param author  Author, UTF-8.
   */
  void setAuthor(std::string author);
  /**
   * Sets the project name.
   *
   * @param projectName  Project name, UTF-8.
   */
  void setProjectName(std::string projectName);
  /**
   * Sets the take name.
   *
   * @param takeName  Take name, UTF-8.
   */
  void setTakeName(std::string takeName);
  /**
   * Sets the capture studio.
   *
   * @param captureStudio  Capture studio, UTF-8.
   */
  void setCaptureStudio(std::string captureStudio);
  /**
   * Sets the copyright notice.
   *
   * @param copyright  Copyright notice, UTF-8.
   */
  void setCopyright(std::string copyright);
  /**
   * Sets the authoring software name.
   *
   * @param softwareName  Authoring software name, UTF-8.
   */
  void setSoftwareName(std::string softwareName);
  /**
   * Sets the authoring software version.
   *
   * @param softwareVersion  Authoring software version, UTF-8.
   */
  void setSoftwareVersion(std::string softwareVersion);
  /**
   * Adds a tag. At most 64 tags; more make the encode fail.
   *
   * @param tag  Tag, UTF-8.
   */
  void addTag(std::string tag);
  /** Removes every tag. */
  void clearTags();

  ///@}

  /** @name Optional payloads */
  ///@{

  /**
   * Adds an audio track read from a file, stored as delivered: nothing is transcoded or
   * re-timed. The format is taken from the extension: .mp3, .aac, .m4a, .opus or .wav.
   *
   * @param path  File path.
   * @return False when the extension is not recognised or the file cannot be read; see
   *         lastError().
   */
  bool setAudioFile(const std::string &path);
  /**
   * Adds an audio track from memory, stored as delivered. The bytes are copied.
   *
   * @param data    Audio bytes.
   * @param size    Size of @p data in bytes.
   * @param format  Audio format.
   */
  void setAudio(const uint8_t *data, size_t size, AudioFormat format);
  /**
   * Adds a thumbnail read from a file. The format is taken from the extension: .png, .jpg,
   * .jpeg or .webp.
   *
   * @param path  File path.
   * @return False when the extension is not recognised or the file cannot be read; see
   *         lastError().
   */
  bool setThumbnailFile(const std::string &path);
  /**
   * Adds a thumbnail from memory. The bytes are copied.
   *
   * @param data    Image bytes.
   * @param size    Size of @p data in bytes.
   * @param format  Image format.
   */
  void setThumbnail(const uint8_t *data, size_t size, ImageFormat format);
  /**
   * Adds a free-form JSON block, for information the standard fields do not describe.
   *
   * @param utf8Json  JSON text, UTF-8.
   * @return True when the block was accepted.
   */
  bool setMetadataJson(const std::string &utf8Json);
  /**
   * Adds a second JSON block, kept separate from the first: one belongs to whoever
   * produced the capture, the other to whoever uses it, and neither has to parse the
   * other.
   *
   * @param utf8Json  JSON text, UTF-8.
   * @return True when the block was accepted.
   */
  bool setMetadataJson2(const std::string &utf8Json);

  ///@}

  /** @name Running */
  ///@{

  /**
   * Sets the progress callback. See ProgressFn.
   *
   * @param callback  Progress callback; an empty function removes it.
   */
  void setProgressCallback(ProgressFn callback);
  /**
   * Requests that a running encode stop. Safe to call from another thread; the encode
   * ends at its next progress point and reports "cancelled". A call made before an encode
   * starts has no effect on it.
   */
  void cancel();

  /**
   * Encodes and writes the capture to `path`.
   *
   * The file is written to a temporary (`path` + ".part") and renamed, so an interrupted
   * run cannot leave a partially written file at the destination.
   *
   * @param path  Destination path.
   * @return False on failure or cancellation; see lastError().
   */
  bool write(const std::string &path);
  /**
   * Encodes into memory.
   *
   * @param[out] out  Receives the file; cleared on failure.
   * @return False on failure or cancellation; see lastError().
   */
  bool encode(std::vector<uint8_t> &out);

  ///@}

  /** @name Results */
  ///@{

  /**
   * @return The derived identifier of the last encoded capture, 16 bytes; all zero when no
   *         encode has run or the last one failed.
   */
  const std::array<uint8_t, 16> &uuid() const;
  /** @return The identifier as 8-4-4-4-12 lowercase hexadecimal. */
  std::string uuidText() const;
  /** @return Size in bytes of the last encoded capture; 0 when the last encode failed. */
  uint64_t outputSize() const;
  /**
   * @return Description of the most recent failure. Cleared when encode(), write() or
   *         setInputFile() succeeds.
   */
  const std::string &lastError() const;

  /** @return The format version this build writes. */
  static uint32_t formatVersion();

  ///@}

private:
  struct State;
  std::unique_ptr<State> state;
};

} // namespace vgsenc
#endif
