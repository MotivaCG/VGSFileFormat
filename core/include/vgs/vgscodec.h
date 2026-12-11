#ifndef VGS_CODEC_H
#define VGS_CODEC_H

/**
 * @file vgscodec.h
 * @brief VFGS container (.vgs, .pgs): constants, header structures, encoding and
 *        authenticated reading.
 *
 * This is the format layer shared by the encoder, the decoder and the authoring tools.
 * Errors are reported by throwing vgs::Error. The library holds no private key; signing
 * is supplied by the caller through Signer.
 */

#include "mgscodec.h"
#include "vgscrypto.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>

namespace vgs {
/** Owning byte buffer. */
using Bytes = mgs::Bytes;
/** Exception thrown on malformed input, failed authentication or failed encoding. */
using Error = mgs::Error;
/** Numerical descriptor of one logical array. */
using Spec = mgs::AttributeSpec;
/** File magic, "VFGS" in little-endian byte order. */
constexpr uint32_t Magic = 0x53474656;
/**
 * Container version written and read by this build.
 *
 * Version 5 selects FSE, Pcodec or raw storage independently per attribute. The signed
 * layout stays 256 bytes; files of other versions are rejected.
 */
constexpr uint32_t Version = 5;
/** Size of the fixed header, in bytes. */
constexpr uint32_t FixedHeaderSize = 256;
/**
 * Bytes at the end of the fixed header reserved for later fields. Written as zero; a
 * reader rejects any other value rather than guess what a newer writer meant.
 */
constexpr uint32_t ReservedHeaderBytes = 64;
/**
 * Default playback behaviour intended by the capture's author: play once and hold the
 * last frame, loop, or play forward and backward. Carried in the fixed header, so every
 * player starts a capture the same way from the first bytes it reads; a player may offer
 * an override.
 */
enum class PlaybackMode : uint32_t { Once = 0, Loop = 1, PingPong = 2 };
/** Highest valid PlaybackMode value. */
constexpr uint32_t MaxPlaybackMode = 2;
/**
 * How the performer moved while captured: in place, or walking. A walking capture stays
 * where it was captured, and Header::movingSpeed gives the speed at which a player should
 * carry it along. More values may be added; a reader rejects a value it does not know.
 */
enum class MotionType : uint32_t { InPlace = 0, Walking = 1 };
/** Highest valid MotionType value. */
constexpr uint32_t MaxMotionType = 1;
/**
 * Rendering hints, as bits a renderer honours where it can. They change how a capture
 * looks, never what it holds, so a reader ignores unknown bits rather than rejecting the
 * capture.
 */
enum RenderHint : uint32_t {
  /**
   * Trained with anti-aliasing (Mip-Splatting's screen-space filter). A renderer that
   * widens a sub-pixel splat to a pixel lowers its opacity by the same factor; otherwise
   * the needle-shaped splats such training produces appear as solid lines.
   */
  AntialiasedSplats = 1,
};
/**
 * Size of the signature block, in bytes: algorithm, key ID, length, reserved, then the
 * signature. The block immediately follows the signed region, so [0, signedSize) is the
 * signed data and [signedSize, signedSize + SignatureBlockSize) is the signature; the two
 * never overlap.
 */
constexpr uint32_t SignatureBlockSize = 80;
/** Signature algorithms. */
enum SignatureAlgorithm : uint32_t { Ed25519Signature = 1 };

/**
 * @name Metadata limits
 * Strings are UTF-8, each at most MaxMetadataString bytes; the whole block is bounded by
 * MaxMetadataSize so that a malformed file cannot request an unreasonable allocation.
 * @{
 */
constexpr uint32_t MaxMetadataString = 1024;  ///< Maximum length of one string, in bytes.
constexpr uint32_t MaxMetadataTags = 64;      ///< Maximum number of tags.
constexpr uint32_t MaxMetadataSize = 64 * 1024; ///< Maximum size of the metadata block, in bytes.
/** @} */
/**
 * Descriptive metadata of a capture.
 *
 * Stored in the header rather than in an extra, so it is covered by the signature and
 * arrives with the first range request: a catalogue can read provenance without fetching
 * any splat data. Limits are given by MaxMetadataString and MaxMetadataTags.
 */
struct Metadata {
  /**
   * Identifier, 16 raw bytes rather than text, so it carries no formatting convention.
   * Derived when a capture is written, so it identifies that export exactly.
   */
  std::array<uint8_t, 16> uuid{};
  /**
   * Catalogue identifier, set by whoever files the capture rather than derived from it.
   * Free text, since it belongs to a system outside this format.
   */
  std::string id;
  /** Descriptive fields, UTF-8. */
  std::string title, author, projectName, takeName, captureStudio, copyright,
      softwareName, softwareVersion;
  std::vector<std::string> tags; ///< Free-form tags, UTF-8.
};

/**
 * Signature over the signed region. keyId names the key, so that several keys can be
 * trusted at once and one can be retired without a format change; algorithm is stored
 * for the same reason.
 */
struct SignatureInfo {
  uint32_t algorithm = 0, keyId = 0; ///< SignatureAlgorithm value and key identifier.
  Signature signature{};             ///< Signature bytes.
};

/**
 * Types of optional payloads (extras) addressed by the header.
 *
 * Extras sit between the header and the first chunk, so a player skips them with one
 * range request and a thumbnail reader fetches only its own bytes. A file without extras
 * pays nothing for them. Readers ignore unknown types rather than rejecting them.
 */
enum ExtraType : uint32_t {
  MetadataExtra = 1,   ///< Format 1: one UTF-8 JSON object.
  ThumbnailExtra = 2,  ///< Format 1 PNG, 2 JPEG, 3 WebP.
  /**
   * The capture's own audio, so a clip travels as one file rather than as a capture plus
   * a separate audio track. Format 1 MP3, 2 AAC, 3 Opus, 4 WAV.
   */
  AudioExtra = 3,
  /**
   * A second metadata object, kept separate from the first: one belongs to whoever
   * produced the capture, the other to whoever uses it, and neither has to parse or
   * preserve the other. Format 1: one UTF-8 JSON object.
   */
  MetadataExtra2 = 4,
  /**
   * Static captures only (.pgs, one frame; FORMAT.md, "Static captures"): a simplified
   * closed surface of the subject, in the capture's space, for shadows, collision and
   * picking, with its material when it has one. Written by the PGS Editor; read by vgsdec
   * (Capture::proxyMesh). Format 1: glTF 2.0 binary (.glb).
   */
  ProxyMeshExtra = 5,
  VendorExtraBase = 0x8000 ///< First type reserved for vendor extras.
};
/** Format of a ProxyMeshExtra. */
enum MeshFormat : uint32_t { Glb = 1 };
/** Format of a MetadataExtra or MetadataExtra2. */
enum MetadataFormat : uint32_t { JsonUtf8 = 1 };
/** Format of a ThumbnailExtra. */
enum ImageFormat : uint32_t { Png = 1, Jpeg = 2, Webp = 3 };
/** Format of an AudioExtra. */
enum AudioFormat : uint32_t { Mp3 = 1, Aac = 2, Opus = 3, Wav = 4 };
/** Header table entry describing one extra. */
struct Extra {
  uint32_t type = 0, format = 0;  ///< ExtraType and the type-specific format.
  uint64_t offset = 0, size = 0;  ///< Location in the file, in bytes.
  /**
   * Digest of the extra's bytes, which lie outside the signed region. The table entry is
   * signed, so checking this digest when the extra is read extends the signature to a
   * thumbnail or an audio track without fetching either when the file is opened.
   */
  Digest digest{};
};
/** An extra to be written by the encoder. */
struct ExtraInput {
  uint32_t type = 0, format = 0;  ///< ExtraType and the type-specific format.
  Bytes bytes;                    ///< Payload, stored as given.
};

/**
 * Attribute identifiers. The comment of each identifier gives its name as reported by
 * attributeName() and used in FORMAT.md.
 */
enum Attribute : uint32_t {
  ScaleLut = 1,         ///< scale_lut
  ShStaticBook,         ///< sh_static_codebooks
  ShTemporalBook,       ///< sh_temporal_codebooks
  Sh0Trajectories,      ///< sh0_trajectories
  Sh0Lut,               ///< sh0_base_lut
  OpacityTrajectories,  ///< opacity_trajectories
  RotationInitial,      ///< rotation_initial
  RotationDeltaLut,     ///< rotation_delta_lut
  RotationDeltas,       ///< rotation_delta_indices
  PositionTrajectories, ///< position_trajectories
  MeshExtentLut,        ///< mesh_extent_lut
  /**
   * motion_samples: a rigid motion with uniform scale applied to the whole chunk at every
   * sample (translation, rotation and scale as eight f64 per sample). Never optional, so a
   * reader that predates it rejects the capture instead of playing it in place. See
   * vgsframe.h (Motion) and FORMAT.md.
   */
  MotionSamples,
  /**
   * track_parameters. TrackParameters to TrackShPalette are the encoding-3 shared
   * attributes (lossy; FORMAT.md, "Encoding 3"): the chunk's bones, codebooks and
   * quantisation steps. They are rejected in any other encoding, as encoding-0 attributes
   * are rejected in encoding 3.
   */
  TrackParameters = 19,
  BoneRotations,        ///< bone_rotations
  BonePositions,        ///< bone_positions
  TrackScaleBook,       ///< track_scale_book
  TrackColorBook,       ///< track_color_book
  TrackShnBook,         ///< track_shn_book
  TrackShPalette,       ///< track_sh_palette
  ScaleIndices = 32,    ///< scale_indices
  PositionSamples,      ///< position_samples
  ShStaticIndices,      ///< sh_static_indices
  ShTemporalIndices,    ///< sh_temporal_indices
  Lifetimes,            ///< lifetimes
  RotationSamples,      ///< rotation_samples
  Sh0Terms,             ///< sh0_rq_indices
  Sh0Base,              ///< sh0_base_indices
  OpacityTerms,         ///< opacity_rq_indices
  RotationBase,         ///< rotation_base
  RotationTerms,        ///< rotation_rq_indices
  RotationRanks,        ///< rotation_rank_boundaries
  PositionBase,         ///< position_base
  PositionTerms,        ///< position_rq_coefficients
  PositionRanks,        ///< position_rank_boundaries
  /**
   * opacity_scales. Optional: one byte per splat, constant over the chunk, that scales the
   * splat's opacity by 2^(-code/16): 1 at code 0, 2^-15.9 at 255. Written when a capture
   * trained with anti-aliasing is baked for plain renderers: shared opacity tables cannot
   * lower one splat's opacity, so the factor is stored per splat. A reader that predates
   * it skips it and draws the needle-shaped splats it was meant to fade. See FORMAT.md.
   */
  OpacityScales,
  /**
   * normals. Optional: two bytes per splat, constant over the chunk: the splat's outward
   * surface normal in its own frame, for renderers that light splats. The normal rotates
   * with the splat, so one code serves every sample. See encodeNormal() and FORMAT.md.
   */
  Normals,
  /**
   * track_lives. TrackLives to TrackShLabels are the encoding-3 group attributes: one row
   * per track (a source record attached to a bone), then one row per spline coefficient.
   * IDs 64 to 70 belong to the temporal experiment.
   */
  TrackLives = 72,
  TrackBones,           ///< track_bones
  TrackLocals,          ///< track_locals
  TrackRotations,       ///< track_rotations
  TrackScales,          ///< track_scales
  TrackModes,           ///< track_modes
  TrackRotationCoefs,   ///< track_rotation_coefs
  TrackOpacityCoefs,    ///< track_opacity_coefs
  TrackColorCoefs,      ///< track_color_coefs
  TrackShLabels,        ///< track_sh_labels
  /**
   * cluster_ids. Optional, in either encoding, with ClusterBoxes: the cluster of every
   * record of the group, two bytes (low, high). See ClusterBoxes.
   */
  ClusterIds = 82
};
/**
 * cluster_boxes, attribute 26. Optional, in either encoding, shared (group 0), with
 * ClusterIds in every splat group: the chunk's records split into clusters of
 * neighbours, each with the box its live positions stay in over the chunk, so that a
 * renderer can cull, bin and sort a few hundred boxes instead of every splat. Seven words
 * per cluster: its record count, then the f32 bits of minXYZ and maxXYZ; the minimum is
 * above the maximum for a cluster with nothing alive in the chunk. Clusters are numbered
 * across the chunk's groups, so a cluster may take records from several. See FORMAT.md.
 */
constexpr uint32_t ClusterBoxes = 26;
/** Words of one row of ClusterBoxes: record count, then the box's six f32. */
constexpr uint32_t ClusterWords = 7;
/**
 * Tells which encoding an attribute belongs to. Motion samples and normals belong to both.
 *
 * @param id  Attribute identifier.
 * @return True for the encoding-3 track attributes, false for encoding-0 attributes.
 */
inline bool isTrackAttribute(uint32_t id) {
  return (id >= TrackParameters && id <= TrackShPalette) || (id >= TrackLives && id <= TrackShLabels);
}
/**
 * Decodes an OpacityScales code.
 *
 * @param code  Stored code, 0 to 255.
 * @return The opacity factor, 2^(-code/16).
 */
inline float opacityScale(uint8_t code) { return std::exp2(-float(code) / 16.0f); }

/**
 * Orders a splat's local axes by scale index, shortest first (ties go to the lower axis).
 *
 * A normal is stored in this order. Flat splats, which make up most of a capture, then
 * have their normal at the pole, and their codes take a small set of values that the
 * entropy coder stores in a few bits. See encodeNormal().
 *
 * @param[in]  scaleIndices  The splat's three scale indices.
 * @param[out] axes          Axis indices, shortest first.
 */
inline void normalAxes(const uint8_t scaleIndices[3], int axes[3]) {
  axes[0] = 0, axes[1] = 1, axes[2] = 2;
  for (int i = 1; i < 3; ++i)
    for (int j = i; j > 0 && scaleIndices[axes[j]] < scaleIndices[axes[j - 1]]; --j)
      std::swap(axes[j], axes[j - 1]);
}
/**
 * Encodes a normal into the two-byte Normals code.
 *
 * The normal is expressed in the axes given by normalAxes(). Byte 0 is u; byte 1 holds v
 * above the sign of the normal along the shortest axis, in a hemi-octahedral map of that
 * pole's hemisphere. The error is under one degree.
 *
 * @param[in]  local         Normal in the splat's own frame; a zero vector is allowed.
 * @param[in]  scaleIndices  The splat's three scale indices.
 * @param[out] code          The two code bytes.
 */
inline void encodeNormal(const float local[3], const uint8_t scaleIndices[3], uint8_t code[2]) {
  int axes[3];
  normalAxes(scaleIndices, axes);
  const float x = local[axes[1]], y = local[axes[2]], z = local[axes[0]];
  const float sum = std::abs(x) + std::abs(y) + std::abs(z);
  if (!(sum > 0)) { code[0] = 128, code[1] = 64 << 1; return; }
  const float px = x / sum, py = y / sum;
  const auto quantize = [](float value, int top) {
    return uint8_t(std::min(float(top), std::max(0.0f, std::round((value + 1) * 0.5f * float(top)))));
  };
  code[0] = quantize(px + py, 255);
  code[1] = uint8_t(quantize(px - py, 127) << 1 | (z < 0 ? 1 : 0));
}
/**
 * Decodes a two-byte Normals code. Inverse of encodeNormal().
 *
 * @param[in]  code          The two code bytes.
 * @param[in]  scaleIndices  The splat's three scale indices.
 * @param[out] local         Unit normal in the splat's own frame.
 */
inline void decodeNormal(const uint8_t code[2], const uint8_t scaleIndices[3], float local[3]) {
  int axes[3];
  normalAxes(scaleIndices, axes);
  const float u = float(code[0]) / 255.0f * 2 - 1, v = float(code[1] >> 1) / 127.0f * 2 - 1;
  const float px = (u + v) * 0.5f, py = (u - v) * 0.5f;
  float z = std::max(0.0f, 1 - std::abs(px) - std::abs(py));
  if (code[1] & 1) z = -z;
  const float norm = std::max(std::sqrt(px * px + py * py + z * z), 1e-20f);
  local[axes[1]] = px / norm, local[axes[2]] = py / norm, local[axes[0]] = z / norm;
}
/**
 * Encodes an opacity factor as an OpacityScales code. Inverse of opacityScale().
 *
 * @param factor  Opacity factor; values above 1 are treated as 1.
 * @return The nearest code, 0 to 255; 255 for a factor that is not positive.
 */
inline uint8_t opacityScaleCode(float factor) {
  if (!(factor > 0)) return 255;
  const float code = std::round(-16.0f * std::log2(std::min(factor, 1.0f)));
  return uint8_t(std::min(255.0f, std::max(0.0f, code)));
}
/** Storage codec of an attribute's pages. */
enum Codec : uint32_t { Raw=0, Rans=1, Fse=2, PcodecSymbols=3, PcodecNumeric=4, Fse8=5 };
/**
 * Attribute policy flags.
 *
 * OptionalAttribute: a reader that does not know the attribute's ID may skip it, which is
 * how the format grows without breaking deployed readers. Attributes without which a
 * frame cannot be reconstructed are never optional.
 */
enum PolicyFlags : uint32_t { OptionalAttribute = 1 };
/** First attribute ID reserved for vendor attributes. */
constexpr uint32_t VendorAttributeBase = 0x8000;
/** Per-attribute storage policy, one per attribute in Header::policies. */
struct Policy {
  /** Attribute ID, Codec, model index, model family and PolicyFlags. */
  uint32_t attribute = 0, codec = Raw, model = 0, family = 0, flags = 0;
};

/**
 * Layer kinds. Layers are contiguous, independently downloadable parts of every chunk.
 * The layer table names them, so a reader knows what it may skip and what a layer depends
 * on without hard-coding their meanings.
 */
enum LayerKind : uint32_t {
  BaseLayer = 0,        ///< Everything a frame needs at base colour.
  StaticShLayer = 1,    ///< Higher-order SH that does not change within a chunk.
  TemporalShLayer = 2,  ///< Higher-order SH that changes per sample.
  VendorLayerBase = 0x8000 ///< First kind reserved for vendor layers.
};
/** One entry of the layer table. */
struct Layer {
  /** Layer ID, LayerKind, ID of the layer it depends on, and flags. */
  uint32_t id = 0, kind = 0, dependsOn = 0, flags = 0;
};
/** One entry of the chunk table. */
struct ChunkEntry {
  /** First tick, interval count, splat records, and location of the chunk in the file. */
  uint64_t startTick = 0, intervals = 0, splats = 0, offset = 0, size = 0;
  /**
   * Digest of the chunk's own directory, which is stored with the chunk rather than here.
   * It extends the signature to every chunk's page table without downloading any chunk
   * up front.
   */
  Digest directoryDigest{};
  /**
   * Conservative box containing every position in the chunk, minXYZ then maxXYZ, for
   * culling or picking without decoding.
   */
  std::array<float, 6> bounds{};
};
/** Parsed and authenticated container header. */
struct Header {
  /**
   * headerSize ends the tables; signedSize also covers the metadata block and is where the
   * signature block starts. Data begins after the signature block, 16-byte aligned.
   * fileSize is the total file size.
   */
  uint64_t headerSize = 0, signedSize = 0, fileSize = 0;
  /** One tick lasts timeNumerator / timeDenominator seconds. */
  uint32_t timeNumerator = 1, timeDenominator = 30;
  /** Frame count, duration in ticks, largest frame and largest chunk, in splat records. */
  uint64_t frameCount = 0, durationTicks = 0, maxSplatsPerFrame = 0,
           maxChunkSplatRecords = 0;
  /** Start of the capture on its own timeline, in ticks, for synchronisation with other media. */
  uint64_t startTick = 0;
  /**
   * Creation time in milliseconds since the Unix epoch, UTC. Inside the signed region, so
   * it is the capture's own statement rather than a filesystem timestamp that a copy would
   * lose. Also an input to the identifier, which distinguishes two exports of one take.
   */
  uint64_t createdMillis = 0;
  PlaybackMode playbackMode = PlaybackMode::Loop; ///< Default playback behaviour.
  MotionType motionType = MotionType::InPlace;    ///< How the performer moved.
  /** Speed of a walking capture, in capture units per second; 0 for one that stays in place. */
  float movingSpeed = 0;
  /** RenderHint bits; 0 draws the capture as plain 3D Gaussian splats. */
  uint32_t renderHints = 0;
  std::array<double, 6> bounds{}; ///< Box over every frame: minXYZ then maxXYZ.
  /**
   * shDegree is 0 to 3; 0 means base colour only, with no higher-order SH layers. shBasis
   * and coordinates identify the SH basis and coordinate convention (FORMAT.md). pageRows
   * is the target rows per page, 1024 to 1048576.
   */
  uint32_t shDegree = 3, shBasis = 1, coordinates = 1, pageRows = 65536;
  /**
   * How the attribute data is constructed: 0 for the lossless scheme, 3 for the lossy
   * bones-and-tracks scheme (FORMAT.md, "Encoding 3"). Kept separate from the
   * per-attribute codec because a different value means the arrays themselves are formed
   * differently, so a reader that does not know a value must reject the file rather than
   * misread it.
   */
  uint32_t encoding = 0;
  std::vector<Policy> policies;  ///< One storage policy per attribute.
  std::vector<Layer> layers;     ///< Layer table.
  std::vector<Extra> extras;     ///< Optional payloads.
  std::vector<ChunkEntry> chunks; ///< Chunk table.
  Metadata metadata;             ///< Descriptive metadata.
  SignatureInfo signature;       ///< Signature over [0, signedSize).
};
/** A group of splats within a chunk, as stored in the chunk directory. */
struct Group {
  /** type: 0 dictionary, 1 splats. flags: bit 0 direct position, bit 1 direct rotation. */
  uint32_t type = 0,
           flags =
               0;
  uint64_t splats = 0, intervals = 0, meshSamples = 0; ///< Splat records, intervals and mesh samples.
  /** Shared table entry counts: static SH, temporal SH, SH0, opacity, rotation, position. */
  std::array<uint64_t, 6>
      counts{};
  /** Ranges the group's position and trajectory values are reconstructed against. */
  double positionMin = 0, positionMax = 0, trajectoryMin = 0, trajectoryMax = 0;
};
/** One page of a chunk directory. */
struct Page {
  uint32_t attribute = 0, group = 0, layer = 0; ///< Attribute ID, group index and layer ID.
  /**
   * First row of the page within the attribute, total rows of the attribute, location of
   * the stored bytes within the chunk, stored size and decoded size, in bytes.
   */
  uint64_t firstRow = 0, totalRows = 0, offset = 0, size = 0, decodedSize = 0;
  uint32_t crc = 0; ///< CRC-32 of the stored bytes.
  Spec spec;        ///< Numerical descriptor of the page.
};
/** A chunk's directory: its groups and pages. */
struct ChunkDirectory {
  uint64_t size = 0;          ///< Size of the directory, in bytes.
  std::vector<Group> groups;  ///< Groups, in stored order.
  std::vector<Page> pages;    ///< Pages, in stored order.
};
/** One decoded page. */
struct DecodedPage {
  Page descriptor;  ///< The page as the directory describes it.
  Bytes bytes;      ///< Decoded bytes.
};
/** The decoded pages of one chunk, with its groups. */
struct DecodedChunk {
  std::vector<Group> groups;       ///< Groups, in stored order.
  std::vector<DecodedPage> pages;  ///< Decoded pages, in stored order.
};
/** Page storage: entropy coding selected per attribute (Auto), or raw pages (None). */
enum class Compression { Auto, None };
/**
 * Signing callback supplied by the authoring side.
 *
 * The codec never holds key material: it is compiled into the WebAssembly decoder that
 * browsers download, so a private key in this library would reach every viewer. The
 * authoring side passes a Signer in (see crypto/vgssign.h); a build without one cannot
 * sign.
 */
struct Signer {
  uint32_t keyId = 0; ///< Identifier of the signing key.
  /** Signs `size` bytes at `data`. */
  std::function<Signature(const uint8_t *data, size_t size)> sign;
};

/** Options for encodeMint() and encodeSequence(). */
struct EncodeOptions {
  std::vector<ExtraInput> extras;  ///< Optional payloads to store.
  Metadata metadata;               ///< Descriptive metadata; the uuid is derived when writing.
  Signer signer;                   ///< Signing callback.
  uint64_t startTick = 0;          ///< Start on an external timeline, in ticks.
  PlaybackMode playbackMode = PlaybackMode::Loop; ///< Default playback behaviour.
  MotionType motionType = MotionType::InPlace;    ///< How the performer moved.
  float movingSpeed = 0;           ///< Speed of a walking capture, in capture units per second.
  uint32_t renderHints = 0; ///< RenderHint bits.
  uint32_t pageRows = 65536;       ///< Target rows per page, 1024 to 1048576.
  /**
   * Highest spherical harmonic degree to keep, 0 to 3. The source carries degree 3;
   * writing less drops whole planes of three coefficients, which account for about a third
   * of the file. Degree 2 keeps three planes (one coefficient slot unused), degree 1 keeps
   * one, and degree 0 writes no higher-order layers.
   */
  uint32_t shDegree = 3;
  /** Decode every page after compressing it and fail on any mismatch. */
  bool verify = true;
  Compression compression = Compression::Auto; ///< Page storage.
  mgs::EntropySearch entropySearch = mgs::EntropySearch::Standard; ///< Entropy table search effort.
  /** Split temporal SH into complete sample blocks near pageRows. */
  bool splitTemporalShPages = false;
  /**
   * Stores each group's splats by cluster within their rank runs, each cluster's along a
   * Morton curve, which the plain model then codes as small steps (about 2% smaller).
   * Readers see the same splats in a different order. Clusters (ClusterBoxes,
   * ClusterIds) are written either way.
   */
  bool spatialOrder = true;
  /**
   * Most records in one cluster, 16 to 1024: the chunk's records are split at the median
   * of the longest side of their box, where each first shows, until no more than this are
   * left, so clusters hold half of it to all of it.
   */
  uint32_t clusterRecords = 256;
  /**
   * Lossy; disabled at 0. Each splat keeps the lowest SH degree whose dropped bands differ
   * from the original by at most this amount (RMS of the dropped coefficients, worst
   * sample), and the dropped coefficients point at the codebook entries nearest zero. The
   * syntax and the global degree are unchanged; the indices become cheaper to code.
   */
  float shPruneTolerance = 0;
  /**
   * Chunk workers: 0 selects up to eight hardware threads, 1 is serial; at most 64.
   * Progress callbacks and sinks run on the calling thread, as does the provider unless
   * threadSafeProvider is set.
   */
  uint32_t chunkThreads = 0;
  /**
   * Estimated concurrent chunk working set, in bytes. An oversized chunk runs alone;
   * retained input and output and allocator overhead are not included.
   */
  uint64_t chunkMemoryBudget = uint64_t(8) << 30;
  /**
   * Cache budget for prepared chunks, in bytes. Encoding reads every chunk twice: once to
   * measure model cost and once to write. A provider that decodes a chunk to answer (the
   * editor's also despills and refits spherical harmonics) dominates the cost of an export,
   * so what the first pass prepares is kept for the second while it fits in this budget.
   * Chunks that do not fit are prepared again; 0 keeps none.
   */
  uint64_t preparedCacheBudget = uint64_t(4) << 30;
  /**
   * Set when the provider may be called from several chunk workers at once. Answering can
   * cost far more than coding the chunk afterwards, and a provider called one chunk at a
   * time starves the workers regardless of chunkThreads. Chunks are still taken in index
   * order, so model selection, file layout and callback order do not change. The queue of
   * chunks prepared ahead holds up to chunkThreads chunks, outside chunkMemoryBudget.
   */
  bool threadSafeProvider = false;
  /**
   * Lossy: writes encoding 3 (FORMAT.md, "Encoding 3"), bones and tracks fitted to the
   * source frames, instead of the source values. See LossyOptions.
   */
  bool lossy = false;
};
/** Fitting parameters for encoding 3. The defaults are the configuration measured in FORMAT.md. */
struct LossyOptions {
  /** Bone count, fitting iterations, candidates and SH palette size. */
  uint32_t bones = 2048, iterations = 5, candidates = 8, shPalette = 4096;
  /** Quantisation steps, in metres and radians. */
  double qLocal = 1e-4, qBonePosition = 2e-4, qBoneRotation = 0.05 * 3.14159265358979323846 / 180,
         qRotation = 0.5 * 3.14159265358979323846 / 180;
  /** Spline degree and knot spacing for rotation, opacity and colour. */
  int rotationDegree = 2, rotationKnot = 32, opacityDegree = 1, opacityKnot = 8,
      colorDegree = 1, colorKnot = 16;
  /** A spline that never deviates from its mean by more than this is stored as one value. */
  double toleranceRotation = 3 * 3.14159265358979323846 / 180, toleranceOpacity = 0.04,
         toleranceColor = 0.03;
  /**
   * A track that the shared bones place further than this from the source gets a bone of
   * its own, posed as the track is. Measured in metres: the distance of its centre plus its
   * farthest axis tip at three standard deviations, worst over its lifetime, multiplied by
   * its highest opacity.
   */
  double ownBoneTolerance = 0.01;
  /** Fitting threads: 0 uses the hardware thread count, up to 16. */
  uint32_t threads = 0;
  /** Most tracks in one cluster (ClusterBoxes), as EncodeOptions::clusterRecords. */
  uint32_t clusterRecords = 256;
};
/**
 * Refits one encoding-0 chunk, as decodeChunk() or a provider produces it, as encoding 3
 * at the header's SH degree. Deterministic, so it can serve an encodeSequence() provider.
 *
 * @param source    The encoding-0 chunk.
 * @param shDegree  The header's SH degree.
 * @param options   Fitting parameters.
 * @return The encoding-3 chunk.
 */
DecodedChunk lossyChunk(const DecodedChunk &source, uint32_t shDegree,
                        const LossyOptions &options = {});
/** Progress callback: `done` of `total` steps; return false to cancel. */
using Progress = std::function<bool(int done, int total)>;

/**
 * Encodes a format-6 .mint capture as VFGS.
 *
 * The output carries logical attributes only: no original metadata, padding or opaque
 * residue. Unsupported source layouts are rejected.
 *
 * @param mint      The .mint bytes.
 * @param size      Size of @p mint in bytes.
 * @param options   Encoding options.
 * @param progress  Optional progress callback; returning false cancels.
 * @return The VFGS file.
 * @throws Error  On unsupported or malformed input, invalid options, or cancellation
 *                (message "cancelled").
 */
Bytes encodeMint(const uint8_t *mint, size_t size, const EncodeOptions &options = {},
                 const Progress &progress = {});
/**
 * Authoring access to the native temporal arrays of a .mint, without encoding and
 * decoding a temporary VGS. The input bytes are borrowed and must outlive this object.
 * Not copyable.
 */
class MintLogicalSource {
public:
  /**
   * Parses a .mint.
   *
   * @param bytes     The .mint bytes. Borrowed; must outlive this object.
   * @param size      Size of @p bytes in bytes.
   * @param shDegree  Highest spherical harmonic degree to keep, 0 to 3.
   * @throws Error  On unsupported or malformed input.
   */
  MintLogicalSource(const uint8_t *bytes, size_t size, uint32_t shDegree = 3);
  /** Releases the parsed source. */
  ~MintLogicalSource();
  /** Deleted: not copyable. @param other Source to copy from. */
  MintLogicalSource(const MintLogicalSource &other) = delete;
  /** Deleted: not copyable. @param other Source to copy from. */
  MintLogicalSource &operator=(const MintLogicalSource &other) = delete;
  /** @return The header the source describes, chunk table included. */
  const Header &header() const;
  /**
   * @param index  Chunk index.
   * @return The chunk as encoding-0 logical arrays.
   * @throws Error  When @p index is out of range.
   */
  DecodedChunk chunk(size_t index) const;
private:
  struct State;
  std::unique_ptr<State> state;
};
#ifdef VGS_TEMPORAL_EXPERIMENT
/**
 * Encodes a header and its decoded chunks. Only in builds that define
 * VGS_TEMPORAL_EXPERIMENT.
 *
 * @param header    Header of the capture.
 * @param chunks    Every decoded chunk, in order.
 * @param options   Encoding options.
 * @param progress  Optional progress callback; returning false cancels.
 * @return The VFGS file.
 */
Bytes encodeLogical(const Header &header, const std::vector<DecodedChunk> &chunks,
                    const EncodeOptions &options, const Progress &progress = {});
#endif
/**
 * Supplies the chunk with index `chunk`. Called twice per chunk by encodeSequence()
 * (measurement and writing), so it must be deterministic.
 */
using ChunkProvider = std::function<DecodedChunk(size_t chunk)>;
/**
 * Writes `size` bytes from `data` at file offset `offset`. Payloads arrive sequentially;
 * the signed header last.
 */
using WriteSink = std::function<void(uint64_t offset, const uint8_t *data, size_t size)>;
/**
 * Encodes an edited sequence in the encoding the header specifies (0 or 3).
 *
 * The sink supports random writes: payloads arrive sequentially and the signed header is
 * written last. Neither the complete sequence nor the complete output is held in memory.
 *
 * @param header    Header of the edited sequence; its chunk table lists the chunks.
 * @param provider  Supplies each chunk; see ChunkProvider.
 * @param sink      Receives the file; see WriteSink.
 * @param options   Encoding options; shDegree must match @p header.
 * @param progress  Optional progress callback; returning false cancels.
 * @throws Error  On an invalid header, options or chunk, or on cancellation.
 */
void encodeSequence(const Header &header, const ChunkProvider &provider, const WriteSink &sink,
                    const EncodeOptions &options, const Progress &progress = {});
/**
 * Message of every authentication failure. The same message is used for every signature
 * failure, so it does not reveal which check failed.
 */
constexpr const char *InvalidCapture = "invalid 4dgs capture";

/**
 * Number of bytes from the start of a file needed to authenticate it: the signed region
 * plus its signature block.
 *
 * Computed from the first FixedHeaderSize bytes, so a streaming reader makes one small
 * request, then one exact request, and never fetches payload to validate.
 *
 * @param data  Start of the file.
 * @param size  Bytes available; at least FixedHeaderSize.
 * @return The structural size, in bytes.
 * @throws Error  On a malformed prefix, a file that is not VFGS, or an unsupported version.
 */
uint64_t structuralSize(const uint8_t *data, size_t size);

/**
 * Parses and authenticates a header.
 *
 * The signature is checked against the trusted keys before any table is trusted. Any
 * signature problem (missing, truncated, unknown algorithm or key, altered bytes) throws
 * Error(InvalidCapture).
 *
 * @param data  Start of the file; must hold at least structuralSize() bytes. The payload
 *              need not be present.
 * @param size  Bytes available at @p data.
 * @return The authenticated header.
 * @throws Error  On a malformed or unauthenticated header.
 */
Header readHeader(const uint8_t *data, size_t size);
/**
 * Copies the bytes of one extra out of the whole file. Does not check Extra::digest.
 *
 * @param extra  The extra's table entry.
 * @param data   The whole file.
 * @param size   Size of @p data in bytes.
 * @return The extra's bytes.
 * @throws Error  When the extra lies outside @p data.
 */
Bytes readExtra(const Extra &extra, const uint8_t *data, size_t size);
/**
 * Parses one chunk's directory and checks it against the digest in the signed chunk table.
 *
 * @param header  The authenticated header.
 * @param chunk   Chunk index.
 * @param data    The chunk's bytes (ChunkEntry::offset and ChunkEntry::size).
 * @param size    Size of @p data in bytes.
 * @return The directory.
 * @throws Error  On a malformed directory, or Error(InvalidCapture) on a digest mismatch.
 */
ChunkDirectory readChunkDirectory(const Header &header, size_t chunk,
                                  const uint8_t *data, size_t size);
/**
 * Checks one page's CRC and decodes it with the attribute's policy.
 *
 * @param header   The authenticated header.
 * @param page     The page, from its chunk directory.
 * @param payload  The page's stored bytes.
 * @param size     Size of @p payload; must equal Page::size.
 * @return The decoded page, Page::decodedSize bytes.
 * @throws Error  On a checksum mismatch, an invalid descriptor or malformed data.
 */
Bytes decodePage(const Header &header, const Page &page, const uint8_t *payload,
                 size_t size);
/**
 * Decodes the selected pages of one chunk.
 *
 * @param header     The authenticated header.
 * @param chunk      Chunk index.
 * @param data       The chunk's bytes.
 * @param size       Size of @p data; must equal ChunkEntry::size.
 * @param layerMask  Bit n selects layer n; at most 7.
 * @param keep       Optional. Narrows the selected layers further to the pages it
 *                   accepts, so a reader that needs a few attributes of a layer (positions
 *                   alone, for a sorter) decodes those and skips the rest.
 * @return The groups and the decoded pages.
 * @throws Error  On invalid arguments, a failed directory check or malformed pages.
 */
DecodedChunk decodeChunk(const Header &header, size_t chunk, const uint8_t *data,
                         size_t size, uint32_t layerMask = 7,
                         const std::function<bool(const Page &page)> &keep = {});
/**
 * Checks that an encoded file reproduces its .mint source.
 *
 * @param vgs       The encoded file.
 * @param vgsSize   Size of @p vgs in bytes.
 * @param mint      The source .mint.
 * @param mintSize  Size of @p mint in bytes.
 * @throws Error  On any mismatch.
 */
void verifyMint(const uint8_t *vgs, size_t vgsSize, const uint8_t *mint,
                size_t mintSize);
/**
 * Computes the IEEE CRC-32 (as zlib).
 *
 * @param data  Bytes to check.
 * @param size  Size of @p data in bytes.
 * @return The CRC-32.
 */
uint32_t crc32(const uint8_t *data, size_t size);
/**
 * @param id  Attribute ID.
 * @return The FORMAT.md name of the attribute, or "unknown". Never null.
 */
const char *attributeName(uint32_t id);
} // namespace vgs
#endif
