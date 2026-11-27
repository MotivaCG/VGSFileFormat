#ifndef VGS_CODEC_H
#define VGS_CODEC_H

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
using Bytes = mgs::Bytes;
using Error = mgs::Error;
using Spec = mgs::AttributeSpec;
constexpr uint32_t Magic = 0x53474656; // VFGS
// Version 5 selects FSE/Pcodec/Raw independently per attribute. The signed layout
// stays 256 bytes; older versions are deliberately rejected.
constexpr uint32_t Version = 5;
constexpr uint32_t FixedHeaderSize = 256;
// Bytes at the end of the fixed header kept for later fields: written as zero, and a
// reader refuses anything else rather than guess what a newer writer meant.
constexpr uint32_t ReservedHeaderBytes = 64;
// How a player runs the capture unless told otherwise, as its author meant it: once and
// hold the last frame, over and over, or there and back. Carried in the fixed header, so
// every player starts a capture the same way from the first bytes it reads; a player may
// still offer to override it.
enum class PlaybackMode : uint32_t { Once = 0, Loop = 1, PingPong = 2 };
constexpr uint32_t MaxPlaybackMode = 2;
// How the performer moved while captured: on the spot, or walking. A walking capture
// stays where it was captured and movingSpeed says how fast a player should carry it
// along. More kinds may follow; a reader refuses one it does not know.
enum class MotionType : uint32_t { InPlace = 0, Walking = 1 };
constexpr uint32_t MaxMotionType = 1;
// How the splats are meant to be drawn, as bits a renderer honours where it can. They
// change how a capture looks, never what it holds, so a reader ignores bits it does not
// know rather than refusing the capture; later hints cost older readers nothing.
enum RenderHint : uint32_t {
  // Trained with anti-aliasing (Mip-Splatting's screen-space filter): a renderer that
  // widens a sub-pixel splat to a pixel lowers its opacity by the same factor, or the
  // needle splats such training leaves show as solid lines.
  AntialiasedSplats = 1,
};
// Signature block: algorithm, key id, length, reserved, then the signature itself. It
// sits immediately after the signed region, so [0, signedSize) is what was signed and
// [signedSize, signedSize + SignatureBlockSize) is the proof - no overlap, nothing to
// agree about between two implementations.
constexpr uint32_t SignatureBlockSize = 80;
enum SignatureAlgorithm : uint32_t { Ed25519Signature = 1 };

// What a capture says about itself. Held in the header rather than in an extra so it
// is covered by the signature and arrives with the first range request: a catalogue
// can read provenance without fetching a single splat.
//
// Strings are UTF-8, each at most MaxMetadataString bytes; the whole block is bounded
// so a malformed file cannot ask a reader for an unreasonable allocation.
constexpr uint32_t MaxMetadataString = 1024;
constexpr uint32_t MaxMetadataTags = 64;
constexpr uint32_t MaxMetadataSize = 64 * 1024;
struct Metadata {
  // Raw 16 bytes, not text: an identifier that survives being copied between systems
  // without a formatting convention to argue about. Derived when a capture is written,
  // so it names that export exactly.
  std::array<uint8_t, 16> uuid{};
  // The catalogue identifier, written by whoever files the capture rather than derived
  // from it. Free text on purpose: it belongs to a system outside this format.
  std::string id;
  std::string title, author, projectName, takeName, captureStudio, copyright,
      softwareName, softwareVersion;
  std::vector<std::string> tags;
};

// The proof that the structure above came from the authoring pipeline. keyId names the
// key so that several can be trusted at once and one can be retired without a format
// change; algorithm is here for the same reason.
struct SignatureInfo {
  uint32_t algorithm = 0, keyId = 0;
  Signature signature{};
};

// Optional payloads the header addresses: capture metadata, preview images and vendor
// data. They sit between the header and the first chunk, so a player skips them with one
// range request and a thumbnail reader fetches only its own bytes. A file with none costs
// nothing. Unknown types are ignored by readers, not rejected.
enum ExtraType : uint32_t {
  MetadataExtra = 1,   // format 1: one UTF-8 JSON object
  ThumbnailExtra = 2,  // format 1 PNG, 2 JPEG, 3 WebP
  // The capture's own sound, so a clip travels as one file rather than as a
  // capture plus an audio track a player has to be told about separately.
  AudioExtra = 3,      // format 1 MP3, 2 AAC, 3 Opus, 4 WAV
  // A second metadata object, kept apart from the first on purpose: one belongs
  // to whoever produced the capture, the other to whoever uses it, and neither
  // has to parse or preserve the other's.
  MetadataExtra2 = 4,  // format 1: one UTF-8 JSON object
  // Static captures (.pgs, one frame; FORMAT.md, "Static captures"): a simplified closed
  // surface of the subject, in the capture's space, for shadows, collision and picking,
  // with its material when it has one. The PGS Editor writes it; vgsdec reads it
  // (Capture::proxyMesh).
  ProxyMeshExtra = 5,  // format 1: glTF 2.0 binary (.glb)
  VendorExtraBase = 0x8000
};
enum MeshFormat : uint32_t { Glb = 1 };
enum MetadataFormat : uint32_t { JsonUtf8 = 1 };
enum ImageFormat : uint32_t { Png = 1, Jpeg = 2, Webp = 3 };
enum AudioFormat : uint32_t { Mp3 = 1, Aac = 2, Opus = 3, Wav = 4 };
struct Extra {
  uint32_t type = 0, format = 0;
  uint64_t offset = 0, size = 0;
  // Of the extra's bytes, which live outside the signed region. The table entry is
  // signed, so checking this when the extra is actually read extends the signature to
  // a thumbnail or an audio track without fetching either to open the file.
  Digest digest{};
};
struct ExtraInput {
  uint32_t type = 0, format = 0;
  Bytes bytes;
};

enum Attribute : uint32_t {
  ScaleLut = 1,
  ShStaticBook,
  ShTemporalBook,
  Sh0Trajectories,
  Sh0Lut,
  OpacityTrajectories,
  RotationInitial,
  RotationDeltaLut,
  RotationDeltas,
  PositionTrajectories,
  MeshExtentLut,
  // A rigid motion with uniform scale applied to the whole chunk at every sample:
  // translation, rotation and scale as eight f64 per sample. Never optional, so a
  // reader that predates it refuses the capture instead of playing it in place.
  // See vgsframe.h (Motion) and FORMAT.md.
  MotionSamples,
  // Encoding 3 (lossy, FORMAT.md "Encoding 3"): the chunk's bones, codebooks and
  // quantisation steps. Refused in any other encoding, as encoding 0's are in it.
  TrackParameters = 19,
  BoneRotations,
  BonePositions,
  TrackScaleBook,
  TrackColorBook,
  TrackShnBook,
  TrackShPalette,
  ScaleIndices = 32,
  PositionSamples,
  ShStaticIndices,
  ShTemporalIndices,
  Lifetimes,
  RotationSamples,
  Sh0Terms,
  Sh0Base,
  OpacityTerms,
  RotationBase,
  RotationTerms,
  RotationRanks,
  PositionBase,
  PositionTerms,
  PositionRanks,
  // Optional: one byte per splat, constant over the chunk, that scales its opacity by
  // 2^(-code/16) - 1 at code 0, 2^-15.9 at 255. Written when a capture trained with
  // anti-aliasing is baked for plain renderers: shared opacity tables cannot lower one
  // splat's opacity, so the factor travels per splat. A reader that predates it skips it
  // and draws the needle splats it was meant to fade. See FORMAT.md.
  OpacityScales,
  // Optional: two bytes per splat, constant over the chunk: the splat's outward surface
  // normal in its own frame, for renderers that light splats. It turns with the splat, so
  // one code serves every sample. See encodeNormal and FORMAT.md.
  Normals,
  // Encoding 3: one row per track (a source record riding a bone), then one row per
  // spline coefficient. 64..70 belong to the temporal experiment, hence the gap.
  TrackLives = 72,
  TrackBones,
  TrackLocals,
  TrackRotations,
  TrackScales,
  TrackModes,
  TrackRotationCoefs,
  TrackOpacityCoefs,
  TrackColorCoefs,
  TrackShLabels
};
// Which encoding an attribute belongs to: 3 for the track attributes, 0 for the rest
// (motion samples and normals belong to both).
inline bool isTrackAttribute(uint32_t id) {
  return (id >= TrackParameters && id <= TrackShPalette) || (id >= TrackLives && id <= TrackShLabels);
}
inline float opacityScale(uint8_t code) { return std::exp2(-float(code) / 16.0f); }

// A normal is stored in the splat's own axes ordered by scale index, shortest first (ties
// to the lower axis): flat splats, most of a capture, then all have theirs at the pole, and
// their codes are a handful of values the entropy coder takes for a few bits. Byte 0 is u,
// byte 1 is v above the sign of the normal along the shortest axis, in a hemi-octahedral
// map of that pole's hemisphere: under a degree from the true normal.
inline void normalAxes(const uint8_t scaleIndices[3], int axes[3]) {
  axes[0] = 0, axes[1] = 1, axes[2] = 2;
  for (int i = 1; i < 3; ++i)
    for (int j = i; j > 0 && scaleIndices[axes[j]] < scaleIndices[axes[j - 1]]; --j)
      std::swap(axes[j], axes[j - 1]);
}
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
inline uint8_t opacityScaleCode(float factor) {
  if (!(factor > 0)) return 255;
  const float code = std::round(-16.0f * std::log2(std::min(factor, 1.0f)));
  return uint8_t(std::min(255.0f, std::max(0.0f, code)));
}
enum Codec : uint32_t { Raw=0, Rans=1, Fse=2, PcodecSymbols=3, PcodecNumeric=4, Fse8=5 };
// An optional attribute may be skipped by a reader that does not know its ID, which is
// how this format grows without breaking readers already in the field. Attributes a
// frame cannot be reconstructed without are never optional.
enum PolicyFlags : uint32_t { OptionalAttribute = 1 };
constexpr uint32_t VendorAttributeBase = 0x8000;
struct Policy {
  uint32_t attribute = 0, codec = Raw, model = 0, family = 0, flags = 0;
};

// Layers are contiguous, independently downloadable parts of every chunk. The table
// names them, so a reader knows what it may skip and what a layer needs, instead of
// hard-coding three meanings.
enum LayerKind : uint32_t {
  BaseLayer = 0,        // everything a frame needs at base colour
  StaticShLayer = 1,    // higher-order SH that does not change within a chunk
  TemporalShLayer = 2,  // higher-order SH that changes per sample
  VendorLayerBase = 0x8000
};
struct Layer {
  uint32_t id = 0, kind = 0, dependsOn = 0, flags = 0;
};
struct ChunkEntry {
  uint64_t startTick = 0, intervals = 0, splats = 0, offset = 0, size = 0;
  // Of the chunk's own directory, which is stored with the chunk rather than here.
  // This is what carries the signature out to every chunk's page table without
  // downloading any of them up front.
  Digest directoryDigest{};
  // A conservative box holding every position in the chunk: cull or pick detail
  // without decoding anything. minXYZ then maxXYZ.
  std::array<float, 6> bounds{};
};
struct Header {
  // headerSize ends the tables; signedSize also covers the metadata block and is where
  // the signature block starts. Data begins after that, 16-byte aligned.
  uint64_t headerSize = 0, signedSize = 0, fileSize = 0;
  // One tick lasts timeNumerator / timeDenominator seconds.
  uint32_t timeNumerator = 1, timeDenominator = 30;
  uint64_t frameCount = 0, durationTicks = 0, maxSplatsPerFrame = 0,
           maxChunkSplatRecords = 0;
  // Where this capture starts on its own timeline, for syncing with other media.
  uint64_t startTick = 0;
  // When the file was written: milliseconds since the Unix epoch, UTC, so date and time
  // are one number with no timezone to misread. Inside the signed region, so it is the
  // capture's own statement about itself rather than a filesystem timestamp that any
  // copy would destroy. Also an input to the identifier, which is what separates two
  // exports of the same take.
  uint64_t createdMillis = 0;
  PlaybackMode playbackMode = PlaybackMode::Loop;
  MotionType motionType = MotionType::InPlace;
  // How fast a walking capture moves, in the capture's units per second. 0 for one
  // that stays in place.
  float movingSpeed = 0;
  // RenderHint bits; 0 draws the capture as plain 3D Gaussian splats.
  uint32_t renderHints = 0;
  std::array<double, 6> bounds{};
  // shDegree 0..3; 0 means base colour only, with no higher-order SH layers.
  uint32_t shDegree = 3, shBasis = 1, coordinates = 1, pageRows = 65536;
  // How the attribute data is built: 0 is the scheme described here, the one
  // every file written so far uses. It is held apart from the per-attribute
  // codec on purpose — a different value would mean the arrays themselves are
  // formed differently (absolutes rather than deltas, say), so a reader that
  // does not know a value must refuse the file rather than misread it.
  uint32_t encoding = 0;
  std::vector<Policy> policies;
  std::vector<Layer> layers;
  std::vector<Extra> extras;
  std::vector<ChunkEntry> chunks;
  Metadata metadata;
  SignatureInfo signature;
};
struct Group {
  uint32_t type = 0,
           flags =
               0; // 0 dictionary, 1 splats; bit 0/1 direct position/rotation
  uint64_t splats = 0, intervals = 0, meshSamples = 0;
  std::array<uint64_t, 6>
      counts{}; // static SH, temporal SH, SH0, opacity, rotation, position
  double positionMin = 0, positionMax = 0, trajectoryMin = 0, trajectoryMax = 0;
};
struct Page {
  uint32_t attribute = 0, group = 0, layer = 0;
  uint64_t firstRow = 0, totalRows = 0, offset = 0, size = 0, decodedSize = 0;
  uint32_t crc = 0;
  Spec spec;
};
struct ChunkDirectory {
  uint64_t size = 0;
  std::vector<Group> groups;
  std::vector<Page> pages;
};
struct DecodedPage {
  Page descriptor;
  Bytes bytes;
};
struct DecodedChunk {
  std::vector<Group> groups;
  std::vector<DecodedPage> pages;
};
enum class Compression { Auto, None };
// How a file gets signed. The codec never holds key material: it is compiled into the
// WebAssembly decoder the browser downloads, so a private key reaching this library
// would be a private key reaching every viewer. The authoring side passes one of these
// in (see crypto/vgssign.h); a build without it cannot sign, which is the point.
struct Signer {
  uint32_t keyId = 0;
  std::function<Signature(const uint8_t *data, size_t size)> sign;
};

struct EncodeOptions {
  std::vector<ExtraInput> extras;
  Metadata metadata;
  Signer signer;
  uint64_t startTick = 0;
  PlaybackMode playbackMode = PlaybackMode::Loop;
  MotionType motionType = MotionType::InPlace;
  float movingSpeed = 0;
  uint32_t renderHints = 0; // RenderHint bits
  uint32_t pageRows = 65536;
  // Highest spherical harmonic degree to keep, 0..3. The source carries degree 3;
  // writing less drops whole planes of three coefficients, which is where a third
  // of the file lives. Degree 2 keeps three planes (one coefficient slot spare),
  // degree 1 keeps one, degree 0 writes no higher-order layers at all.
  uint32_t shDegree = 3;
  bool verify = true;
  Compression compression = Compression::Auto;
  mgs::EntropySearch entropySearch = mgs::EntropySearch::Standard;
  bool splitTemporalShPages = false;
  // Store each group's splats along a Morton curve inside their rank runs, which the
  // plain model then codes as small steps (about 2% smaller). Readers see the same
  // splats in another order.
  bool spatialOrder = true;
  // Lossy and off at 0: each splat keeps the lowest SH degree whose dropped bands
  // differ from what it had by at most this much (RMS of the dropped coefficients,
  // worst sample), pointing the rest at the book entries nearest zero. The syntax and
  // the global degree do not change; the indices become cheaper to code.
  float shPruneTolerance = 0;
  // Chunk workers: 0 selects up to eight hardware threads, 1 is serial.
  // Progress callbacks and sinks remain on the calling thread; so does the provider,
  // unless threadSafeProvider says otherwise.
  uint32_t chunkThreads = 0;
  // Estimated concurrent chunk working set. An oversized chunk runs alone;
  // retained input/output and allocator overhead are outside this budget.
  uint64_t chunkMemoryBudget = uint64_t(8) << 30;
  // Encoding reads every chunk twice: once to measure model cost, once to write. A
  // provider that decodes a chunk to answer - the editor's does, and despills and refits
  // spherical harmonics besides - is the costly half of an export, so what the first pass
  // prepares is kept for the second while it fits here. Chunks that do not fit are
  // prepared again; 0 keeps none, which is what every encode did before.
  uint64_t preparedCacheBudget = uint64_t(4) << 30;
  // Set when the provider may be called from several chunk workers at once. Answering
  // can cost far more than coding the chunk afterwards - the editor's provider decodes,
  // despills and refits spherical harmonics - and while it answers one chunk at a time
  // the workers are starved whatever chunkThreads says. Chunks are still taken in index
  // order, so model selection, file layout and callback order do not change. The queue
  // of chunks prepared ahead holds up to chunkThreads of them, outside chunkMemoryBudget.
  bool threadSafeProvider = false;
  // Lossy: write encoding 3 (FORMAT.md, "Encoding 3"), bones and tracks fitted to the
  // source's frames, instead of the source's own values. See LossyOptions.
  bool lossy = false;
};
// How encoding 3 is fitted. The defaults are the configuration FORMAT.md measures.
struct LossyOptions {
  uint32_t bones = 2048, iterations = 5, candidates = 8, shPalette = 4096;
  // Quantisation steps: metres and radians.
  double qLocal = 1e-4, qBonePosition = 2e-4, qBoneRotation = 0.05 * 3.14159265358979323846 / 180,
         qRotation = 0.5 * 3.14159265358979323846 / 180;
  int rotationDegree = 2, rotationKnot = 32, opacityDegree = 1, opacityKnot = 8,
      colorDegree = 1, colorKnot = 16;
  // A spline that never leaves its mean by more than this is stored as one value.
  double toleranceRotation = 3 * 3.14159265358979323846 / 180, toleranceOpacity = 0.04,
         toleranceColor = 0.03;
  // A track that the shared bones place further than this from the source (metres: its
  // centre's distance plus its farthest axis tip at three standard deviations, the worst
  // over its life, times its highest opacity) gets a bone of its own, posed as it is.
  double ownBoneTolerance = 0.01;
  // Fitting threads: 0 uses the hardware's, up to 16.
  uint32_t threads = 0;
};
// One encoding-0 chunk, as decodeChunk or a provider holds it, refitted as encoding 3 at
// the header's SH degree. Deterministic, so it can serve encodeSequence's provider.
DecodedChunk lossyChunk(const DecodedChunk &source, uint32_t shDegree,
                        const LossyOptions & = {});
using Progress = std::function<bool(int done, int total)>;

// Input is format-6 .mint. Output carries logical attributes only, no original
// metadata, padding or opaque residue. Unsupported source layouts are rejected.
Bytes encodeMint(const uint8_t *mint, size_t size, const EncodeOptions & = {},
                 const Progress & = {});
// Authoring access to the native temporal arrays, without encoding/decoding a
// temporary VGS. Input bytes must outlive this object.
class MintLogicalSource {
public:
  MintLogicalSource(const uint8_t *, size_t, uint32_t shDegree = 3);
  ~MintLogicalSource();
  MintLogicalSource(const MintLogicalSource &) = delete;
  MintLogicalSource &operator=(const MintLogicalSource &) = delete;
  const Header &header() const;
  DecodedChunk chunk(size_t) const;
private:
  struct State;
  std::unique_ptr<State> state;
};
#ifdef VGS_TEMPORAL_EXPERIMENT
Bytes encodeLogical(const Header &, const std::vector<DecodedChunk> &,
                    const EncodeOptions &, const Progress & = {});
#endif
// Authoring edited sequences in the existing encoding-0 format. The provider is
// called twice per chunk (measurement and writing), so it must be deterministic.
// The sink supports random writes: payloads arrive sequentially, the signed header last.
// Neither the complete sequence nor the complete output is retained in memory.
using ChunkProvider = std::function<DecodedChunk(size_t)>;
using WriteSink = std::function<void(uint64_t, const uint8_t *, size_t)>;
void encodeSequence(const Header &, const ChunkProvider &, const WriteSink &,
                    const EncodeOptions &, const Progress & = {});
// What a reader says when a capture is not ours, or has been altered since it was
// made. Every signature failure reports the same thing on purpose: telling a caller
// which check failed only helps whoever is trying to get past them.
constexpr const char *InvalidCapture = "invalid 4dgs capture";

// How many bytes from the start a reader needs before it can decide whether a file is
// genuine: the signed region plus its signature block. Readable from the first
// FixedHeaderSize bytes alone, so a streaming reader makes one small request, then one
// exact request, and never fetches payload to validate. Throws on a malformed prefix.
uint64_t structuralSize(const uint8_t *data, size_t size);

// Parses and authenticates. The signature is checked against the trusted keys before
// any table is trusted, and anything wrong with it - missing, truncated, unknown
// algorithm or key, altered bytes - throws Error(InvalidCapture). The data must hold
// at least structuralSize() bytes; the payload need not be present at all.
Header readHeader(const uint8_t *data, size_t size);
// The bytes of one extra, given the whole file.
Bytes readExtra(const Extra &, const uint8_t *data, size_t size);
ChunkDirectory readChunkDirectory(const Header &, size_t chunk,
                                  const uint8_t *data, size_t size);
Bytes decodePage(const Header &, const Page &, const uint8_t *payload,
                 size_t size);
// `keep`, when given, narrows the layers further to the pages it accepts: a reader that
// needs a few attributes of a layer - positions alone, for a sorter - decodes those and
// skips the rest of the layer rather than decompressing it only to throw it away.
DecodedChunk decodeChunk(const Header &, size_t chunk, const uint8_t *data,
                         size_t size, uint32_t layerMask = 7,
                         const std::function<bool(const Page &)> &keep = {});
void verifyMint(const uint8_t *vgs, size_t vgsSize, const uint8_t *mint,
                size_t mintSize);
uint32_t crc32(const uint8_t *, size_t);
const char *attributeName(uint32_t);
} // namespace vgs
#endif
