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

// Writing VFGS captures (.vgs) from a MINT capture.
//
// One object, filled in with setters and then run:
//
//     vgsenc::Encoder encoder;
//     encoder.setInputFile("boxing.mint");
//     encoder.setCoding(vgsenc::Coding::Compressed);
//     encoder.setSphericalHarmonicDegree(2);
//     encoder.setAuthor("SMN|The4DSCanner");
//     encoder.setProgressCallback([](int percent, const char *stage) {
//       printf("%3d%% %s\n", percent, stage);
//       return true;                       // false cancels the encode
//     });
//     if (!encoder.write("boxing.vgs"))
//       fprintf(stderr, "%s\n", encoder.lastError().c_str());
//
// There is no setter for the identifier: it is derived from the metadata and the
// contents when the file is written, so the same take always names itself the same way
// and two different takes never collide. Read it back with uuid() afterwards.
//
// Nothing here throws. Every call that can fail returns false and leaves a description
// in lastError(), which is also what makes the flat C interface in vgsencoder_c.h a
// wrapper rather than a translation.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace vgsenc {

/**
 * How the attribute pages are stored: entropy coded, or as they are (quicker to read, more
 * bytes). Both are .vgs; readers learn which from the header.
 */
enum class Coding { Compressed, Uncompressed };

/**
 * What the pages hold: the source's own values, or a lossy refit of them (rigid bones and
 * slow per-splat curves, FORMAT.md "Encoding 3") at about 40% of the size, which also
 * decodes faster. Independent of Coding; readers learn which from the header.
 */
enum class Quality { Lossless, Lossy };

/** What an audio track is, since the container stores it as delivered. */
enum class AudioFormat { Mp3 = 1, Aac = 2, Opus = 3, Wav = 4 };

/**
 * How a player should run the capture unless its user chooses otherwise: once, holding
 * the last frame; over and over; or there and back. Loop unless set.
 */
enum class PlaybackMode { Once = 0, Loop = 1, PingPong = 2 };

/**
 * How the performer moved while captured. Reserved: nothing reads it yet, and captures
 * are written InPlace unless set. A walking capture stays where it was captured, and its
 * moving speed says how fast a player should carry it along.
 */
enum class MotionType { InPlace = 0, Walking = 1 };
/**
 * How the splats are meant to be drawn, as bits. AntialiasedSplats: trained with
 * anti-aliasing, so a renderer lowers a sub-pixel splat's opacity as it widens it.
 */
enum RenderHint : uint32_t { AntialiasedSplats = 1 };

/** What a thumbnail is. */
enum class ImageFormat { Png = 1, Jpeg = 2, Webp = 3 };

/**
 * Reports progress and can stop the work. Return false to cancel: the encoder then
 * fails with "cancelled" and writes nothing. `stage` is a short description of what is
 * happening, for a status line.
 */
using ProgressFn = std::function<bool(int percent, const char *stage)>;

class Encoder {
public:
  Encoder();
  ~Encoder();
  Encoder(Encoder &&) noexcept;
  Encoder &operator=(Encoder &&) noexcept;

  // ---- input ------------------------------------------------------------------

  /** The MINT capture to convert. Read when the encode runs, not here. */
  bool setInputFile(const std::string &path);
  /** The same, from memory. The bytes are borrowed and must outlive the encode. */
  void setInputMemory(const uint8_t *data, size_t size);

  // ---- what to write ----------------------------------------------------------

  void setCoding(Coding);
  /** Lossless unless set. */
  void setQuality(Quality);
  /** Experimental entropy search for smaller lossless pages. Slower to encode;
   *  does not optimize decode time and may choose larger tables. Compatible stream
   *  syntax. Off by default; Standard is recommended for normal exports. */
  void setEntropySearch(bool enabled);
  /**
   * Highest spherical harmonic degree to keep, 0 to 3. The source carries 3; writing
   * less drops whole planes of coefficients, which is where about a third of the file
   * lives. Values above 3 are clamped.
   */
  void setSphericalHarmonicDegree(uint32_t degree);
  /** Where this capture begins on an external timeline, for syncing with other media. */
  void setStartTick(uint64_t);
  /** How players should run it by default. Loop unless set. */
  void setPlaybackMode(PlaybackMode);
  /** Reserved: how the performer moved while captured. InPlace unless set. */
  void setMotionType(MotionType);
  /** Reserved: how fast a walking capture moves, in its own units per second. 0 unless set. */
  void setMovingSpeed(float);
  /** How the splats are meant to be drawn: RenderHint bits. 0 unless set. */
  void setRenderHints(uint32_t);
  /** Target rows per page, rounded to complete coding blocks. Default 65536;
   *  accepted range 1024 to 1048576. */
  void setPageRows(uint32_t);
  /** Experimental split of temporal SH into complete sample blocks near pageRows.
   *  Smaller tasks can improve scheduling but do not guarantee faster full decode
   *  or lower memory use. Off by default; decoded values and syntax are unchanged. */
  void setTemporalShPageSplit(bool enabled);
  /** Store each group's splats in spatial (Morton) order, which makes the file about
   *  2% smaller. On by default; readers get the same splats in another order. */
  void setSpatialOrder(bool enabled);
  /** Lossy, off by default (0): each splat keeps the lowest spherical harmonic degree
   *  whose dropped bands stay within this RMS of what it had, and the dropped
   *  coefficients are pointed at the book entries nearest zero. Every reader decodes the
   *  result unchanged; the file is smaller. */
  void setShPruneTolerance(float tolerance);
  /** Chunk workers: 0 selects up to eight hardware threads (default), 1 is
   *  serial, 2..64 sets a limit. Callbacks still run on the calling thread. */
  void setChunkThreads(uint32_t threads);
  /** Estimated concurrent chunk working set, default 8 GiB. One oversized chunk
   *  runs alone. Does not include retained source/output or all allocator overhead. */
  void setChunkMemoryBudget(uint64_t bytes);

  // ---- metadata ---------------------------------------------------------------
  //
  // All strings are UTF-8 and at most 1024 bytes. The identifier is not here: see uuid().

  /** The catalogue identifier, yours to choose. Defaults to the input file's name. */
  void setId(std::string);
  /** Defaults to the input file's name. */
  void setTitle(std::string);
  void setAuthor(std::string);
  void setProjectName(std::string);
  void setTakeName(std::string);
  void setCaptureStudio(std::string);
  void setCopyright(std::string);
  void setSoftwareName(std::string);
  void setSoftwareVersion(std::string);
  /** At most 64 tags. */
  void addTag(std::string);
  void clearTags();

  // ---- optional payloads ------------------------------------------------------

  /** A sound track stored as delivered: nothing is transcoded or re-timed. */
  bool setAudioFile(const std::string &path);
  void setAudio(const uint8_t *data, size_t size, AudioFormat);
  bool setThumbnailFile(const std::string &path);
  void setThumbnail(const uint8_t *data, size_t size, ImageFormat);
  /** Free-form JSON, for whatever the standard fields do not describe. */
  bool setMetadataJson(const std::string &utf8Json);
  /** A second block, kept apart: one belongs to whoever produced the capture, the
   *  other to whoever uses it, and neither has to parse the other's. */
  bool setMetadataJson2(const std::string &utf8Json);

  // ---- running it -------------------------------------------------------------

  void setProgressCallback(ProgressFn);
  /**
   * Asks a running encode to stop. Safe to call from another thread; the encode ends
   * at its next progress point and reports "cancelled".
   */
  void cancel();

  /** Encodes and writes to `path`. Writes to a temporary and renames, so an interrupted
   *  run cannot leave a half written file where a capture should be. */
  bool write(const std::string &path);
  /** Encodes into memory instead. */
  bool encode(std::vector<uint8_t> &out);

  // ---- afterwards -------------------------------------------------------------

  /** The derived identifier of the capture just written, 16 bytes. */
  const std::array<uint8_t, 16> &uuid() const;
  /** The same as 8-4-4-4-12 hexadecimal. */
  std::string uuidText() const;
  /** Bytes written by the last successful run. */
  uint64_t outputSize() const;
  /** Why the last call returned false. Empty after a successful one. */
  const std::string &lastError() const;

  /** The format version this build writes. */
  static uint32_t formatVersion();

private:
  struct State;
  std::unique_ptr<State> state;
};

} // namespace vgsenc
#endif
